#include "code/decompiler.h"
#include "code/disasm.h"
#include "core/strutil.h"

#include <Zydis/Zydis.h>

#include <algorithm>
#include <cctype>
#include <climits>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <sstream>
#include <unordered_map>
#include <set>
#include <string>
#include <vector>

namespace
{
constexpr size_t kMaxInstructions = 6000;
constexpr uint64_t kUnboundedRange = 0x10000;

struct RuntimeFunction
{
    DWORD begin;
    DWORD end;
    DWORD unwind;
};

// Reads [begin, end) of the function containing `address` from the x64 exception directory.
// `chained` (optional) is set when that entry only continues another one (a split-off chunk).
bool FindFunctionBounds(const Process& proc, uint64_t address, uint64_t& begin, uint64_t& end, bool* chained = nullptr)
{
    if (!proc.Is64()) return false;
    ModuleInfo mod;
    if (!proc.ModuleFromAddress(address, mod)) return false;

    DWORD lfanew = 0;
    if (!proc.ReadExact(mod.base + 0x3C, &lfanew, sizeof(lfanew))) return false;
    IMAGE_NT_HEADERS64 nt{};
    if (!proc.ReadExact(mod.base + lfanew, &nt, sizeof(nt)) || nt.Signature != IMAGE_NT_SIGNATURE) return false;

    const IMAGE_DATA_DIRECTORY dir = nt.OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXCEPTION];
    if (!dir.VirtualAddress || dir.Size < sizeof(RuntimeFunction)) return false;

    std::vector<RuntimeFunction> table(dir.Size / sizeof(RuntimeFunction));
    if (!proc.ReadExact(mod.base + dir.VirtualAddress, table.data(), table.size() * sizeof(RuntimeFunction)))
        return false;

    DWORD rva = (DWORD)(address - mod.base);
    auto it = std::upper_bound(table.begin(), table.end(), rva,
                               [](DWORD v, const RuntimeFunction& f) { return v < f.begin; });
    if (it == table.begin()) return false;
    --it;
    if (rva < it->begin || rva >= it->end) return false;
    begin = mod.base + it->begin;
    end = mod.base + it->end;
    if (chained)
    {
        uint8_t verFlags = 0;
        *chained = proc.ReadExact(mod.base + it->unwind, &verFlags, 1) && ((verFlags >> 3) & UNW_FLAG_CHAININFO);
    }
    return true;
}

std::string UIntType(int bits)
{
    switch (bits)
    {
    case 8: return "uint8_t";
    case 16: return "uint16_t";
    case 32: return "uint32_t";
    default: return "uint64_t";
    }
}

// True for a bare identifier, number, deref or parenthesised/cast expression - something that
// does not need extra parentheses before a prefix cast binds to it.
bool IsSimpleExpr(const std::string& e)
{
    if (e.empty()) return true;
    if (e[0] == '(' || e[0] == '*' || e[0] == '~' || e[0] == '-') return true;
    for (char c : e)
        if (!(isalnum((unsigned char)c) || c == '_')) return false;
    return true;
}

bool IsLiteral(const std::string& e)
{
    if (e.empty()) return false;
    size_t i = (e[0] == '-') ? 1 : 0;
    if (i >= e.size()) return false;
    for (; i < e.size(); i++)
        if (!(isalnum((unsigned char)e[i]))) return false;
    return true;
}

std::string Paren(const std::string& e) { return IsSimpleExpr(e) ? e : "(" + e + ")"; }

// Cast `e` to `type`, parenthesising when needed and collapsing a redundant leading cast so we
// never emit (uint32_t)(uint32_t)x or let a cast bind to only the first operand of an expression.
std::string Cast(const std::string& type, const std::string& e)
{
    std::string c = "(" + type + ")";
    if (e.rfind(c, 0) == 0)
    {
        std::string rest = e.substr(c.size());
        return IsSimpleExpr(rest) ? e : c + "(" + rest + ")";
    }
    return c + Paren(e);
}

// Reinterpret an unsigned expression as signed of the same width. Literals and a matching
// unsigned cast are handled so we get (int32_t)x, not (int32_t)((uint32_t)x) or (int32_t)0xA.
std::string Signed(const std::string& e, int bits)
{
    if (bits != 8 && bits != 16 && bits != 32) bits = 64;
    std::string st = "int" + std::to_string(bits) + "_t";
    if (IsLiteral(e)) return e;
    // (int32_t)(uint32_t)x is just (int32_t)x - the signed cast already takes the low bits.
    std::string u = "(" + UIntType(bits) + ")";
    if (e.rfind(u, 0) == 0) return Cast(st, e.substr(u.size()));
    return Cast(st, e);
}

void ReplaceAll(std::string& s, const std::string& from, const std::string& to)
{
    if (from.empty()) return;
    for (size_t p = s.find(from); p != std::string::npos; p = s.find(from, p + to.size()))
        s.replace(p, from.size(), to);
}

std::string Join(const std::vector<std::string>& v, const std::string& sep)
{
    std::string r;
    for (size_t i = 0; i < v.size(); i++) r += (i ? sep : "") + v[i];
    return r;
}

bool IsGprClass(ZydisRegister r)
{
    switch (ZydisRegisterGetClass(r))
    {
    case ZYDIS_REGCLASS_GPR8:
    case ZYDIS_REGCLASS_GPR16:
    case ZYDIS_REGCLASS_GPR32:
    case ZYDIS_REGCLASS_GPR64: return true;
    default: return false;
    }
}

struct Insn
{
    uint64_t address = 0;
    ZydisDecodedInstruction ins{};
    ZydisDecodedOperand ops[ZYDIS_MAX_OPERAND_COUNT]{};
    std::string text;
};

// The last flag-setting instruction, so a following jcc/setcc/cmovcc reads as a condition.
struct Compare
{
    bool valid = false;
    std::string lhs;
    std::string rhs;
    int bits = 64;
};

// A basic block: a run of statements and one way out.
struct Block
{
    enum Kind
    {
        Fall,   // execution falls into the next block
        Jump,   // unconditional branch to `taken`
        Branch, // conditional: `taken` when condT, else next block
        Return, // function returns (retText, or the default)
        End     // dead end (indirect jump, int3, ...)
    };

    uint64_t start = 0;
    std::vector<std::string> stmts;
    Kind kind = Fall;
    uint64_t taken = 0;
    uint64_t fall = 0;
    std::string condT; // Branch taken when this is true
    std::string condF; // the negation, for the fall-through / inverted forms
    std::string retText;
    bool needLabel = false;
};

class Lifter
{
public:
    Lifter(const Process& proc, bool x64) : m_proc(proc), m_x64(x64)
    {
        m_mode = x64 ? ZYDIS_MACHINE_MODE_LONG_64 : ZYDIS_MACHINE_MODE_LEGACY_32;
        m_dec = MakeDecoder(x64);
        m_fmt = MakeFormatter();
    }

    bool Run(uint64_t address, std::string& out, std::string& error);

private:
    // Decoding / collection
    bool Decode(uint64_t address, Insn& out);
    bool InFunction(uint64_t a) const { return a >= m_lo && a < m_hi; }
    bool BranchTarget(const Insn& in, uint64_t& target) const;
    bool Collect(uint64_t entry, std::string& error);

    // Per-instruction lifting
    std::string ReadReg(ZydisRegister r);
    void WriteReg(ZydisRegister r, const std::string& value);
    std::string AddressOf(const ZydisDecodedOperand& op);
    std::string ReadOp(const ZydisDecodedOperand& op);
    std::string Immediate(const ZydisDecodedOperand& op) const;
    void Assign(const ZydisDecodedOperand& dst, const std::string& value);
    void SetCompare(const std::string& lhs, const std::string& rhs, int bits);
    std::string Cond(const Insn& in, bool invert) const;
    std::string BinaryExpr(ZydisMnemonic m, const std::string& a, const std::string& b, int bits) const;
    void Emit(const std::string& s) { m_cur ? (void)m_block->stmts.push_back(s) : (void)0; }
    void Unsupported(const Insn& in);
    void Lift(const Insn& in);

    // Blocks / structuring
    void BuildBlocks(uint64_t entry);
    void SetTerminator(Block& b, const Insn& in);
    std::vector<int> Succs(int i) const;
    int Idx(uint64_t a) const
    {
        auto it = m_idx.find(a);
        return it == m_idx.end() ? -1 : it->second;
    }
    bool DetectLoop(int i, int end, int& latch, int& exitIdx) const;
    bool SimpleRegion(int lo, int hi, int brk, int cont) const;
    void EmitRange(int begin, int end, int indent, int brk, int cont, int natExit, std::string& out, int noLoopAt = -1);
    void EmitLoop(int i, int latch, int exitIdx, int indent, std::string& out);
    void Finalize();

    // Naming / formatting
    std::string Ident(uint64_t a) const;
    std::string Label(int i) const { return "L_" + Hex(m_blocks[i].start).substr(2); }
    static std::string Ind(int n) { return std::string((size_t)n * 4, ' '); }

    std::string RetReg() const { return m_x64 ? "rax" : "eax"; }
    std::string RetType() const { return m_returnsValue ? (m_x64 ? "uint64_t" : "uint32_t") : "void"; }
    int RegBits(ZydisRegister r) const { return (int)ZydisRegisterGetWidth(m_mode, r); }
    std::vector<std::string> ArgRegs() const
    {
        return m_x64 ? std::vector<std::string>{ "rcx", "rdx", "r8", "r9" } : std::vector<std::string>{};
    }

    const Process& m_proc;
    bool m_x64;
    ZydisMachineMode m_mode;
    ZydisDecoder m_dec{};
    ZydisFormatter m_fmt{};

    uint64_t m_lo = 0, m_hi = 0;
    bool m_bounded = false, m_truncated = false;

    std::map<uint64_t, Insn> m_insns;
    std::vector<Block> m_blocks;
    std::map<uint64_t, int> m_idx;
    std::vector<std::vector<int>> m_preds;

    std::set<std::string> m_used;    // every register referenced
    std::set<std::string> m_written; // registers written at least once (so far, in address order)
    std::set<std::string> m_inputs;  // registers read before ever written -> look like parameters
    bool m_returnsValue = false;
    bool m_hasCall = false;

    Compare m_cmp;
    const Insn* m_cur = nullptr;
    Block* m_block = nullptr;
};

// --- decoding ---------------------------------------------------------------

bool Lifter::Decode(uint64_t address, Insn& out)
{
    uint8_t buf[ZYDIS_MAX_INSTRUCTION_LENGTH];
    size_t got = m_proc.Read(address, buf, sizeof(buf));
    if (got == 0) return false;
    if (!ZYAN_SUCCESS(ZydisDecoderDecodeFull(&m_dec, buf, got, &out.ins, out.ops))) return false;
    out.address = address;
    out.text = FormatInsn(m_fmt, out.ins, out.ops, address);
    return true;
}

bool Lifter::BranchTarget(const Insn& in, uint64_t& target) const
{
    if (in.ops[0].type != ZYDIS_OPERAND_TYPE_IMMEDIATE) return false;
    return ZYAN_SUCCESS(ZydisCalcAbsoluteAddress(&in.ins, &in.ops[0], in.address, &target));
}

