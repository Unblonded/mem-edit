// gen_forms: the "Encoded forms" and flag tables of the opcode reference, produced by the Zydis encoder
// and decoder (the same library x90 assembles and disassembles with), so every byte in the docs is
// what a real assembler emits and every flag is what the instruction really reads and writes.
//
//   gen_forms <mnemonics.txt> <forms.json>
//
// mnemonics.txt: one entry per line, "<entry id>\t<mnemonic> <mnemonic> ..." (written by docs/build.py).
// For each mnemonic every operand template below is tried in 64-bit mode; the ones that encode are
// decoded back and kept (one per distinct encoding).
#include <Zydis/Zydis.h>

#include <cstdio>
#include <cstring>
#include <cctype>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

namespace
{
std::map<std::string, ZydisMnemonic> g_mnemonics;

std::string Lower(std::string s)
{
    for (char& c : s) c = (char)tolower((unsigned char)c);
    return s;
}

std::string JsonEscape(const std::string& s)
{
    std::string o;
    for (unsigned char c : s)
    {
        if (c == '"' || c == '\\') { o += '\\'; o += (char)c; }
        else if (c == '\n') o += "\\n";
        else if (c < 0x20) { char b[8]; snprintf(b, sizeof(b), "\\u%04x", c); o += b; }
        else o += (char)c;
    }
    return o;
}

// One operand of a template.
struct Op
{
    const char* token;   // as written in the template
    const char* label;   // as shown in the docs' "Operands" column
};

// Operand tokens -> encoder operands.
bool MakeOperand(const std::string& t, ZydisEncoderOperand& op, ZydisEncoderRequest& req, std::string& label)
{
    auto reg = [&](ZydisRegister r, const char* l) { op.type = ZYDIS_OPERAND_TYPE_REGISTER; op.reg.value = r; label = l; return true; };
    auto mem = [&](int size, ZydisRegister base, const char* l) {
        op.type = ZYDIS_OPERAND_TYPE_MEMORY;
        op.mem.base = base;
        op.mem.displacement = base == ZYDIS_REGISTER_RAX ? 0x10 : 0;
        op.mem.size = (ZyanU16)size;
        label = l;
        return true;
    };
    auto imm = [&](uint64_t v, const char* l) { op.type = ZYDIS_OPERAND_TYPE_IMMEDIATE; op.imm.u = v; label = l; return true; };

    if (t == "r8") return reg(ZYDIS_REGISTER_CL, "r8");
    if (t == "r8b") return reg(ZYDIS_REGISTER_DL, "r8");
    if (t == "r8a") return reg(ZYDIS_REGISTER_AL, "al");
    if (t == "r16") return reg(ZYDIS_REGISTER_CX, "r16");
    if (t == "r16b") return reg(ZYDIS_REGISTER_DX, "r16");
    if (t == "r16a") return reg(ZYDIS_REGISTER_AX, "ax");
    if (t == "r32") return reg(ZYDIS_REGISTER_ECX, "r32");
    if (t == "r32b") return reg(ZYDIS_REGISTER_EDX, "r32");
    if (t == "r32c") return reg(ZYDIS_REGISTER_R8D, "r32");
    if (t == "r32a") return reg(ZYDIS_REGISTER_EAX, "eax");
    if (t == "r64") return reg(ZYDIS_REGISTER_RCX, "r64");
    if (t == "r64b") return reg(ZYDIS_REGISTER_RDX, "r64");
    if (t == "r64c") return reg(ZYDIS_REGISTER_R8, "r64");
    if (t == "r64a") return reg(ZYDIS_REGISTER_RAX, "rax");
    if (t == "cl") return reg(ZYDIS_REGISTER_CL, "cl");
    if (t == "xmm") return reg(ZYDIS_REGISTER_XMM1, "xmm");
    if (t == "xmm2") return reg(ZYDIS_REGISTER_XMM2, "xmm");
    if (t == "xmm3") return reg(ZYDIS_REGISTER_XMM3, "xmm");
    if (t == "ymm") return reg(ZYDIS_REGISTER_YMM1, "ymm");
    if (t == "ymm2") return reg(ZYDIS_REGISTER_YMM2, "ymm");
    if (t == "ymm3") return reg(ZYDIS_REGISTER_YMM3, "ymm");
    if (t == "st0") return reg(ZYDIS_REGISTER_ST0, "st(0)");
    if (t == "st1") return reg(ZYDIS_REGISTER_ST1, "st(i)");
    if (t == "m8") return mem(1, ZYDIS_REGISTER_RAX, "m8");
    if (t == "m16") return mem(2, ZYDIS_REGISTER_RAX, "m16");
    if (t == "m32") return mem(4, ZYDIS_REGISTER_RAX, "m32");
    if (t == "m64") return mem(8, ZYDIS_REGISTER_RAX, "m64");
    if (t == "m80") return mem(10, ZYDIS_REGISTER_RAX, "m80");
    if (t == "m128") return mem(16, ZYDIS_REGISTER_RAX, "m128");
    if (t == "m256") return mem(32, ZYDIS_REGISTER_RAX, "m256");
    if (t == "mdi8") return mem(1, ZYDIS_REGISTER_RDI, "m8 [rdi]");
    if (t == "mdi16") return mem(2, ZYDIS_REGISTER_RDI, "m16 [rdi]");
    if (t == "mdi32") return mem(4, ZYDIS_REGISTER_RDI, "m32 [rdi]");
    if (t == "mdi64") return mem(8, ZYDIS_REGISTER_RDI, "m64 [rdi]");
    if (t == "msi8") return mem(1, ZYDIS_REGISTER_RSI, "m8 [rsi]");
    if (t == "msi16") return mem(2, ZYDIS_REGISTER_RSI, "m16 [rsi]");
    if (t == "msi32") return mem(4, ZYDIS_REGISTER_RSI, "m32 [rsi]");
    if (t == "msi64") return mem(8, ZYDIS_REGISTER_RSI, "m64 [rsi]");
    if (t == "one") return imm(1, "1");
    if (t == "imm8") return imm(0x10, "imm8");
    if (t == "imm16") return imm(0x1234, "imm16");
    if (t == "imm32") return imm(0x12345678, "imm32");
    if (t == "imm64") return imm(0x1122334455667788ull, "imm64");
    if (t == "rel8" || t == "rel32")
    {
        op.type = ZYDIS_OPERAND_TYPE_IMMEDIATE;
        op.imm.s = 0x10;
        req.branch_type = t == "rel8" ? ZYDIS_BRANCH_TYPE_SHORT : ZYDIS_BRANCH_TYPE_NEAR;
        req.branch_width = t == "rel8" ? ZYDIS_BRANCH_WIDTH_8 : ZYDIS_BRANCH_WIDTH_32;
        label = t;
        return true;
    }
    return false;
}

const char* kTemplates[] = {
    "",
    "r8", "r16", "r32", "r64", "m8", "m16", "m32", "m64", "m80", "m128", "imm8", "imm16", "imm32", "rel8", "rel32",
    "xmm", "st1",
    "r8,r8b", "r16,r16b", "r32,r32b", "r64,r64b",
    "r8,m8", "m8,r8", "r16,m16", "m16,r16", "r32,m32", "m32,r32", "r64,m64", "m64,r64",
    "r8a,imm8", "r16a,imm16", "r32a,imm32", "r64a,imm32",
    "r8,imm8", "r16,imm8", "r16,imm16", "r32,imm8", "r32,imm32", "r64,imm8", "r64,imm32", "r64,imm64",
    "m8,imm8", "m16,imm8", "m16,imm16", "m32,imm8", "m32,imm32", "m64,imm8", "m64,imm32",
    "r8,one", "r32,one", "r64,one", "m32,one", "r8,cl", "r32,cl", "r64,cl", "m32,cl",
    "r16,r8", "r32,r8", "r32,m8", "r32,r16", "r32,m16", "r64,r8", "r64,m8", "r64,r16", "r64,m16", "r64,r32", "r64,m32",
    "xmm,xmm2", "xmm,m32", "xmm,m64", "xmm,m128", "m32,xmm", "m64,xmm", "m128,xmm",
    "xmm,r32", "xmm,r64", "r32,xmm", "r64,xmm", "xmm,m32", "r32,m32", "r64,m64",
    "ymm,ymm2", "ymm,m256", "m256,ymm",
    "xmm,xmm2,imm8", "xmm,m128,imm8", "xmm,m32,imm8", "xmm,m64,imm8",
    "xmm,xmm2,xmm3", "xmm,xmm2,m128", "xmm,xmm2,m32", "xmm,xmm2,m64", "ymm,ymm2,ymm3", "ymm,ymm2,m256",
    "xmm,xmm2,xmm3,xmm", "r32,xmm,imm8",
    "r32,r32b,imm8", "r32,r32b,imm32", "r32,m32,imm8", "r32,m32,imm32",
    "r64,r64b,imm8", "r64,r64b,imm32", "r64,m64,imm8", "r64,m64,imm32",
    "r32,r32b,cl", "m32,r32,cl", "m32,r32,imm8", "r32,r32b,r32c", "r64,r64b,r64c",
    "st0,st1", "st1,st0",
    "mdi8,msi8", "mdi16,msi16", "mdi32,msi32", "mdi64,msi64",
    "msi8,mdi8", "msi16,mdi16", "msi32,mdi32", "msi64,mdi64",
    "mdi8,r8a", "mdi16,r16a", "mdi32,r32a", "mdi64,r64a",
    "r8a,msi8", "r16a,msi16", "r32a,msi32", "r64a,msi64",
    "r8a,mdi8", "r16a,mdi16", "r32a,mdi32", "r64a,mdi64",
};

std::vector<std::string> Split(const std::string& s, char sep)
{
    std::vector<std::string> out;
    std::string cur;
    for (char c : s)
    {
        if (c == sep) { out.push_back(cur); cur.clear(); }
        else cur += c;
    }
    if (!cur.empty() || !s.empty()) out.push_back(cur);
    return out;
}

std::string FlagNames(ZydisAccessedFlagsMask m)
{
    static const struct { ZydisAccessedFlagsMask bit; const char* name; } kFlags[] = {
        { ZYDIS_CPUFLAG_CF, "CF" }, { ZYDIS_CPUFLAG_PF, "PF" }, { ZYDIS_CPUFLAG_AF, "AF" }, { ZYDIS_CPUFLAG_ZF, "ZF" },
        { ZYDIS_CPUFLAG_SF, "SF" }, { ZYDIS_CPUFLAG_TF, "TF" }, { ZYDIS_CPUFLAG_IF, "IF" }, { ZYDIS_CPUFLAG_DF, "DF" },
        { ZYDIS_CPUFLAG_OF, "OF" }, { ZYDIS_CPUFLAG_AC, "AC" }, { ZYDIS_CPUFLAG_ID, "ID" },
    };
    std::string s;
    for (const auto& f : kFlags)
        if (m & f.bit) { if (!s.empty()) s += ' '; s += f.name; }
    return s;
}

// What each byte of a decoded instruction is, one letter per byte:
//   p legacy prefix   r REX   v VEX/EVEX/XOP   o opcode   m ModRM   s SIB   d displacement   i immediate
std::string Layout(const ZydisDecodedInstruction& ins)
{
    std::string l(ins.length, 'o');
    for (int i = 0; i < ins.raw.prefix_count && i < (int)ins.length; i++) l[i] = 'p';
    auto mark = [&](int at, int n, char c) { for (int k = 0; k < n && at + k < (int)ins.length; k++) l[at + k] = c; };
    if (ins.attributes & ZYDIS_ATTRIB_HAS_REX) mark(ins.raw.rex.offset, 1, 'r');
    if (ins.encoding == ZYDIS_INSTRUCTION_ENCODING_VEX) mark(ins.raw.vex.offset, ins.raw.vex.size, 'v');
    if (ins.encoding == ZYDIS_INSTRUCTION_ENCODING_EVEX) mark(ins.raw.evex.offset, 4, 'v');
    if (ins.encoding == ZYDIS_INSTRUCTION_ENCODING_XOP) mark(ins.raw.xop.offset, 3, 'v');
    if (ins.attributes & ZYDIS_ATTRIB_HAS_MODRM) mark(ins.raw.modrm.offset, 1, 'm');
    if (ins.attributes & ZYDIS_ATTRIB_HAS_SIB) mark(ins.raw.sib.offset, 1, 's');
    if (ins.raw.disp.size) mark(ins.raw.disp.offset, ins.raw.disp.size / 8, 'd');
    for (int i = 0; i < 2; i++)
        if (ins.raw.imm[i].size) mark(ins.raw.imm[i].offset, ins.raw.imm[i].size / 8, 'i');
    return l;
}

struct Form
{
    std::string operands, asmText, bytes, isa, ext, layout;
    int length = 0;
    ZydisAccessedFlags flags{};
};

std::vector<Form> FormsFor(const std::string& mnemonic, ZydisMnemonic mn, ZydisDecoder& dec, ZydisFormatter& fmt)
{
    std::vector<Form> out;
    std::set<std::string> seen;
    for (const char* tpl : kTemplates)
    {
        ZydisEncoderRequest req{};
        req.machine_mode = ZYDIS_MACHINE_MODE_LONG_64;
        req.mnemonic = mn;
        std::vector<std::string> toks = *tpl ? Split(tpl, ',') : std::vector<std::string>{};
        if (toks.size() > ZYDIS_ENCODER_MAX_OPERANDS) continue;
        req.operand_count = (ZyanU8)toks.size();
        std::string shape;
        bool ok = true;
        for (size_t i = 0; i < toks.size() && ok; i++)
        {
            std::string label;
            ok = MakeOperand(toks[i], req.operands[i], req, label);
            if (i) shape += ", ";
            shape += label;
        }
        if (!ok) continue;
        uint8_t buf[ZYDIS_MAX_INSTRUCTION_LENGTH];
        ZyanUSize len = sizeof(buf);
        if (!ZYAN_SUCCESS(ZydisEncoderEncodeInstruction(&req, buf, &len))) continue;

        ZydisDecodedInstruction ins;
        ZydisDecodedOperand ops[ZYDIS_MAX_OPERAND_COUNT];
        if (!ZYAN_SUCCESS(ZydisDecoderDecodeFull(&dec, buf, len, &ins, ops))) continue;
        if (ins.mnemonic != mn) continue; // the encoder picked an alias form; it belongs to that entry

        // One row per distinct encoding: the opcode (without a +r register), its map, the operand
        // width, REX.W / VEX.L, and whether ModRM addresses memory.
        const bool hasModrm = (ins.attributes & ZYDIS_ATTRIB_HAS_MODRM) != 0;
        uint8_t opc = ins.opcode;
        if (!hasModrm && ins.opcode_map == ZYDIS_OPCODE_MAP_DEFAULT &&
            ((opc >= 0x40 && opc <= 0x5F) || (opc >= 0x90 && opc <= 0x97) || (opc >= 0xB0 && opc <= 0xBF)))
            opc &= 0xF8;
        if (!hasModrm && ins.opcode_map == ZYDIS_OPCODE_MAP_0F && opc >= 0xC8 && opc <= 0xCF) opc &= 0xF8;
        char key[160];
        snprintf(key, sizeof(key), "%d:%02X:%d:%d:%d:%d:%d:%d", (int)ins.opcode_map, opc, ins.operand_width,
                 ins.avx.vector_length, hasModrm ? ins.raw.modrm.mod == 3 : -1, hasModrm ? ins.raw.modrm.reg : -1,
                 ins.raw.imm[0].size, (int)ins.encoding);
        std::string k = key + std::string("|") + shape;
        // Same opcode and widths but a different register-class label (eax vs r32): keep the first.
        std::string kk = key;
        if (seen.count(kk)) continue;
        seen.insert(kk);

        Form f;
        f.operands = shape;
        const bool relative = (ins.attributes & ZYDIS_ATTRIB_IS_RELATIVE) != 0;
        if (relative && ins.raw.imm[0].size && ins.raw.imm[0].is_relative)
        {
            // A branch's immediate is a displacement from the end of the instruction, whatever template built it.
            std::string rel = ins.raw.imm[0].size == 8 ? "rel8" : ins.raw.imm[0].size == 16 ? "rel16" : "rel32";
            size_t at = f.operands.rfind("imm");
            if (at != std::string::npos) f.operands = f.operands.substr(0, at) + rel;
        }
        char text[256];
        ZydisFormatterFormatInstruction(&fmt, &ins, ops, ins.operand_count_visible, text, sizeof(text),
                                        relative ? ZYDIS_RUNTIME_ADDRESS_NONE : 0x1000, nullptr);
        f.asmText = text;
        for (ZyanUSize i = 0; i < len; i++)
        {
            char b[4];
            snprintf(b, sizeof(b), i ? " %02X" : "%02X", buf[i]);
            f.bytes += b;
        }
        f.length = (int)len;
        f.isa = ZydisISASetGetString(ins.meta.isa_set) ? ZydisISASetGetString(ins.meta.isa_set) : "";
        f.ext = ZydisISAExtGetString(ins.meta.isa_ext) ? ZydisISAExtGetString(ins.meta.isa_ext) : "";
        if (ins.cpu_flags) f.flags = *ins.cpu_flags;
        f.layout = Layout(ins);
        out.push_back(f);
    }
    return out;
}
} // namespace