std::string Lifter::Ident(uint64_t a) const
{
    ModuleInfo mod;
    char buf[256];
    if (m_proc.ModuleFromAddress(a, mod))
    {
        std::string n = mod.name;
        for (char& c : n)
            if (!isalnum((unsigned char)c)) c = '_';
        snprintf(buf, sizeof(buf), "%s_sub_%llX", n.c_str(), (unsigned long long)(a - mod.base));
    }
    else snprintf(buf, sizeof(buf), "sub_%llX", (unsigned long long)a);
    return buf;
}

bool Lifter::Collect(uint64_t entry, std::string& error)
{
    std::vector<uint64_t> work{ entry };
    while (!work.empty())
    {
        uint64_t a = work.back();
        work.pop_back();
        if (m_insns.count(a) || !InFunction(a)) continue;
        if (m_insns.size() >= kMaxInstructions)
        {
            m_truncated = true;
            break;
        }

        Insn in;
        if (!Decode(a, in))
        {
            if (a == entry)
            {
                error = "Could not read or decode code at " + Hex(a);
                return false;
            }
            continue;
        }
        m_insns[a] = in;

        uint64_t next = a + in.ins.length;
        uint64_t target = 0;
        switch (in.ins.meta.category)
        {
        case ZYDIS_CATEGORY_RET: break;
        case ZYDIS_CATEGORY_UNCOND_BR:
            if (BranchTarget(in, target) && InFunction(target)) work.push_back(target);
            break;
        case ZYDIS_CATEGORY_COND_BR:
            if (BranchTarget(in, target) && InFunction(target)) work.push_back(target);
            work.push_back(next);
            break;
        default:
            if (in.ins.mnemonic == ZYDIS_MNEMONIC_UD2 || in.ins.mnemonic == ZYDIS_MNEMONIC_HLT) break;
            work.push_back(next);
            break;
        }
    }
    return !m_insns.empty();
}

// --- expressions ------------------------------------------------------------

std::string Lifter::ReadReg(ZydisRegister r)
{
    ZydisRegister full = ZydisRegisterGetLargestEnclosing(m_mode, r);
    std::string name = ZydisRegisterGetString(full);
    m_used.insert(name);
    if (!m_written.count(name)) m_inputs.insert(name);
    int bits = RegBits(r);
    if (bits == RegBits(full)) return name;
    if (r == ZYDIS_REGISTER_AH || r == ZYDIS_REGISTER_CH || r == ZYDIS_REGISTER_DH || r == ZYDIS_REGISTER_BH)
        return "(uint8_t)(" + name + " >> 8)";
    return "(" + UIntType(bits) + ")" + name;
}

void Lifter::WriteReg(ZydisRegister r, const std::string& value)
{
    ZydisRegister full = ZydisRegisterGetLargestEnclosing(m_mode, r);
    std::string name = ZydisRegisterGetString(full);
    m_used.insert(name);
    m_written.insert(name);
    if (name == RetReg()) m_returnsValue = true;
    int bits = RegBits(r);

    if (bits == RegBits(full))
    {
        Emit(name + " = " + value + ";");
        return;
    }
    if (r == ZYDIS_REGISTER_AH || r == ZYDIS_REGISTER_CH || r == ZYDIS_REGISTER_DH || r == ZYDIS_REGISTER_BH)
    {
        Emit(name + " = (" + name + " & ~0xFF00ull) | ((" + Paren(value) + " & 0xFF) << 8);");
        return;
    }
    // x64 zero-extends a 32-bit write into the whole register.
    if (bits == 32 && m_x64)
    {
        Emit(name + " = " + (IsLiteral(value) ? value : Cast("uint32_t", value)) + ";");
        return;
    }
    uint64_t mask = (1ull << bits) - 1;
    Emit(name + " = (" + name + " & " + Hex(~mask) + ") | (" + Paren(value) + " & " + Hex(mask) + ");");
}

std::string Lifter::AddressOf(const ZydisDecodedOperand& op)
{
    if (op.mem.base == ZYDIS_REGISTER_RIP)
    {
        uint64_t abs = 0;
        if (ZYAN_SUCCESS(ZydisCalcAbsoluteAddress(&m_cur->ins, &op, m_cur->address, &abs))) return Hex(abs);
    }

    std::string e;
    auto add = [&e](const std::string& term) { e = e.empty() ? term : e + " + " + term; };
    if (op.mem.segment == ZYDIS_REGISTER_FS) { add("__fs_base"); m_used.insert("__fs_base"); }
    else if (op.mem.segment == ZYDIS_REGISTER_GS) { add("__gs_base"); m_used.insert("__gs_base"); }
    if (op.mem.base != ZYDIS_REGISTER_NONE) add(ReadReg(op.mem.base));
    if (op.mem.index != ZYDIS_REGISTER_NONE)
    {
        std::string idx = ReadReg(op.mem.index);
        add(op.mem.scale > 1 ? idx + " * " + std::to_string(op.mem.scale) : idx);
    }
    if (op.mem.disp.has_displacement && op.mem.disp.value != 0)
    {
        int64_t d = op.mem.disp.value;
        if (e.empty()) add(Hex((uint64_t)d));
        else if (d < 0) e += " - " + Hex((uint64_t)(-d));
        else e += " + " + Hex((uint64_t)d);
    }
    if (e.empty()) e = "0";
    return e;
}

std::string Lifter::Immediate(const ZydisDecodedOperand& op) const
{
    if (op.imm.is_signed && op.imm.value.s < 0) return "-" + Hex(0 - op.imm.value.u);
    uint64_t v = op.imm.value.u;
    if (op.size > 0 && op.size < 64) v &= (1ull << op.size) - 1;
    return Hex(v);
}

std::string Lifter::ReadOp(const ZydisDecodedOperand& op)
{
    switch (op.type)
    {
    case ZYDIS_OPERAND_TYPE_REGISTER: return ReadReg(op.reg.value);
    case ZYDIS_OPERAND_TYPE_IMMEDIATE: return Immediate(op);
    case ZYDIS_OPERAND_TYPE_MEMORY: return "*(" + UIntType(op.size) + "*)(" + AddressOf(op) + ")";
    default: return "0";
    }
}

void Lifter::Assign(const ZydisDecodedOperand& dst, const std::string& value)
{
    if (dst.type == ZYDIS_OPERAND_TYPE_REGISTER) WriteReg(dst.reg.value, value);
    else if (dst.type == ZYDIS_OPERAND_TYPE_MEMORY)
        Emit("*(" + UIntType(dst.size) + "*)(" + AddressOf(dst) + ") = " + value + ";");
}

void Lifter::SetCompare(const std::string& lhs, const std::string& rhs, int bits)
{
    m_cmp = { true, lhs, rhs, bits };
}

std::string Lifter::Cond(const Insn& in, bool invert) const
{
    std::string name = ZydisMnemonicGetString(in.ins.mnemonic);
    std::string cc = name;
    if (cc.rfind("set", 0) == 0) cc = cc.substr(3);
    else if (cc.rfind("cmov", 0) == 0) cc = cc.substr(4);
    else if (cc.rfind("j", 0) == 0) cc = cc.substr(1);

    // Canonicalise the condition code.
    auto canon = [](std::string c) -> std::string {
        if (c == "e") return "z";
        if (c == "ne") return "nz";
        if (c == "nge") return "l";
        if (c == "nl") return "ge";
        if (c == "ng") return "le";
        if (c == "nle") return "g";
        if (c == "c" || c == "nae") return "b";
        if (c == "nb" || c == "nc") return "ae";
        if (c == "na") return "be";
        if (c == "nbe") return "a";
        return c;
    };
    cc = canon(cc);
    if (invert)
    {
        static const std::map<std::string, std::string> neg = {
            { "z", "nz" },  { "nz", "z" }, { "l", "ge" }, { "ge", "l" }, { "le", "g" }, { "g", "le" },
            { "b", "ae" },  { "ae", "b" }, { "be", "a" }, { "a", "be" }, { "s", "ns" }, { "ns", "s" },
            { "o", "no" },  { "no", "o" }, { "p", "np" }, { "np", "p" },
        };
        auto it = neg.find(cc);
        if (it != neg.end()) cc = it->second;
        else return "!(" + Cond(in, false) + ")";
    }

    if (!m_cmp.valid) return "flags_" + cc;
    const std::string& L = m_cmp.lhs;
    const std::string& R = m_cmp.rhs;
    const int b = m_cmp.bits;

    if (cc == "z") return L + " == " + R;
    if (cc == "nz") return L + " != " + R;
    if (cc == "l") return Signed(L, b) + " < " + Signed(R, b);
    if (cc == "le") return Signed(L, b) + " <= " + Signed(R, b);
    if (cc == "g") return Signed(L, b) + " > " + Signed(R, b);
    if (cc == "ge") return Signed(L, b) + " >= " + Signed(R, b);
    if (cc == "b") return L + " < " + R;
    if (cc == "be") return L + " <= " + R;
    if (cc == "a") return L + " > " + R;
    if (cc == "ae") return L + " >= " + R;
    if (cc == "s") return Signed("(" + L + ") - (" + R + ")", b) + " < 0";
    if (cc == "ns") return Signed("(" + L + ") - (" + R + ")", b) + " >= 0";
    return "flags_" + cc;
}

std::string Lifter::BinaryExpr(ZydisMnemonic m, const std::string& a, const std::string& b, int bits) const
{
    switch (m)
    {
    case ZYDIS_MNEMONIC_ADD:
    case ZYDIS_MNEMONIC_ADC: return a + " + " + b;
    case ZYDIS_MNEMONIC_SUB:
    case ZYDIS_MNEMONIC_SBB: return a + " - " + b;
    case ZYDIS_MNEMONIC_AND: return a + " & " + b;
    case ZYDIS_MNEMONIC_OR: return a + " | " + b;
    case ZYDIS_MNEMONIC_XOR: return a + " ^ " + b;
    case ZYDIS_MNEMONIC_SHL: return a + " << " + b;
    case ZYDIS_MNEMONIC_SHR: return a + " >> " + b;
    case ZYDIS_MNEMONIC_SAR: return Signed(a, bits) + " >> " + b;
    case ZYDIS_MNEMONIC_ROL: return "__rotl(" + a + ", " + b + ")";
    case ZYDIS_MNEMONIC_ROR: return "__rotr(" + a + ", " + b + ")";
    default: return a;
    }
}

void Lifter::Unsupported(const Insn& in)
{
    Emit("/* " + in.text + " */");
    m_cmp.valid = false;
}

void Lifter::Lift(const Insn& in)
{
    const ZydisDecodedInstruction& ins = in.ins;
    const ZydisDecodedOperand* ops = in.ops;
    const int n = ins.operand_count_visible;

    for (int i = 0; i < n; i++)
        if (ops[i].type == ZYDIS_OPERAND_TYPE_REGISTER && !IsGprClass(ops[i].reg.value)) return Unsupported(in);

    switch (ins.meta.category)
    {
    case ZYDIS_CATEGORY_CALL:
    {
        m_hasCall = true;
        std::string callee;
        uint64_t target = 0;
        if (BranchTarget(in, target)) callee = Ident(target);
        else callee = "((" + std::string(m_x64 ? "uint64_t" : "uint32_t") + "(*)(@ARGTYPES@))(" + ReadOp(ops[0]) + "))";
        m_used.insert(RetReg());
        m_written.insert(RetReg());
        m_returnsValue = true;
        Emit(RetReg() + " = " + callee + "(@ARGS@);");
        m_cmp.valid = false;
        return;
    }
    case ZYDIS_CATEGORY_SETCC: Assign(ops[0], "(" + Cond(in, false) + ")"); return;
    case ZYDIS_CATEGORY_CMOV:
        Assign(ops[0], ReadOp(ops[1]));
        if (!m_block->stmts.empty()) m_block->stmts.back().insert(0, "if (" + Cond(in, false) + ") ");
        return;
    default: break;
    }

    switch (ins.mnemonic)
    {
    case ZYDIS_MNEMONIC_NOP: return;
    case ZYDIS_MNEMONIC_INT3: Emit("__debugbreak();"); return;

    case ZYDIS_MNEMONIC_MOV:
    case ZYDIS_MNEMONIC_MOVZX: Assign(ops[0], ReadOp(ops[1])); return;

    case ZYDIS_MNEMONIC_MOVSX:
    case ZYDIS_MNEMONIC_MOVSXD: Assign(ops[0], Signed(ReadOp(ops[1]), ops[1].size)); return;

    case ZYDIS_MNEMONIC_LEA: Assign(ops[0], AddressOf(ops[1])); return;

    case ZYDIS_MNEMONIC_ADD:
    case ZYDIS_MNEMONIC_SUB:
    case ZYDIS_MNEMONIC_AND:
    case ZYDIS_MNEMONIC_OR:
    case ZYDIS_MNEMONIC_XOR:
    case ZYDIS_MNEMONIC_SHL:
    case ZYDIS_MNEMONIC_SHR:
    case ZYDIS_MNEMONIC_SAR:
    case ZYDIS_MNEMONIC_ADC:
    case ZYDIS_MNEMONIC_SBB:
    case ZYDIS_MNEMONIC_ROL:
    case ZYDIS_MNEMONIC_ROR:
    {
        if (n != 2) return Unsupported(in);
        int bits = ops[0].size;
        bool self = ops[0].type == ZYDIS_OPERAND_TYPE_REGISTER && ops[1].type == ZYDIS_OPERAND_TYPE_REGISTER &&
                    ops[0].reg.value == ops[1].reg.value;
        if (self && (ins.mnemonic == ZYDIS_MNEMONIC_XOR || ins.mnemonic == ZYDIS_MNEMONIC_SUB))
            Assign(ops[0], "0");
        else
            Assign(ops[0], BinaryExpr(ins.mnemonic, ReadOp(ops[0]), ReadOp(ops[1]), bits));
        SetCompare(ReadOp(ops[0]), "0", bits);
        return;
    }

    case ZYDIS_MNEMONIC_IMUL:
        if (n == 2) Assign(ops[0], ReadOp(ops[0]) + " * " + ReadOp(ops[1]));
        else if (n == 3) Assign(ops[0], ReadOp(ops[1]) + " * " + ReadOp(ops[2]));
        else return Unsupported(in);
        SetCompare(ReadOp(ops[0]), "0", ops[0].size);
        return;

    case ZYDIS_MNEMONIC_INC:
    case ZYDIS_MNEMONIC_DEC:
        Assign(ops[0], ReadOp(ops[0]) + (ins.mnemonic == ZYDIS_MNEMONIC_INC ? " + 1" : " - 1"));
        SetCompare(ReadOp(ops[0]), "0", ops[0].size);
        return;

    case ZYDIS_MNEMONIC_NEG:
        Assign(ops[0], "-" + ReadOp(ops[0]));
        SetCompare(ReadOp(ops[0]), "0", ops[0].size);
        return;

    case ZYDIS_MNEMONIC_NOT: Assign(ops[0], "~" + ReadOp(ops[0])); return;

    case ZYDIS_MNEMONIC_CMP: SetCompare(ReadOp(ops[0]), ReadOp(ops[1]), ops[0].size); return;

    case ZYDIS_MNEMONIC_TEST:
    {
        bool same = ops[0].type == ZYDIS_OPERAND_TYPE_REGISTER && ops[1].type == ZYDIS_OPERAND_TYPE_REGISTER &&
                    ops[0].reg.value == ops[1].reg.value;
        if (same) SetCompare(ReadOp(ops[0]), "0", ops[0].size);
        else SetCompare("(" + ReadOp(ops[0]) + " & " + ReadOp(ops[1]) + ")", "0", ops[0].size);
        return;
    }

    case ZYDIS_MNEMONIC_PUSH: Emit("push(" + ReadOp(ops[0]) + ");"); return;
    case ZYDIS_MNEMONIC_POP: Assign(ops[0], "pop()"); return;

    case ZYDIS_MNEMONIC_LEAVE:
        WriteReg(m_x64 ? ZYDIS_REGISTER_RSP : ZYDIS_REGISTER_ESP, ReadReg(m_x64 ? ZYDIS_REGISTER_RBP : ZYDIS_REGISTER_EBP));
        WriteReg(m_x64 ? ZYDIS_REGISTER_RBP : ZYDIS_REGISTER_EBP, "pop()");
        return;

    case ZYDIS_MNEMONIC_CDQE:
        if (!m_x64) return Unsupported(in);
        WriteReg(ZYDIS_REGISTER_RAX, "(int64_t)(int32_t)" + ReadReg(ZYDIS_REGISTER_EAX));
        return;
    case ZYDIS_MNEMONIC_CWDE: WriteReg(ZYDIS_REGISTER_EAX, "(int32_t)(int16_t)" + ReadReg(ZYDIS_REGISTER_AX)); return;
    case ZYDIS_MNEMONIC_CDQ: WriteReg(ZYDIS_REGISTER_EDX, Signed(ReadReg(ZYDIS_REGISTER_EAX), 32) + " >> 31"); return;
    case ZYDIS_MNEMONIC_CQO:
        if (!m_x64) return Unsupported(in);
        WriteReg(ZYDIS_REGISTER_RDX, Signed(ReadReg(ZYDIS_REGISTER_RAX), 64) + " >> 63");
        return;

    default: return Unsupported(in);
    }
}

// --- block building ---------------------------------------------------------

void Lifter::SetTerminator(Block& b, const Insn& in)
{
    uint64_t next = in.address + in.ins.length;
    uint64_t t = 0;
    switch (in.ins.meta.category)
    {
    case ZYDIS_CATEGORY_RET:
        b.kind = Block::Return;
        return;
    case ZYDIS_CATEGORY_UNCOND_BR:
        if (BranchTarget(in, t))
        {
            if (InFunction(t)) { b.kind = Block::Jump; b.taken = t; }
            else { b.kind = Block::Return; b.retText = "return " + Ident(t) + "(@ARGS@);"; }
        }
        else { b.stmts.push_back("/* indirect jump to " + ReadOp(in.ops[0]) + " */"); b.kind = Block::End; }
        return;
    case ZYDIS_CATEGORY_COND_BR:
        if (BranchTarget(in, t) && InFunction(t))
        {
            b.kind = Block::Branch;
            b.taken = t;
            b.fall = next;
            b.condT = Cond(in, false);
            b.condF = Cond(in, true);
        }
        else if (BranchTarget(in, t))
        {
            b.stmts.push_back("if (" + Cond(in, false) + ") return " + Ident(t) + "(@ARGS@);");
            b.kind = Block::Fall;
        }
        else
        {
            b.stmts.push_back("/* if (" + Cond(in, false) + ") jump to " + ReadOp(in.ops[0]) + " */");
            b.kind = Block::Fall;
        }
        return;
    default:
        return;
    }
}

void Lifter::BuildBlocks(uint64_t entry)
{
    std::vector<uint64_t> addrs;
    addrs.reserve(m_insns.size());
    for (auto& kv : m_insns) addrs.push_back(kv.first);
    std::sort(addrs.begin(), addrs.end());

    std::set<uint64_t> leaders;
    leaders.insert(entry);
    for (uint64_t a : addrs)
    {
        const Insn& in = m_insns[a];
        uint64_t next = a + in.ins.length;
        auto cat = in.ins.meta.category;
        uint64_t t = 0;
        if (cat == ZYDIS_CATEGORY_RET || cat == ZYDIS_CATEGORY_UNCOND_BR || cat == ZYDIS_CATEGORY_COND_BR)
            if (m_insns.count(next)) leaders.insert(next);
        if ((cat == ZYDIS_CATEGORY_UNCOND_BR || cat == ZYDIS_CATEGORY_COND_BR) && BranchTarget(in, t) &&
            InFunction(t) && m_insns.count(t))
            leaders.insert(t);
    }

    Block* cur = nullptr;
    for (uint64_t a : addrs)
    {
        if (!cur || leaders.count(a))
        {
            m_blocks.push_back(Block{});
            cur = &m_blocks.back();
            cur->start = a;
            m_idx[a] = (int)m_blocks.size() - 1;
        }
        m_block = cur;
        const Insn& in = m_insns[a];
        m_cur = &in;
        auto cat = in.ins.meta.category;
        if (cat == ZYDIS_CATEGORY_RET || cat == ZYDIS_CATEGORY_UNCOND_BR || cat == ZYDIS_CATEGORY_COND_BR)
            SetTerminator(*cur, in);
        else
            Lift(in);
    }
    m_cur = nullptr;
    m_block = nullptr;

    // A block that ran into the next leader without a terminator falls into it.
    for (int i = 0; i < (int)m_blocks.size(); i++)
    {
        Block& b = m_blocks[i];
        if (b.kind == Block::Fall && b.fall == 0)
        {
            if (i + 1 < (int)m_blocks.size()) b.fall = m_blocks[i + 1].start;
            else b.kind = Block::End;
        }
    }

    m_preds.assign(m_blocks.size(), {});
    for (int i = 0; i < (int)m_blocks.size(); i++)
        for (int s : Succs(i))
            if (s >= 0) m_preds[s].push_back(i);
}

std::vector<int> Lifter::Succs(int i) const
{
    const Block& b = m_blocks[i];
    switch (b.kind)
    {
    case Block::Jump: return { Idx(b.taken) };
    case Block::Branch: return { Idx(b.taken), Idx(b.fall) };
    case Block::Fall: return { Idx(b.fall) };
    default: return {};
    }
}

// --- structuring ------------------------------------------------------------

bool Lifter::SimpleRegion(int lo, int hi, int brk, int cont) const
{
    if (lo >= hi) return false;
    for (int j = lo; j < hi; j++)
        for (int s : Succs(j))
        {
            if (s < 0) return false; // an unresolved target: do not try to structure it
            if (s == brk || s == cont) continue;
            if (s >= lo && s <= hi) continue; // inside, or to the join (hi)
            return false;
        }
    for (int j = lo + 1; j < hi; j++)
        for (int p : m_preds[j])
            if (p < lo || p >= hi) return false; // entered from outside
    return true;
}