int main(int argc, char** argv)
{
    if (argc < 3) { fprintf(stderr, "usage: gen_forms <mnemonics.txt> <forms.json>\n"); return 2; }
    for (int m = 0; m <= ZYDIS_MNEMONIC_MAX_VALUE; m++)
        if (const char* s = ZydisMnemonicGetString((ZydisMnemonic)m)) g_mnemonics[Lower(s)] = (ZydisMnemonic)m;

    ZydisDecoder dec;
    ZydisDecoderInit(&dec, ZYDIS_MACHINE_MODE_LONG_64, ZYDIS_STACK_WIDTH_64);
    ZydisFormatter fmt;
    ZydisFormatterInit(&fmt, ZYDIS_FORMATTER_STYLE_INTEL);
    ZydisFormatterSetProperty(&fmt, ZYDIS_FORMATTER_PROP_FORCE_SIZE, ZYAN_TRUE);
    ZydisFormatterSetProperty(&fmt, ZYDIS_FORMATTER_PROP_HEX_UPPERCASE, ZYAN_FALSE);

    // gen_forms --decode <in> <out>: each "id<TAB>hex bytes" line becomes "id<TAB>asm; asm; ..."
    // (every instruction in the bytes, branch targets relative), so docs/build.py can check examples.
    if (!strcmp(argv[1], "--decode"))
    {
        if (argc < 4) return 2;
        std::ifstream din(argv[2]);
        std::ofstream dout(argv[3]);
        std::string ln;
        while (std::getline(din, ln))
        {
            size_t tab = ln.find('\t');
            if (tab == std::string::npos) continue;
            std::vector<uint8_t> code;
            for (const std::string& tok : Split(ln.substr(tab + 1), ' '))
                if (tok.size() == 2 && isxdigit((unsigned char)tok[0]) && isxdigit((unsigned char)tok[1]))
                    code.push_back((uint8_t)strtoul(tok.c_str(), nullptr, 16));
            std::string text, layout;
            size_t off = 0;
            while (off < code.size())
            {
                ZydisDecodedInstruction ins;
                ZydisDecodedOperand ops[ZYDIS_MAX_OPERAND_COUNT];
                if (!ZYAN_SUCCESS(ZydisDecoderDecodeFull(&dec, code.data() + off, code.size() - off, &ins, ops)))
                {
                    text += (text.empty() ? "" : "; ") + std::string("(bad)");
                    break;
                }
                char t[256];
                ZydisFormatterFormatInstruction(&fmt, &ins, ops, ins.operand_count_visible, t, sizeof(t),
                                                ZYDIS_RUNTIME_ADDRESS_NONE, nullptr);
                text += (text.empty() ? "" : "; ") + std::string(t);
                layout += Layout(ins);
                off += ins.length;
            }
            dout << ln.substr(0, tab) << '\t' << text << '\t' << layout << '\n';
        }
        return 0;
    }

    std::ifstream in(argv[1]);
    std::ostringstream js;
    js << "{\n";
    std::string line;
    bool firstEntry = true;
    int entries = 0, forms = 0;
    std::vector<std::string> unknown;
    while (std::getline(in, line))
    {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const size_t tab = line.find('\t');
        if (tab == std::string::npos) continue;
        const std::string id = line.substr(0, tab);
        std::vector<Form> all;
        std::vector<std::string> mns;
        for (const std::string& raw : Split(line.substr(tab + 1), ' '))
        {
            if (raw.empty()) continue;
            auto it = g_mnemonics.find(Lower(raw));
            if (it == g_mnemonics.end()) { unknown.push_back(id + ":" + raw); continue; }
            mns.push_back(Lower(raw));
            for (Form& f : FormsFor(raw, it->second, dec, fmt)) all.push_back(f);
        }
        if (!firstEntry) js << ",\n";
        firstEntry = false;
        entries++;
        forms += (int)all.size();
        ZydisAccessedFlags u{};
        for (const Form& f : all)
        {
            u.tested |= f.flags.tested; u.modified |= f.flags.modified; u.set_0 |= f.flags.set_0;
            u.set_1 |= f.flags.set_1; u.undefined |= f.flags.undefined;
        }
        js << "  \"" << JsonEscape(id) << "\": {\"mnemonics\": [";
        for (size_t i = 0; i < mns.size(); i++) js << (i ? ", " : "") << "\"" << mns[i] << "\"";
        js << "], \"flags\": {\"tested\": \"" << FlagNames(u.tested) << "\", \"modified\": \"" << FlagNames(u.modified)
           << "\", \"set0\": \"" << FlagNames(u.set_0) << "\", \"set1\": \"" << FlagNames(u.set_1)
           << "\", \"undefined\": \"" << FlagNames(u.undefined) << "\"}, \"forms\": [";
        for (size_t i = 0; i < all.size(); i++)
        {
            const Form& f = all[i];
            js << (i ? "," : "") << "\n    {\"operands\": \"" << JsonEscape(f.operands) << "\", \"asm\": \"" << JsonEscape(f.asmText)
               << "\", \"bytes\": \"" << f.bytes << "\", \"length\": " << f.length << ", \"isa\": \"" << JsonEscape(f.isa)
               << "\", \"ext\": \"" << JsonEscape(f.ext) << "\", \"tested\": \"" << FlagNames(f.flags.tested)
               << "\", \"modified\": \"" << FlagNames(f.flags.modified) << "\", \"set0\": \"" << FlagNames(f.flags.set_0)
               << "\", \"set1\": \"" << FlagNames(f.flags.set_1) << "\", \"undefined\": \"" << FlagNames(f.flags.undefined)
               << "\", \"layout\": \"" << f.layout << "\"}";
        }
        js << "]}";
    }
    js << "\n}\n";
    std::ofstream o(argv[2], std::ios::binary);
    o << js.str();
    printf("%d entries, %d forms\n", entries, forms);
    for (const std::string& u : unknown) printf("unknown mnemonic: %s\n", u.c_str());
    return 0;
}