bool Lifter::DetectLoop(int i, int end, int& latch, int& exitIdx) const
{
    int L = -1;
    for (int k = end - 1; k >= i && L < 0; k--)
        for (int s : Succs(k))
            if (s == i) { L = k; break; }
    if (L < 0) return false;

    int exit = -2;
    for (int j = i; j <= L; j++)
        for (int s : Succs(j))
        {
            if (s < 0) return false;
            if (s >= i && s <= L) continue;
            if (exit == -2) exit = s;
            else if (exit != s) return false; // more than one way out: leave it to goto
        }
    for (int j = i + 1; j <= L; j++)
        for (int p : m_preds[j])
            if (p < i || p > L) return false; // entered somewhere other than the header

    latch = L;
    exitIdx = (exit == -2) ? -1 : exit;
    return true;
}

void Lifter::EmitLoop(int i, int L, int exitIdx, int indent, std::string& out)
{
    const int bodyEnd = L + 1;
    const int brk = exitIdx;
    const int cont = i;
    Block& head = m_blocks[i];
    Block& latch = m_blocks[L];

    bool whileSugar = head.kind == Block::Branch && Idx(head.taken) == exitIdx && head.stmts.empty();
    bool doWhile = !whileSugar && latch.kind == Block::Branch && Idx(latch.taken) == i;

    if (whileSugar)
    {
        if (head.needLabel) out += Ind(indent) + Label(i) + ":;\n";
        out += Ind(indent) + "while (" + head.condF + ")\n" + Ind(indent) + "{\n";
        EmitRange(i + 1, bodyEnd, indent + 1, brk, cont, bodyEnd, out);
        out += Ind(indent) + "}\n";
    }
    else if (doWhile)
    {
        out += Ind(indent) + "do\n" + Ind(indent) + "{\n";
        EmitRange(i, L, indent + 1, brk, cont, L, out, i);
        if (latch.needLabel) out += Ind(indent + 1) + Label(L) + ":;\n";
        for (const auto& s : latch.stmts) out += Ind(indent + 1) + s + "\n";
        out += Ind(indent) + "} while (" + latch.condT + ");\n";
    }
    else
    {
        out += Ind(indent) + "while (1)\n" + Ind(indent) + "{\n";
        EmitRange(i, bodyEnd, indent + 1, brk, cont, bodyEnd, out, i);
        out += Ind(indent) + "}\n";
    }
}

void Lifter::EmitRange(int begin, int end, int indent, int brk, int cont, int natExit, std::string& out, int noLoopAt)
{
    int i = begin;
    while (i < end)
    {
        int latch = 0, exitIdx = 0;
        if (i != noLoopAt && DetectLoop(i, end, latch, exitIdx))
        {
            EmitLoop(i, latch, exitIdx, indent, out);
            i = latch + 1;
            continue;
        }

        Block& b = m_blocks[i];
        if (b.needLabel) out += Ind(indent) + Label(i) + ":;\n";
        for (const auto& s : b.stmts) out += Ind(indent) + s + "\n";

        const bool last = (i + 1 == end);
        switch (b.kind)
        {
        case Block::Return:
            out += Ind(indent) + (b.retText.empty() ? (m_returnsValue ? "return rax;" : "return;") : b.retText) + "\n";
            i++;
            break;

        case Block::End:
            i++;
            break;

        case Block::Fall:
        {
            int f = Idx(b.fall);
            if (f == cont && !last) out += Ind(indent) + "continue;\n";
            else if (f == brk && f != i + 1) out += Ind(indent) + "break;\n";
            i++;
            break;
        }

        case Block::Jump:
        {
            int t = Idx(b.taken);
            if (t < 0) out += Ind(indent) + "goto loc_" + Hex(b.taken).substr(2) + "; /* outside */\n";
            else if (t == cont) { if (!last) out += Ind(indent) + "continue;\n"; }
            else if (t == brk) out += Ind(indent) + "break;\n";
            else if (t == i + 1) { /* natural */ }
            else if (t == natExit && last) { /* natural exit from the region */ }
            else { m_blocks[t].needLabel = true; out += Ind(indent) + "goto " + Label(t) + ";\n"; }
            i++;
            break;
        }

        case Block::Branch:
        {
            int t = Idx(b.taken), f = Idx(b.fall);
            if (t == i + 1 && f == i + 1) { i++; break; } // degenerate

            if (f == i + 1 && t > i + 1 && t <= end && SimpleRegion(i + 1, t, brk, cont))
            {
                int elseJoin = -1;
                if (t - 1 >= i + 1 && m_blocks[t - 1].kind == Block::Jump)
                {
                    int J = Idx(m_blocks[t - 1].taken);
                    if (J > t && J <= end && SimpleRegion(t, J, brk, cont)) elseJoin = J;
                }
                out += Ind(indent) + "if (" + b.condF + ")\n" + Ind(indent) + "{\n";
                EmitRange(i + 1, t, indent + 1, brk, cont, elseJoin >= 0 ? elseJoin : t, out);
                if (elseJoin >= 0)
                {
                    out += Ind(indent) + "}\n" + Ind(indent) + "else\n" + Ind(indent) + "{\n";
                    EmitRange(t, elseJoin, indent + 1, brk, cont, elseJoin, out);
                    out += Ind(indent) + "}\n";
                    i = elseJoin;
                }
                else { out += Ind(indent) + "}\n"; i = t; }
                break;
            }

            if (t < 0) out += Ind(indent) + "if (" + b.condT + ") goto loc_" + Hex(b.taken).substr(2) + "; /* outside */\n";
            else if (t == cont) out += Ind(indent) + "if (" + b.condT + ") continue;\n";
            else if (t == brk) out += Ind(indent) + "if (" + b.condT + ") break;\n";
            else if (t == i + 1) { /* taken == fall */ }
            else { m_blocks[t].needLabel = true; out += Ind(indent) + "if (" + b.condT + ") goto " + Label(t) + ";\n"; }
            i++;
            break;
        }
        }
    }
}

// --- finishing --------------------------------------------------------------

void Lifter::Finalize()
{
    // Arguments actually referenced, used both for the signature and for calls.
    std::vector<std::string> argList;
    for (const auto& r : ArgRegs())
        if (m_used.count(r)) argList.push_back(r);
    std::string args = Join(argList, ", ");
    std::string argtypes = argList.empty() ? "void" : Join(std::vector<std::string>(argList.size(), "uint64_t"), ", ");

    for (auto& b : m_blocks)
    {
        for (auto& s : b.stmts) { ReplaceAll(s, "@ARGS@", args); ReplaceAll(s, "@ARGTYPES@", argtypes); }
        ReplaceAll(b.retText, "@ARGS@", args);
        ReplaceAll(b.retText, "@ARGTYPES@", argtypes);
    }
}

bool Lifter::Run(uint64_t address, std::string& out, std::string& error)
{
    uint64_t begin = 0, end = 0;
    m_bounded = FindFunctionBounds(m_proc, address, begin, end);
    uint64_t entry = m_bounded ? begin : address;
    m_lo = m_bounded ? begin : (address > kUnboundedRange ? address - kUnboundedRange : 0);
    m_hi = m_bounded ? end : address + kUnboundedRange;

    if (!Collect(entry, error)) return false;
    BuildBlocks(entry);
    Finalize();

    const int N = (int)m_blocks.size();
    std::string scratch;
    EmitRange(0, N, 1, -1, -1, N, scratch); // first pass just marks backward goto labels
    std::string body;
    EmitRange(0, N, 1, -1, -1, N, body);

    // Signature from the arguments that are read before being written.
    std::vector<std::string> params;
    std::set<std::string> paramSet;
    for (const auto& r : ArgRegs())
        if (m_inputs.count(r)) { params.push_back("uint64_t " + r); paramSet.insert(r); }

    out = "// " + m_proc.Symbolize(entry) + "\n";
    out += RetType() + " " + Ident(entry) + "(" + (params.empty() ? "void" : Join(params, ", ")) + ")\n{\n";
    for (const auto& r : m_used)
        if (!paramSet.count(r)) out += "    uint64_t " + r + ";\n";

    // Drop a bare trailing "return;" - the closing brace already returns.
    if (!m_returnsValue)
    {
        std::string tail = Ind(1) + "return;\n";
        if (body.size() >= tail.size() && body.compare(body.size() - tail.size(), tail.size(), tail) == 0)
            body.erase(body.size() - tail.size());
    }
    out += body;
    out += "}\n";
    if (m_truncated) out += "// Truncated after " + std::to_string(kMaxInstructions) + " instructions.\n";
    return true;
}
} // namespace

bool DecompileFunction(const Process& proc, uint64_t address, std::string& out, std::string& error)
{
    if (!proc.IsOpen())
    {
        error = "No process attached";
        return false;
    }
    Lifter lifter(proc, proc.Is64());
    return lifter.Run(address, out, error);
}

namespace
{
bool IsIdent(char c) { return isalnum((unsigned char)c) || c == '_'; }

// Replaces the whole word `from` (not part of a longer name) with `to`.
void ReplaceWord(std::string& s, const std::string& from, const std::string& to)
{
    for (size_t at = s.find(from); at != std::string::npos; at = s.find(from, at))
    {
        const bool l = at > 0 && IsIdent(s[at - 1]), r = at + from.size() < s.size() && IsIdent(s[at + from.size()]);
        if (l || r) { at += from.size(); continue; }
        s.replace(at, from.size(), to);
        at += to.size();
    }
}

// *(uint32_t*)(expr) -> Mem<uint32_t>(expr), innermost first so nested ones come out right.
void DerefToMem(std::string& s)
{
    for (int guard = 0; guard < 64; guard++)
    {
        size_t best = std::string::npos;
        for (size_t at = s.find("*("); at != std::string::npos; at = s.find("*(", at + 1))
        {
            const size_t star = s.find("*)(", at + 2);
            if (star == std::string::npos) break;
            const std::string type = s.substr(at + 2, star - at - 2);
            bool ok = !type.empty();
            for (char c : type) ok &= IsIdent(c);
            if (ok) best = at; // keep the last one: the innermost of a nest
        }
        if (best == std::string::npos) return;
        const size_t star = s.find("*)(", best + 2);
        const std::string type = s.substr(best + 2, star - best - 2);
        const size_t open = star + 2;
        int depth = 0;
        size_t close = std::string::npos;
        for (size_t i = open; i < s.size(); i++)
        {
            if (s[i] == '(') depth++;
            else if (s[i] == ')' && --depth == 0) { close = i; break; }
        }
        if (close == std::string::npos) return;
        const std::string inner = s.substr(open + 1, close - open - 1);
        s.replace(best, close + 1 - best, "Mem<" + type + ">(" + inner + ")");
    }
}

// Mem<T>(rsp + 0x28) -> local_28: the function's own stack slots.
void StackSlots(std::string& s)
{
    for (size_t at = s.find("Mem<"); at != std::string::npos; at = s.find("Mem<", at + 1))
    {
        const size_t gt = s.find(">(", at);
        if (gt == std::string::npos) return;
        size_t i = gt + 2;
        if (s.compare(i, 3, "rsp") != 0 || (i + 3 < s.size() && IsIdent(s[i + 3]))) continue;
        i += 3;
        std::string off = "0";
        if (s.compare(i, 5, " + 0x") == 0)
        {
            size_t j = i + 5;
            while (j < s.size() && isxdigit((unsigned char)s[j])) j++;
            off = s.substr(i + 5, j - i - 5);
            i = j;
        }
        if (i >= s.size() || s[i] != ')') continue;
        s.replace(at, i + 1 - at, "local_" + off);
    }
}
// Index of the ')' matching the '(' at `open`, or npos.
size_t MatchParen(const std::string& s, size_t open)
{
    int depth = 0;
    for (size_t i = open; i < s.size(); i++)
    {
        if (s[i] == '(') depth++;
        else if (s[i] == ')' && --depth == 0) return i;
    }
    return std::string::npos;
}

// ((uint64_t(*)(uint64_t, uint64_t))(p))(args) -> Fn<uint64_t(uint64_t, uint64_t)>(p)(args)
void PointerCalls(std::string& s)
{
    for (size_t at = s.find("(("); at != std::string::npos; at = s.find("((", at + 1))
    {
        size_t i = at + 2;
        while (i < s.size() && IsIdent(s[i])) i++;
        if (i == at + 2 || s.compare(i, 4, "(*)(") != 0) continue;
        const std::string ret = s.substr(at + 2, i - at - 2);
        const size_t argsOpen = i + 3, argsClose = MatchParen(s, argsOpen);
        if (argsClose == std::string::npos || s.compare(argsClose, 3, "))(") != 0) continue;
        const size_t ptrOpen = argsClose + 2, ptrClose = MatchParen(s, ptrOpen);
        if (ptrClose == std::string::npos || ptrClose + 1 >= s.size() || s[ptrClose + 1] != ')') continue;
        const std::string sig = ret + s.substr(argsOpen, argsClose - argsOpen + 1);
        const std::string ptr = s.substr(ptrOpen + 1, ptrClose - ptrOpen - 1);
        const std::string rep = "Fn<" + sig + ">(" + ptr + ")";
        s.replace(at, ptrClose + 2 - at, rep);
    }
}

// Hex literals that are addresses in a module, as Module("x") + 0x.. so they still work after a restart.
void Addresses(std::string& s, const std::function<std::string(uint64_t)>& where)
{
    if (!where) return;
    for (size_t at = s.find("0x"); at != std::string::npos; at = s.find("0x", at + 1))
    {
        if (at > 0 && (IsIdent(s[at - 1]) || s[at - 1] == '-')) continue;
        size_t j = at + 2;
        while (j < s.size() && isxdigit((unsigned char)s[j])) j++;
        if (j - at - 2 < 5 || j - at - 2 > 16 || (j < s.size() && IsIdent(s[j]))) continue;
        const uint64_t v = strtoull(s.c_str() + at + 2, nullptr, 16);
        const std::string r = v >= 0x10000 ? where(v) : std::string();
        if (r.empty()) continue;
        s.replace(at, j - at, r);
        at += r.size() - 1;
    }
}
} // namespace

std::vector<std::string> TidyForHook(const std::string& pseudo, int maxLines, int& omitted,
                                     const std::function<std::string(uint64_t)>& where)
{
    omitted = 0;
    std::vector<std::string> lines;
    {
        std::istringstream in(pseudo);
        std::string l;
        while (std::getline(in, l))
        {
            if (!l.empty() && l.back() == '\r') l.pop_back();
            lines.push_back(l);
        }
    }
    // Only the body: between the signature's "{" and the closing "}".
    size_t b = 0, e = lines.size();
    while (b < lines.size() && lines[b] != "{") b++;
    while (e > b + 1 && lines[e - 1] != "}") e--;
    if (b == 0 || b >= lines.size() || e <= b + 1) return {};
    // The arguments: the registers in the signature, in the x64 order.
    static const char* const kArgRegs[4] = { "rcx", "rdx", "r8", "r9" };
    bool isArg[4] = {}, written[4] = {};
    for (int r = 0; r < 4; r++) isArg[r] = lines[b - 1].find(std::string("uint64_t ") + kArgRegs[r]) != std::string::npos;

    std::vector<std::string> out;
    for (size_t k = b + 1; k + 1 < e; k++)
    {
        std::string s = lines[k];
        if (s.compare(0, 4, "    ") == 0) s.erase(0, 4);
        const size_t ind = s.find_first_not_of(' ');
        if (ind == std::string::npos) continue;
        const std::string t = s.substr(ind);
        // Register declarations: the hook has its own names.
        if (ind == 0 && t.rfind("uint64_t ", 0) == 0 && t.back() == ';' && t.find(' ', 9) == std::string::npos) continue;
        // An instruction the lifter kept as assembly.
        if (t.rfind("/*", 0) == 0 && t.size() >= 4 && t.compare(t.size() - 2, 2, "*/") == 0) { omitted++; continue; }
        // Stack frame bookkeeping and padding.
        if (t.rfind("push(", 0) == 0 || t.find(" = pop();") != std::string::npos) continue;
        if (t.rfind("rsp = ", 0) == 0 || t.rfind("esp = ", 0) == 0 || t == "rbp = rsp;" || t == "ebp = esp;") continue;
        // "mov rax, rsp" opening the function: a frame base for saving registers, not the game's logic.
        if (out.empty() && t.size() > 9 && t.compare(t.size() - 9, 9, " = rsp;") == 0 &&
            t.find(' ') == t.size() - 9)
            continue;
        if (t == "__debugbreak();") continue;
        out.push_back(s);
    }

    // Labels: L1, L2, ... in the order they first appear.
    std::map<std::string, std::string> labels;
    for (std::string& s : out)
        for (size_t at = s.find("L_"); at != std::string::npos; at = s.find("L_", at + 1))
        {
            if (at > 0 && IsIdent(s[at - 1])) continue;
            size_t j = at + 2;
            while (j < s.size() && isxdigit((unsigned char)s[j])) j++;
            if (j == at + 2 || (j < s.size() && IsIdent(s[j]))) continue;
            const std::string old = s.substr(at, j - at);
            auto it = labels.find(old);
            if (it == labels.end()) it = labels.emplace(old, "L" + std::to_string(labels.size() + 1)).first;
            s.replace(at, j - at, it->second);
        }

    for (std::string& s : out)
    {
        const size_t ind = s.find_first_not_of(' ');
        if (s.size() > 2 && s.compare(s.size() - 2, 2, ":;") == 0) s.pop_back(); // "L1:;" -> "L1:"
        DerefToMem(s);
        PointerCalls(s);
        StackSlots(s);
        // Other uses of the stack pointer are the address of a slot.
        for (size_t at = s.find("rsp + 0x"); at != std::string::npos; at = s.find("rsp + 0x", at + 1))
        {
            if (at > 0 && IsIdent(s[at - 1])) continue;
            size_t j = at + 8;
            while (j < s.size() && isxdigit((unsigned char)s[j])) j++;
            if (j < s.size() && IsIdent(s[j])) continue;
            s.replace(at, j - at, "&local_" + s.substr(at + 8, j - at - 8));
        }
        Addresses(s, where);
        // An argument keeps its name until its register is given something else.
        size_t assignAt = std::string::npos;
        int assigned = -1;
        for (int r = 0; r < 4; r++)
        {
            const std::string w = std::string(kArgRegs[r]) + " = ";
            size_t at = s.find(w, ind);
            if (at != std::string::npos && (at == ind || (at >= 2 && s.compare(at - 2, 2, ") ") == 0)) &&
                (at == 0 || !IsIdent(s[at - 1])))
            {
                assignAt = at;
                assigned = r;
                break;
            }
        }
        for (int r = 0; r < 4; r++)
        {
            if (!isArg[r] || written[r]) continue;
            if (r == assigned)
            {
                // Only the right-hand side still reads the argument.
                std::string lhs = s.substr(0, assignAt + std::string(kArgRegs[r]).size()), rhs = s.substr(lhs.size());
                ReplaceWord(rhs, kArgRegs[r], "a" + std::to_string(r));
                std::string head = lhs.substr(0, assignAt);
                ReplaceWord(head, kArgRegs[r], "a" + std::to_string(r)); // e.g. a cmov's "if (rcx ...) "
                s = head + kArgRegs[r] + rhs;
            }
            else ReplaceWord(s, kArgRegs[r], "a" + std::to_string(r));
        }
        if (assigned >= 0) written[assigned] = true;
    }
    // Blocks left empty by the above: "if (x) {" + "}" goes; "} else {" + "}" becomes "}".
    // (The lifter puts "{" on its own line under if / while / do / else.)
    for (bool again = true; again;)
    {
        again = false;
        for (size_t i = 0; i + 2 < out.size() && !again; i++)
        {
            const size_t ia = out[i].find_first_not_of(' ');
            const std::string head = out[i].substr(ia);
            if (out[i + 1] != std::string(ia, ' ') + "{" || out[i + 2] != std::string(ia, ' ') + "}") continue;
            if (head == "else")
            {
                out.erase(out.begin() + (long long)i, out.begin() + (long long)i + 3);
                again = true;
            }
            else if (head.rfind("if (", 0) == 0 && head.back() == ')' &&
                     !(i + 3 < out.size() && out[i + 3].compare(ia, std::string::npos, "else") == 0))
            {
                out.erase(out.begin() + (long long)i, out.begin() + (long long)i + 3);
                again = true;
            }
        }
    }
    if (maxLines > 0 && (int)out.size() > maxLines)
    {
        const size_t more = out.size() - (size_t)maxLines;
        out.resize((size_t)maxLines);
        out.push_back("... " + std::to_string(more) + " more lines: Decompile function shows all of it");
    }
    return out;
}

// --- disassembly & patching -------------------------------------------------

namespace
{
// Operand that a patch may change: an immediate that is not a relative branch target.
int PatchableOperand(const ZydisDecodedInstruction& ins, const ZydisDecodedOperand* ops)
{
    for (int i = 0; i < ins.operand_count_visible; i++)
        if (ops[i].type == ZYDIS_OPERAND_TYPE_IMMEDIATE && !ops[i].imm.is_relative) return i;
    return -1;
}
} // namespace

bool DisassembleFunction(const Process& proc, uint64_t address, std::vector<InstructionRow>& out, std::string& error)
{
    if (!proc.IsOpen())
    {
        error = "No process attached";
        return false;
    }
    constexpr size_t kMaxRows = 4000;
    uint64_t begin = 0, end = 0;
    bool bounded = FindFunctionBounds(proc, address, begin, end);
    uint64_t a = bounded ? begin : address;

    ZydisDecoder dec = MakeDecoder(proc.Is64());
    ZydisFormatter fmt{};
    fmt = MakeFormatter();

    out.clear();
    while (out.size() < kMaxRows && (!bounded || a < end))
    {
        uint8_t buf[ZYDIS_MAX_INSTRUCTION_LENGTH];
        size_t got = proc.Read(a, buf, sizeof(buf));
        ZydisDecodedInstruction ins{};
        ZydisDecodedOperand ops[ZYDIS_MAX_OPERAND_COUNT]{};
        if (got == 0 || !ZYAN_SUCCESS(ZydisDecoderDecodeFull(&dec, buf, got, &ins, ops))) break;

        InstructionRow row;
        row.address = a;
        row.bytes.assign(buf, buf + ins.length);
        row.text = FormatInsn(fmt, ins, ops, a);
        int imm = PatchableOperand(ins, ops);
        if (imm >= 0)
        {
            row.hasImmediate = true;
            row.immediate = ops[imm].imm.value.u;
            if (ops[imm].size > 0 && ops[imm].size < 64) row.immediate &= (1ull << ops[imm].size) - 1;
        }
        bool branch = ins.meta.category == ZYDIS_CATEGORY_COND_BR || ins.meta.category == ZYDIS_CATEGORY_UNCOND_BR ||
                      ins.meta.category == ZYDIS_CATEGORY_CALL;
        row.isBranch = branch;
        out.push_back(row);

        bool ret = ins.meta.category == ZYDIS_CATEGORY_RET;
        a += ins.length;
        if (!bounded && ret) break;
    }
    if (out.empty())
    {
        error = "Could not read code at " + Hex(address);
        return false;
    }
    return true;
}

void DisassembleBytes(const std::vector<uint8_t>& bytes, uint64_t base, bool x64, std::vector<InstructionRow>& out)
{
    out.clear();
    ZydisDecoder dec = MakeDecoder(x64);
    ZydisFormatter fmt{};
    fmt = MakeFormatter();

    size_t off = 0;
    while (off < bytes.size())
    {
        ZydisDecodedInstruction ins{};
        ZydisDecodedOperand ops[ZYDIS_MAX_OPERAND_COUNT]{};
        if (!ZYAN_SUCCESS(ZydisDecoderDecodeFull(&dec, bytes.data() + off, bytes.size() - off, &ins, ops))) break;

        InstructionRow row;
        row.address = base + off;
        row.bytes.assign(bytes.begin() + off, bytes.begin() + off + ins.length);
        row.text = FormatInsn(fmt, ins, ops, base + off);
        out.push_back(row);
        off += ins.length;
    }
}

bool EncodeImmediate(const std::vector<uint8_t>& insnBytes, bool x64, uint64_t value,
                     std::vector<uint8_t>& encoded, std::string& error)
{
    ZydisDecoder dec = MakeDecoder(x64);
    ZydisDecodedInstruction ins{};
    ZydisDecodedOperand ops[ZYDIS_MAX_OPERAND_COUNT]{};
    if (!ZYAN_SUCCESS(ZydisDecoderDecodeFull(&dec, insnBytes.data(), insnBytes.size(), &ins, ops)))
    {
        error = "Could not decode the instruction";
        return false;
    }
    int idx = PatchableOperand(ins, ops);
    if (idx < 0)
    {
        error = "This instruction has no immediate operand to change";
        return false;
    }

    ZydisEncoderRequest req{};
    if (!ZYAN_SUCCESS(ZydisEncoderDecodedInstructionToEncoderRequest(&ins, ops, ins.operand_count_visible, &req)))
    {
        error = "Could not turn the instruction back into an encoder request";
        return false;
    }
    req.operands[idx].imm.u = value;

    uint8_t enc[ZYDIS_MAX_INSTRUCTION_LENGTH]{};
    size_t len = sizeof(enc);
    if (!ZYAN_SUCCESS(ZydisEncoderEncodeInstruction(&req, enc, &len)))
    {
        error = "That value does not fit this instruction's immediate";
        return false;
    }
    if (len > insnBytes.size())
    {
        error = "The new encoding is " + std::to_string(len) + " bytes, the original is " +
                std::to_string(insnBytes.size()) + ". Pick a value that keeps the same size.";
        return false;
    }
    // A RIP-relative operand is relative to the end of the instruction: a shorter encoding (imm32 ->
    // imm8) ends earlier, so keep the same absolute address by growing the displacement to match.
    if (len != ins.length)
        for (int i = 0; i < ins.operand_count_visible; i++)
        {
            if (ops[i].type != ZYDIS_OPERAND_TYPE_MEMORY || ops[i].mem.base != ZYDIS_REGISTER_RIP) continue;
            req.operands[i].mem.displacement += (ZyanI64)ins.length - (ZyanI64)len;
            const size_t firstLen = len;
            len = sizeof(enc);
            if (!ZYAN_SUCCESS(ZydisEncoderEncodeInstruction(&req, enc, &len)) || len != firstLen)
            {
                error = "Could not re-encode the instruction's RIP-relative address for that value";
                return false;
            }
            break;
        }

    // Make sure the encoding carries the value we asked for before we hand it back.
    ZydisDecodedInstruction chk{};
    ZydisDecodedOperand chkOps[ZYDIS_MAX_OPERAND_COUNT]{};
    if (!ZYAN_SUCCESS(ZydisDecoderDecodeFull(&dec, enc, len, &chk, chkOps)))
    {
        error = "The new encoding does not decode";
        return false;
    }
    int ci = PatchableOperand(chk, chkOps);
    uint64_t mask = (ci < 0 || chkOps[ci].size >= 64) ? ~0ull : (1ull << chkOps[ci].size) - 1;
    if (ci < 0 || (chkOps[ci].imm.value.u & mask) != (value & mask))
    {
        error = "The assembler picked a different form; try another value";
        return false;
    }

    encoded.assign(enc, enc + len);
    encoded.resize(insnBytes.size(), 0x90); // pad a shorter encoding with NOPs
    return true;
}

namespace
{
const std::unordered_map<std::string, ZydisMnemonic>& MnemonicMap()
{
    static std::unordered_map<std::string, ZydisMnemonic> m = [] {
        std::unordered_map<std::string, ZydisMnemonic> r;
        for (int i = 1; i <= ZYDIS_MNEMONIC_MAX_VALUE; i++)
        {
            const char* s = ZydisMnemonicGetString((ZydisMnemonic)i);
            if (s) r[s] = (ZydisMnemonic)i;
        }
        return r;
    }();
    return m;
}

const std::unordered_map<std::string, ZydisRegister>& RegisterMap()
{
    static std::unordered_map<std::string, ZydisRegister> m = [] {
        std::unordered_map<std::string, ZydisRegister> r;
        for (int i = 1; i <= ZYDIS_REGISTER_MAX_VALUE; i++)
        {
            const char* s = ZydisRegisterGetString((ZydisRegister)i);
            if (s) r[s] = (ZydisRegister)i;
        }
        return r;
    }();
    return m;
}

// Parse a signed number: 0x.. hex, otherwise decimal. Leading '-' allowed.
bool ParseNum(const std::string& in, int64_t& out)
{
    std::string s = Trim(in);
    if (s.empty()) return false;
    bool neg = false;
    size_t i = 0;
    if (s[0] == '-') { neg = true; i = 1; }
    else if (s[0] == '+') i = 1;
    int base = 10;
    if (s.size() >= i + 2 && s[i] == '0' && (s[i + 1] == 'x' || s[i + 1] == 'X')) { base = 16; i += 2; }
    if (i >= s.size()) return false;
    char* end = nullptr;
    errno = 0;
    uint64_t v = strtoull(s.c_str() + i, &end, base);
    if (errno || end == s.c_str() + i || *end != '\0') return false;
    out = neg ? -(int64_t)v : (int64_t)v;
    return true;
}

// Split "a, b, c" at top-level commas (none are nested here, but keep it simple).
std::vector<std::string> SplitOps(const std::string& s)
{
    std::vector<std::string> out;
    std::string cur;
    for (char c : s)
    {
        if (c == ',') { out.push_back(Trim(cur)); cur.clear(); }
        else cur += c;
    }
    std::string last = Trim(cur);
    if (!last.empty()) out.push_back(last);
    return out;
}

struct ParsedMem
{
    bool absolute = false; // [0x...] with no register -> encode RIP-relative to reach it
    uint64_t absTarget = 0;
    ZydisRegister base = ZYDIS_REGISTER_NONE;
    ZydisRegister index = ZYDIS_REGISTER_NONE;
    uint8_t scale = 0;
    int64_t disp = 0;
    uint16_t size = 0; // bytes, from a size hint
};

bool ParseMem(const std::string& opIn, ParsedMem& m, std::string& error)
{
    std::string op = Lower(Trim(opIn));
    // size hint: "<sz> ptr [ ... ]"
    struct { const char* w; uint16_t n; } hints[] = { { "byte", 1 },  { "word", 2 },      { "dword", 4 },
                                                      { "qword", 8 }, { "xmmword", 16 },  { "tbyte", 10 } };
    for (auto& h : hints)
    {
        std::string pfx = std::string(h.w) + " ptr";
        if (op.rfind(pfx, 0) == 0) { m.size = h.n; op = Trim(op.substr(pfx.size())); break; }
        std::string pfx2 = std::string(h.w) + "ptr";
        if (op.rfind(pfx2, 0) == 0) { m.size = h.n; op = Trim(op.substr(pfx2.size())); break; }
    }
    if (op.size() < 2 || op.front() != '[' || op.back() != ']') { error = "bad memory operand: " + opIn; return false; }
    std::string inner = Trim(op.substr(1, op.size() - 2));

    // Split on '+' into terms; each term is reg, reg*scale, or a displacement number.
    std::vector<std::string> terms;
    std::string cur;
    for (char c : inner) { if (c == '+') { terms.push_back(Trim(cur)); cur.clear(); } else cur += c; }
    terms.push_back(Trim(cur));

    const auto& regs = RegisterMap();
    bool haveReg = false;
    int64_t dispSum = 0;
    bool haveDisp = false;
    for (auto& t : terms)
    {
        if (t.empty()) continue;
        size_t star = t.find('*');
        if (star != std::string::npos)
        {
            std::string rn = Trim(t.substr(0, star));
            int64_t sc = 0;
            auto it = regs.find(rn);
            if (it == regs.end() || !ParseNum(t.substr(star + 1), sc)) { error = "bad index term: " + t; return false; }
            m.index = it->second;
            m.scale = (uint8_t)sc;
            continue;
        }
        auto it = regs.find(t);
        if (it != regs.end())
        {
            if (!haveReg) { m.base = it->second; haveReg = true; }
            else { m.index = it->second; m.scale = 1; }
            continue;
        }
        int64_t d = 0;
        if (!ParseNum(t, d)) { error = "unknown term in [ ]: " + t; return false; }
        dispSum += d;
        haveDisp = true;
    }
    if (!haveReg && haveDisp)
    {
        m.absolute = true;
        m.absTarget = (uint64_t)dispSum;
    }
    else
    {
        m.disp = dispSum;
    }
    return true;
}
} // namespace

bool AssembleInstruction(const std::string& text, bool x64, uint64_t atAddr,
                         std::vector<uint8_t>& out, std::string& error)
{
    std::string line = Trim(text);
    if (line.empty()) { error = "Type an instruction"; return false; }

    // mnemonic is the first whitespace-delimited token.
    size_t sp = line.find_first_of(" \t");
    std::string mstr = Lower(sp == std::string::npos ? line : line.substr(0, sp));
    std::string rest = sp == std::string::npos ? "" : Trim(line.substr(sp));

    auto mit = MnemonicMap().find(mstr);
    if (mit == MnemonicMap().end()) { error = "Unknown mnemonic: " + mstr; return false; }

    std::vector<std::string> opers = SplitOps(rest);
    if (opers.size() > ZYDIS_ENCODER_MAX_OPERANDS) { error = "Too many operands"; return false; }

    ZydisEncoderRequest req{};
    req.mnemonic = mit->second;
    req.machine_mode = x64 ? ZYDIS_MACHINE_MODE_LONG_64 : ZYDIS_MACHINE_MODE_LEGACY_32;
    req.operand_count = (ZyanU8)opers.size();

    const auto& regs = RegisterMap();
    int absMemIdx = -1; // operand index of an absolute [addr] needing RIP fixup
    ParsedMem absMem;

    for (size_t i = 0; i < opers.size(); i++)
    {
        const std::string low = Lower(opers[i]);
        if (!low.empty() && (low.find('[') != std::string::npos))
        {
            ParsedMem m;
            if (!ParseMem(opers[i], m, error)) return false;
            req.operands[i].type = ZYDIS_OPERAND_TYPE_MEMORY;
            req.operands[i].mem.size = m.size;
            if (m.absolute)
            {
                req.operands[i].mem.base = x64 ? ZYDIS_REGISTER_RIP : ZYDIS_REGISTER_NONE;
                req.operands[i].mem.displacement = x64 ? 0 : (int64_t)m.absTarget;
                if (x64) { absMemIdx = (int)i; absMem = m; }
            }
            else
            {
                req.operands[i].mem.base = m.base;
                req.operands[i].mem.index = m.index;
                req.operands[i].mem.scale = m.scale;
                req.operands[i].mem.displacement = m.disp;
            }
            continue;
        }
        auto rit = regs.find(low);
        if (rit != regs.end())
        {
            req.operands[i].type = ZYDIS_OPERAND_TYPE_REGISTER;
            req.operands[i].reg.value = rit->second;
            continue;
        }
        int64_t imm = 0;
        if (!ParseNum(opers[i], imm)) { error = "Can't parse operand: " + opers[i]; return false; }
        req.operands[i].type = ZYDIS_OPERAND_TYPE_IMMEDIATE;
        req.operands[i].imm.s = imm;
    }

    // If a memory operand has no size hint, borrow the width of a register operand.
    for (size_t i = 0; i < opers.size(); i++)
    {
        if (req.operands[i].type != ZYDIS_OPERAND_TYPE_MEMORY || req.operands[i].mem.size != 0) continue;
        for (size_t j = 0; j < opers.size(); j++)
            if (req.operands[j].type == ZYDIS_OPERAND_TYPE_REGISTER)
            {
                uint16_t bits = ZydisRegisterGetWidth(req.machine_mode, req.operands[j].reg.value);
                if (bits) req.operands[i].mem.size = bits / 8;
            }
        if (req.operands[i].mem.size == 0)
        {
            error = "Add a size to the memory operand, e.g. dword ptr [ ... ]";
            return false;
        }
    }

    auto emit = [&](std::vector<uint8_t>& dst) -> bool {
        uint8_t enc[ZYDIS_MAX_INSTRUCTION_LENGTH]{};
        size_t len = sizeof(enc);
        if (!ZYAN_SUCCESS(ZydisEncoderEncodeInstruction(&req, enc, &len))) { error = "Could not assemble that"; return false; }
        dst.assign(enc, enc + len);
        return true;
    };

    std::vector<uint8_t> first;
    if (!emit(first)) return false;
    if (absMemIdx >= 0)
    {
        // RIP-relative disp so the absolute [addr] is reached from atAddr.
        int64_t disp = (int64_t)absMem.absTarget - (int64_t)(atAddr + first.size());
        if (disp < INT32_MIN || disp > INT32_MAX) { error = "Address too far to reach RIP-relative"; return false; }
        req.operands[absMemIdx].mem.displacement = disp;
        return emit(out);
    }
    out = first;
    return true;
}

bool EncodeImmediateReloc(const std::vector<uint8_t>& insnBytes, bool x64, uint64_t value,
                          uint64_t origAddr, uint64_t newAddr, std::vector<uint8_t>& encoded,
                          std::string& error)
{
    ZydisDecoder dec = MakeDecoder(x64);
    ZydisDecodedInstruction ins{};
    ZydisDecodedOperand ops[ZYDIS_MAX_OPERAND_COUNT]{};
    if (!ZYAN_SUCCESS(ZydisDecoderDecodeFull(&dec, insnBytes.data(), insnBytes.size(), &ins, ops)))
    {
        error = "Could not decode the instruction";
        return false;
    }
    int idx = PatchableOperand(ins, ops);
    if (idx < 0)
    {
        error = "This instruction has no immediate operand to change";
        return false;
    }

    ZydisEncoderRequest req{};
    if (!ZYAN_SUCCESS(ZydisEncoderDecodedInstructionToEncoderRequest(&ins, ops, ins.operand_count_visible, &req)))
    {
        error = "Could not turn the instruction back into an encoder request";
        return false;
    }
    req.operands[idx].imm.u = value;

    // Is one operand a RIP-relative memory reference we must keep pointed at the same address?
    int memIdx = -1;
    for (int i = 0; i < ins.operand_count_visible; i++)
        if (ops[i].type == ZYDIS_OPERAND_TYPE_MEMORY && ops[i].mem.base == ZYDIS_REGISTER_RIP) memIdx = i;
    const uint64_t ripTarget = origAddr + ins.length + (uint64_t)ins.raw.disp.value;

    auto emit = [&](std::vector<uint8_t>& out) -> bool {
        uint8_t enc[ZYDIS_MAX_INSTRUCTION_LENGTH]{};
        size_t len = sizeof(enc);
        if (!ZYAN_SUCCESS(ZydisEncoderEncodeInstruction(&req, enc, &len)))
        {
            error = "That value cannot be encoded for this instruction";
            return false;
        }
        out.assign(enc, enc + len);
        return true;
    };

    std::vector<uint8_t> first;
    if (!emit(first)) return false;

    // A RIP-relative displacement is always 32-bit, so the length is stable: fix the displacement
    // for the cave position now that we know how long the instruction is, then encode for real.
    if (memIdx >= 0)
    {
        int64_t newDisp = (int64_t)ripTarget - (int64_t)(newAddr + first.size());
        if (newDisp < INT32_MIN || newDisp > INT32_MAX)
        {
            error = "The target is too far from the cave for this instruction.";
            return false;
        }
        req.operands[memIdx].mem.displacement = newDisp;
        if (!emit(encoded)) return false;
    }
    else
    {
        encoded = first;
    }

    // Confirm the encoding really carries the value we asked for.
    ZydisDecodedInstruction chk{};
    ZydisDecodedOperand chkOps[ZYDIS_MAX_OPERAND_COUNT]{};
    if (!ZYAN_SUCCESS(ZydisDecoderDecodeFull(&dec, encoded.data(), encoded.size(), &chk, chkOps)))
    {
        error = "The new encoding does not decode";
        return false;
    }
    int ci = PatchableOperand(chk, chkOps);
    uint64_t mask = (ci < 0 || chkOps[ci].size >= 64) ? ~0ull : (1ull << chkOps[ci].size) - 1;
    if (ci < 0 || (chkOps[ci].imm.value.u & mask) != (value & mask))
    {
        error = "That value does not fit this instruction";
        return false;
    }
    return true;
}

bool PatchImmediate(const Process& proc, const InstructionRow& row, uint64_t value,
                    std::vector<uint8_t>& original, std::string& error)
{
    std::vector<uint8_t> encoded;
    if (!EncodeImmediate(row.bytes, proc.Is64(), value, encoded, error)) return false;
    original = row.bytes;
    if (!proc.Write(row.address, encoded.data(), encoded.size()))
    {
        error = "Write failed at " + Hex(row.address);
        return false;
    }
    return true;
}

namespace
{
// Argument number (0-3) of a Windows x64 integer argument register, or -1.
int GprArg(ZydisRegister r)
{
    switch (ZydisRegisterGetLargestEnclosing(ZYDIS_MACHINE_MODE_LONG_64, r))
    {
    case ZYDIS_REGISTER_RCX: return 0;
    case ZYDIS_REGISTER_RDX: return 1;
    case ZYDIS_REGISTER_R8: return 2;
    case ZYDIS_REGISTER_R9: return 3;
    default: return -1;
    }
}
// Argument number (0-3) of a float argument register (xmm0-3), or -1.
int XmmArg(ZydisRegister r)
{
    const ZydisRegisterClass c = ZydisRegisterGetClass(r);
    if (c != ZYDIS_REGCLASS_XMM && c != ZYDIS_REGCLASS_YMM && c != ZYDIS_REGCLASS_ZMM) return -1;
    const int id = ZydisRegisterGetId(r);
    return id < 4 ? id : -1;
}
bool IsVolatileGpr(ZydisRegister big)
{
    return big == ZYDIS_REGISTER_RAX || big == ZYDIS_REGISTER_RCX || big == ZYDIS_REGISTER_RDX ||
           (big >= ZYDIS_REGISTER_R8 && big <= ZYDIS_REGISTER_R11);
}
std::string IntType(int bits)
{
    return bits == 8 ? "uint8_t" : bits == 16 ? "int16_t" : bits == 32 ? "int" : "uint64_t";
}
std::string MemType(const ZydisDecodedOperand& op)
{
    if (op.element_type == ZYDIS_ELEMENT_TYPE_FLOAT32 && op.size == 32) return "float";
    if (op.element_type == ZYDIS_ELEMENT_TYPE_FLOAT64 && op.size == 64) return "double";
    if (op.size == 8 || op.size == 16 || op.size == 32 || op.size == 64) return IntType(op.size);
    return "";
}

struct Decoded
{
    uint64_t address;
    ZydisDecodedInstruction ins;
    ZydisDecodedOperand ops[ZYDIS_MAX_OPERAND_COUNT];
};

// xor eax, eax and friends: a write, not a read of the old value.
bool IsZeroIdiom(const Decoded& d)
{
    switch (d.ins.mnemonic)
    {
    case ZYDIS_MNEMONIC_XOR: case ZYDIS_MNEMONIC_SUB: case ZYDIS_MNEMONIC_PXOR: case ZYDIS_MNEMONIC_XORPS:
    case ZYDIS_MNEMONIC_XORPD: case ZYDIS_MNEMONIC_VXORPS: case ZYDIS_MNEMONIC_VXORPD: case ZYDIS_MNEMONIC_VPXOR:
        break;
    default: return false;
    }
    const int n = d.ins.operand_count_visible;
    return n >= 2 && d.ops[n - 2].type == ZYDIS_OPERAND_TYPE_REGISTER && d.ops[n - 1].type == ZYDIS_OPERAND_TYPE_REGISTER &&
           d.ops[n - 2].reg.value == d.ops[n - 1].reg.value;
}

// The type a path leaves in rax / xmm0, scanning back from instruction `i`: "?" after a call (the
// callee's result), "" when the block starts without a write.
std::string ReturnSource(const std::vector<Decoded>& code, int i)
{
    for (int k = i, steps = 0; k >= 0 && steps < 24; k--, steps++)
    {
        const Decoded& d = code[k];
        const ZydisInstructionCategory cat = d.ins.meta.category;
        if (cat == ZYDIS_CATEGORY_CALL) return "?";
        if (cat == ZYDIS_CATEGORY_RET || cat == ZYDIS_CATEGORY_UNCOND_BR) return "";
        for (int o = 0; o < d.ins.operand_count_visible; o++)
        {
            const ZydisDecodedOperand& op = d.ops[o];
            if (op.type != ZYDIS_OPERAND_TYPE_REGISTER || !(op.actions & ZYDIS_OPERAND_ACTION_MASK_WRITE)) continue;
            if (ZydisRegisterGetLargestEnclosing(ZYDIS_MACHINE_MODE_LONG_64, op.reg.value) == ZYDIS_REGISTER_RAX)
                return op.size == 8 ? "bool" : IntType(op.size);
            if (XmmArg(op.reg.value) == 0)
            {
                for (int s = 0; s < d.ins.operand_count_visible; s++)
                {
                    if (d.ops[s].element_type == ZYDIS_ELEMENT_TYPE_FLOAT64) return "double";
                    if (d.ops[s].element_type == ZYDIS_ELEMENT_TYPE_FLOAT32) return "float";
                }
                return "double";
            }
        }
    }
    return "";
}
} // namespace

bool AnalyzeFunction(const Process& proc, uint64_t address, FunctionShape& out,
                     const std::vector<std::pair<uint64_t, std::vector<uint8_t>>>* originals)
{
    out = {};
    uint64_t begin = 0, end = 0;
    bool chained = false;
    if (!proc.Is64() || !FindFunctionBounds(proc, address, begin, end, &chained) || chained) return false;
    out.begin = begin;
    out.isEntry = address == begin;
    end = std::min(end, begin + 0x4000);

    std::vector<uint8_t> bytes(end - begin);
    proc.Read(begin, bytes.data(), bytes.size());
    if (originals) // see past our own patches
        for (const auto& [at, orig] : *originals)
            for (size_t k = 0; k < orig.size(); k++)
                if (at + k >= begin && at + k < end) bytes[at + k - begin] = orig[k];

    std::vector<Decoded> code;
    ZydisDecoder dec = MakeDecoder(true);
    for (size_t off = 0; off < bytes.size();)
    {
        Decoded d;
        d.address = begin + off;
        if (!ZYAN_SUCCESS(ZydisDecoderDecodeFull(&dec, bytes.data() + off, bytes.size() - off, &d.ins, d.ops))) break;
        code.push_back(d);
        off += d.ins.length;
    }
    if (code.empty()) return false;

    // Arguments: a register read before anything overwrote it. Copies of an integer argument into
    // another register (mov rbx, rcx) are followed too, so [rbx+8] still counts as a field of it.
    struct ArgUse
    {
        bool intDead = false, vecDead = false;
        bool seenInt = false, pointer = false;
        int intBits = 0;      // size of the first read that says something about the type
        std::string vecType;  // "float" / "double" once read as one
        std::map<int64_t, std::string> fields;
    } use[4];
    std::map<ZydisRegister, int> alias; // 64-bit register -> the argument it holds a copy of

    auto argOf = [&](ZydisRegister r) {
        const int a = GprArg(r);
        if (a >= 0 && !use[a].intDead) return a;
        auto it = alias.find(ZydisRegisterGetLargestEnclosing(ZYDIS_MACHINE_MODE_LONG_64, r));
        return it != alias.end() ? it->second : -1;
    };
    for (const Decoded& d : code)
    {
        const bool zero = IsZeroIdiom(d);
        const bool isLea = d.ins.mnemonic == ZYDIS_MNEMONIC_LEA;
        bool spill = false; // mov [rsp+x], rcx: homing an argument says nothing about its type
        for (int o = 0; o < d.ins.operand_count_visible; o++)
            if (d.ops[o].type == ZYDIS_OPERAND_TYPE_MEMORY && d.ops[o].mem.base == ZYDIS_REGISTER_RSP &&
                (d.ops[o].actions & ZYDIS_OPERAND_ACTION_MASK_WRITE))
                spill = true;

        for (int o = 0; o < d.ins.operand_count_visible; o++)
        {
            const ZydisDecodedOperand& op = d.ops[o];
            if (op.type == ZYDIS_OPERAND_TYPE_MEMORY)
            {
                int a = op.mem.base != ZYDIS_REGISTER_NONE ? argOf(op.mem.base) : -1;
                if (a >= 0)
                {
                    use[a].seenInt = use[a].pointer = true;
                    const std::string t = isLea ? "" : MemType(op);
                    if (op.mem.index == ZYDIS_REGISTER_NONE && !t.empty() && op.mem.disp.value >= 0 &&
                        !use[a].fields.count(op.mem.disp.value))
                        use[a].fields[op.mem.disp.value] = t;
                }
                if (op.mem.index != ZYDIS_REGISTER_NONE && (a = argOf(op.mem.index)) >= 0) use[a].seenInt = true;
                continue;
            }
            if (op.type != ZYDIS_OPERAND_TYPE_REGISTER || !(op.actions & ZYDIS_OPERAND_ACTION_MASK_READ) || zero) continue;
            const int g = GprArg(op.reg.value);
            if (g >= 0 && !use[g].intDead)
            {
                use[g].seenInt = true;
                if (!use[g].intBits && !spill) use[g].intBits = op.size;
            }
            const int x = XmmArg(op.reg.value);
            if (x >= 0 && !use[x].vecDead && use[x].vecType.empty() && !spill)
            {
                use[x].vecType = "float";
                for (int s = 0; s < d.ins.operand_count_visible; s++)
                    if (d.ops[s].element_type == ZYDIS_ELEMENT_TYPE_FLOAT64) use[x].vecType = "double";
            }
        }

        // A write ends an argument's life, and any copy held in the written register.
        for (int o = 0; o < d.ins.operand_count_visible; o++)
        {
            const ZydisDecodedOperand& op = d.ops[o];
            if (op.type != ZYDIS_OPERAND_TYPE_REGISTER || !(op.actions & ZYDIS_OPERAND_ACTION_MASK_WRITE)) continue;
            const ZydisRegister big = ZydisRegisterGetLargestEnclosing(ZYDIS_MACHINE_MODE_LONG_64, op.reg.value);
            if (big == ZYDIS_REGISTER_RSP) continue;
            if (const int g = GprArg(op.reg.value); g >= 0) use[g].intDead = true;
            if (const int x = XmmArg(op.reg.value); x >= 0) use[x].vecDead = true;
            alias.erase(big);
        }
        if (d.ins.mnemonic == ZYDIS_MNEMONIC_MOV && d.ops[0].type == ZYDIS_OPERAND_TYPE_REGISTER &&
            d.ops[1].type == ZYDIS_OPERAND_TYPE_REGISTER && d.ops[0].size == 64)
        {
            // argOf after the kill above: mov rbx, rcx leaves rcx alive, so this still finds it
            const int a = argOf(d.ops[1].reg.value);
            if (a >= 0) alias[ZydisRegisterGetLargestEnclosing(ZYDIS_MACHINE_MODE_LONG_64, d.ops[0].reg.value)] = a;
        }
        uint64_t target = 0;
        const bool tailJump = d.ins.meta.category == ZYDIS_CATEGORY_UNCOND_BR &&
                              (d.ops[0].type != ZYDIS_OPERAND_TYPE_IMMEDIATE ||
                               (ZYAN_SUCCESS(ZydisCalcAbsoluteAddress(&d.ins, &d.ops[0], d.address, &target)) &&
                                (target < begin || target >= end)));
        if (d.ins.meta.category == ZYDIS_CATEGORY_CALL || tailJump)
        {
            // rcx handed on untouched (SetEvent(h) -> NtSetEvent(h, 0)) is still the first argument.
            if (!use[0].intDead) use[0].seenInt = true;
        }
        if (d.ins.meta.category == ZYDIS_CATEGORY_CALL)
        {
            for (auto& u : use) u.intDead = u.vecDead = true;
            for (auto it = alias.begin(); it != alias.end();)
                it = IsVolatileGpr(it->first) ? alias.erase(it) : std::next(it);
        }
    }

    // Windows x64 passes argument i in slot i, so the last one used says how many there are.
    int last = -1;
    for (int i = 0; i < 4; i++)
        if (use[i].seenInt || !use[i].vecType.empty()) last = i;
    for (int i = 0; i <= last; i++)
    {
        const ArgUse& u = use[i];
        FunctionShape::Arg a;
        if (!u.vecType.empty() && !u.seenInt) a.type = u.vecType;
        else a.type = u.pointer ? "uint64_t" : IntType(u.intBits);
        a.pointer = u.pointer;
        for (const auto& [off, t] : u.fields) a.fields.push_back({ off, t });
        out.args.push_back(a);
    }

    // Return type: what each path leaves in rax / xmm0 before its ret. Paths often jump to a shared
    // epilogue (pop rbx / add rsp / ret), so look before every jump into one as well.
    std::vector<std::string> votes;
    std::set<uint64_t> epilogue;
    for (int i = 0; i < (int)code.size(); i++)
    {
        if (code[i].ins.meta.category != ZYDIS_CATEGORY_RET) continue;
        int j = i;
        while (j > 0)
        {
            const Decoded& p = code[j - 1];
            const ZydisMnemonic m = p.ins.mnemonic;
            const bool restores = m == ZYDIS_MNEMONIC_POP || m == ZYDIS_MNEMONIC_LEAVE ||
                                  ((m == ZYDIS_MNEMONIC_ADD || m == ZYDIS_MNEMONIC_LEA) &&
                                   p.ops[0].type == ZYDIS_OPERAND_TYPE_REGISTER && p.ops[0].reg.value == ZYDIS_REGISTER_RSP) ||
                                  (m == ZYDIS_MNEMONIC_MOV && p.ops[0].type == ZYDIS_OPERAND_TYPE_REGISTER &&
                                   p.ops[1].type == ZYDIS_OPERAND_TYPE_MEMORY && p.ops[1].mem.base == ZYDIS_REGISTER_RSP &&
                                   GprArg(p.ops[0].reg.value) < 0 &&
                                   ZydisRegisterGetLargestEnclosing(ZYDIS_MACHINE_MODE_LONG_64, p.ops[0].reg.value) != ZYDIS_REGISTER_RAX);
            if (!restores) break;
            j--;
        }
        for (int k = j; k <= i; k++) epilogue.insert(code[k].address);
        votes.push_back(ReturnSource(code, j - 1));
    }
    for (int i = 0; i < (int)code.size(); i++)
    {
        const Decoded& d = code[i];
        const ZydisInstructionCategory cat = d.ins.meta.category;
        if (cat != ZYDIS_CATEGORY_UNCOND_BR && cat != ZYDIS_CATEGORY_COND_BR) continue;
        uint64_t target = 0;
        if (d.ops[0].type == ZYDIS_OPERAND_TYPE_IMMEDIATE &&
            ZYAN_SUCCESS(ZydisCalcAbsoluteAddress(&d.ins, &d.ops[0], d.address, &target)) && epilogue.count(target))
            votes.push_back(ReturnSource(code, i - 1));
    }
    auto voted = [&](const char* t) { return std::find(votes.begin(), votes.end(), t) != votes.end(); };
    if (voted("double")) out.ret = "double";
    else if (voted("float")) out.ret = "float";
    else if (voted("uint64_t")) out.ret = "uint64_t";
    else if (voted("bool")) out.ret = "bool";
    else if (voted("int") || voted("int16_t")) out.ret = "int";
    else if (voted("?") || votes.empty()) out.ret = "uint64_t"; // a callee's result or a tail call: unknown
    else out.ret = "void";
    return true;
}
