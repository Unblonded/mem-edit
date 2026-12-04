// The two reference books: Opcodes (x86 / x64 instructions, with a live encoder and a flags lab)
// and the C++ Hooks guide (everything memhook.h offers).
#include "app/app.h"
#include "app/app_ui.h"
#include "code/decompiler.h"
#include "code/disasm.h"
#include "code/hookdocs.h"
#include "code/onlinedocs.h"
#include "code/opcodes.h"
#include "core/strutil.h"
#include "ui/syntax.h"
#include "ui/ui.h"

#include <Zydis/Zydis.h>

#include <algorithm>
#include <cctype>
#include <sstream>
#include <unordered_map>

namespace
{
// ------------------------------------------------------------------------------------- shared

bool IsTopic(const OpcodeRef& e) { return e.category == "Encoding" || e.category == "Modding recipes"; }

// Hex bytes typed as text ("48 8B 05", "488B05") -> bytes. False when it isn't a run of whole bytes.
bool ParseHexBytes(const std::string& text, std::vector<uint8_t>& out)
{
    std::string digits;
    bool hasDigit = false;
    for (char c : text)
    {
        if (isspace((unsigned char)c)) continue;
        if (!isxdigit((unsigned char)c)) return false;
        hasDigit |= isdigit((unsigned char)c) != 0;
        digits += c;
    }
    if (!hasDigit || digits.size() < 2 || digits.size() % 2) return false;
    out.clear();
    for (size_t k = 0; k < digits.size(); k += 2) out.push_back((uint8_t)strtoul(digits.substr(k, 2).c_str(), nullptr, 16));
    return true;
}

// C++ in a framed, tinted box sized to fit, coloured like the editor.
void CodeBlock(const char* id, const std::string& code, ImFont* mono)
{
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0, 0, 0, 0.22f));
    ImGui::BeginChild(id, ImVec2(0, 0), ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY,
                      ImGuiWindowFlags_HorizontalScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    if (mono) ImGui::PushFont(mono);
    const ImVec2 size = Syntax::DrawCppCode(ImGui::GetWindowDrawList(), ImGui::GetCursorScreenPos(), code.c_str());
    ImGui::Dummy(size);
    if (mono) ImGui::PopFont();
    ImGui::EndChild();
    ImGui::PopStyleColor();
}

// A tinted callout box: the modding tip, a pitfall.
void Callout(const char* id, const ImVec4& col, const char* heading, const std::string& text)
{
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(col.x, col.y, col.z, 0.08f));
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(col.x, col.y, col.z, 0.35f));
    ImGui::BeginChild(id, ImVec2(0, 0), ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY);
    if (heading && *heading) ImGui::TextColored(col, "%s", heading);
    ImGui::PushTextWrapPos(0.f);
    ImGui::TextUnformatted(text.c_str());
    ImGui::PopTextWrapPos();
    ImGui::EndChild();
    ImGui::PopStyleColor(2);
}

// Prose with blank-line paragraphs; lines starting with two spaces are tables, kept in the mono font.
void Prose(const std::string& text, ImFont* mono)
{
    std::istringstream in(text);
    std::string line;
    bool gap = false;
    while (std::getline(in, line))
    {
        if (line.empty()) { gap = true; continue; }
        if (gap) ImGui::Spacing();
        gap = false;
        if (line.rfind("  ", 0) == 0)
        {
            if (mono) ImGui::PushFont(mono);
            ImGui::TextUnformatted(line.c_str());
            if (mono) ImGui::PopFont();
        }
        else ImGui::TextWrapped("%s", line.c_str());
    }
}

// Ranks `words` against a haystack: exact title / alias first, then prefix, then summary, then anywhere.
int Score(const std::string& q, const std::vector<std::string>& words, const std::string& title, const std::string& aliases,
          const std::string& summary, const std::string& hay)
{
    for (const auto& w : words)
        if (hay.find(w) == std::string::npos) return 0;
    auto wordIn = [](const std::string& list, const std::string& w) {
        std::istringstream ls(list);
        for (std::string x; ls >> x;)
            if (x == w) return true;
        return false;
    };
    if (title == q) return 1000;
    if (wordIn(aliases, q)) return 900;
    if (title.rfind(q, 0) == 0) return 500;
    if (summary.find(q) != std::string::npos) return 250;
    return 100;
}

// ------------------------------------------------------------------------------------- Markdown (downloaded docs)

// The site's ids: the same rule as docs/build.py slug().
std::string Slug(const std::string& s)
{
    std::string l = Lower(s), out;
    for (size_t p; (p = l.find("<t>")) != std::string::npos;) l.replace(p, 3, "-t");
    for (size_t p; (p = l.find("c++")) != std::string::npos;) l.replace(p, 3, "cpp");
    for (char c : l)
    {
        if (isalnum((unsigned char)c)) out += c;
        else if (!out.empty() && out.back() != '-') out += '-';
    }
    while (!out.empty() && out.back() == '-') out.pop_back();
    return out.empty() ? "x" : out;
}

// Inline Markdown to plain text: `code`, **bold**, [[Target|label]], [text](url) and <kbd> lose their markup.
std::string StripInline(const std::string& s)
{
    std::string o;
    bool code = false;
    for (size_t i = 0; i < s.size(); i++)
    {
        const char c = s[i];
        if (c == '`') { code = !code; continue; }
        if (!code)
        {
            if (c == '*' && i + 1 < s.size() && s[i + 1] == '*') { i++; continue; }
            if (c == '[' && i + 1 < s.size() && s[i + 1] == '[')
            {
                const size_t e = s.find("]]", i);
                if (e != std::string::npos)
                {
                    const std::string in = s.substr(i + 2, e - i - 2);
                    const size_t bar = in.find('|');
                    o += StripInline(bar == std::string::npos ? in : in.substr(bar + 1));
                    i = e + 1;
                    continue;
                }
            }
            if (c == '[')
            {
                const size_t m = s.find("](", i), nl = s.find('\n', i);
                const size_t e = m == std::string::npos ? m : s.find(')', m);
                if (e != std::string::npos && (nl == std::string::npos || nl > e))
                {
                    o += s.substr(i + 1, m - i - 1);
                    i = e;
                    continue;
                }
            }
            if (s.compare(i, 5, "<kbd>") == 0) { i += 4; continue; }
            if (s.compare(i, 6, "</kbd>") == 0) { i += 5; continue; }
        }
        o += c;
    }
    return o;
}

bool IsListLine(const std::string& l, int& indent, std::string& marker, std::string& rest)
{
    size_t i = 0;
    while (i < l.size() && l[i] == ' ') i++;
    size_t j = i;
    if (j < l.size() && (l[j] == '-' || l[j] == '*' || l[j] == '+')) j++;
    else
    {
        while (j < l.size() && isdigit((unsigned char)l[j])) j++;
        if (j == i || j >= l.size() || (l[j] != '.' && l[j] != ')')) return false;
        j++;
    }
    if (j >= l.size() || l[j] != ' ') return false;
    indent = (int)i;
    marker = l.substr(i, j - i);
    rest = Trim(l.substr(j + 1));
    return true;
}

bool IsTableSep(const std::string& l)
{
    if (l.find('-') == std::string::npos) return false;
    for (char c : l)
        if (c != '|' && c != '-' && c != ':' && c != ' ') return false;
    return true;
}

std::vector<std::string> TableCells(const std::string& line)
{
    std::string l = Trim(line);
    if (!l.empty() && l.front() == '|') l.erase(0, 1);
    if (!l.empty() && l.back() == '|') l.pop_back();
    std::vector<std::string> cells;
    std::string cur;
    bool code = false;
    for (size_t i = 0; i < l.size(); i++)
    {
        if (l[i] == '`') code = !code;
        if (l[i] == '\\' && i + 1 < l.size() && l[i + 1] == '|') { cur += '|'; i++; continue; }
        if (l[i] == '|' && !code) { cells.push_back(Trim(cur)); cur.clear(); continue; }
        cur += l[i];
    }
    cells.push_back(Trim(cur));
    return cells;
}

// Plain mono text in the same framed box as CodeBlock (asm listings, byte tables, messages).
void MonoBlock(const char* id, const std::string& text, ImFont* mono)
{
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0, 0, 0, 0.22f));
    ImGui::BeginChild(id, ImVec2(0, 0), ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY,
                      ImGuiWindowFlags_HorizontalScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    if (mono) ImGui::PushFont(mono);
    ImGui::TextUnformatted(text.c_str());
    if (mono) ImGui::PopFont();
    ImGui::EndChild();
    ImGui::PopStyleColor();
}

// Block Markdown as the docs use it: headings, ``` fences, tables, lists, > quotes and paragraphs.
// Fences without a language are C++ in the hooks guide and asm / text in the opcode reference.
void Markdown(const std::string& text, ImFont* mono, bool cppByDefault)
{
    std::vector<std::string> lines;
    {
        std::string cur;
        for (char c : text)
        {
            if (c == '\r') continue;
            if (c == '\n') { lines.push_back(cur); cur.clear(); }
            else cur += c;
        }
        lines.push_back(cur);
    }
    auto isFence = [](const std::string& l) { return Trim(l).rfind("```", 0) == 0; };
    auto startsBlock = [&](size_t k) {
        int ind;
        std::string mk, rest;
        const std::string t = Trim(lines[k]);
        return isFence(lines[k]) || t.rfind("#", 0) == 0 || t.rfind(">", 0) == 0 || IsListLine(lines[k], ind, mk, rest) ||
               (t.rfind("|", 0) == 0 && k + 1 < lines.size() && IsTableSep(lines[k + 1]));
    };
    int block = 0;
    bool gap = false;
    ImGui::PushTextWrapPos(0.f);
    for (size_t i = 0; i < lines.size();)
    {
        const std::string& l = lines[i];
        const std::string t = Trim(l);
        if (t.empty()) { gap = true; i++; continue; }
        if (gap) ImGui::Spacing();
        gap = false;
        ImGui::PushID(block++);
        int ind;
        std::string mk, rest;
        if (isFence(l))
        {
            const std::string lang = Lower(Trim(t.substr(3)));
            std::string code;
            for (i++; i < lines.size() && !isFence(lines[i]); i++) code += (code.empty() ? "" : "\n") + lines[i];
            i++;
            const bool cpp = lang == "cpp" || lang == "c++" || lang == "c" || (lang.empty() && cppByDefault);
            if (cpp) CodeBlock("##code", code, mono);
            else MonoBlock("##text", code, mono);
        }
        else if (t[0] == '#')
        {
            size_t n = 0;
            while (n < t.size() && t[n] == '#') n++;
            const std::string h = StripInline(Trim(t.substr(n)));
            if (n <= 2) ImGui::SeparatorText(h.c_str());
            else
            {
                if (Glass::GetFonts().bold) ImGui::PushFont(Glass::GetFonts().bold);
                ImGui::TextUnformatted(h.c_str());
                if (Glass::GetFonts().bold) ImGui::PopFont();
            }
            i++;
        }
        else if (t[0] == '|' && i + 1 < lines.size() && IsTableSep(lines[i + 1]))
        {
            const std::vector<std::string> head = TableCells(l);
            std::vector<std::vector<std::string>> rows;
            for (i += 2; i < lines.size() && Trim(lines[i]).rfind("|", 0) == 0; i++) rows.push_back(TableCells(lines[i]));
            const int cols = (int)std::min<size_t>(head.size(), 16);
            if (cols > 0 && ImGui::BeginTable("##table", cols, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV |
                                                                   ImGuiTableFlags_BordersOuterH | ImGuiTableFlags_SizingStretchProp))
            {
                for (int c = 0; c < cols; c++) ImGui::TableSetupColumn(StripInline(head[c]).c_str());
                ImGui::TableHeadersRow();
                for (const auto& r : rows)
                {
                    ImGui::TableNextRow();
                    for (int c = 0; c < cols; c++)
                    {
                        ImGui::TableNextColumn();
                        if (c < (int)r.size()) ImGui::TextWrapped("%s", StripInline(r[c]).c_str());
                    }
                }
                ImGui::EndTable();
            }
        }
        else if (t[0] == '>')
        {
            std::string q;
            for (; i < lines.size() && Trim(lines[i]).rfind(">", 0) == 0; i++)
            {
                std::string s = Trim(lines[i]).substr(1);
                q += (q.empty() ? "" : " ") + Trim(s);
            }
            Callout("##quote", Glass::kAccentHi, "", StripInline(q));
        }
        else if (IsListLine(l, ind, mk, rest))
        {
            // One item, with its wrapped continuation lines.
            for (i++; i < lines.size(); i++)
            {
                int i2;
                std::string m2, r2;
                const std::string t2 = Trim(lines[i]);
                if (t2.empty() || IsListLine(lines[i], i2, m2, r2) || isFence(lines[i])) break;
                rest += " " + t2;
            }
            const float step = Px(14) * (float)(ind / 2);
            if (step > 0) ImGui::Indent(step);
            if (isdigit((unsigned char)mk[0])) { ImGui::TextDisabled("%s", mk.c_str()); ImGui::SameLine(); }
            else ImGui::Bullet();
            ImGui::TextWrapped("%s", StripInline(rest).c_str());
            if (step > 0) ImGui::Unindent(step);
        }
        else
        {
            std::string para = t;
            for (i++; i < lines.size() && !Trim(lines[i]).empty() && !startsBlock(i); i++) para += " " + Trim(lines[i]);
            ImGui::TextWrapped("%s", StripInline(para).c_str());
        }
        ImGui::PopID();
    }
    ImGui::PopTextWrapPos();
}

// Byte tiles coloured by role, from a layout string ("romd": REX, opcode, ModRM, disp).
ImVec4 ByteRoleColor(char role)
{
    switch (role)
    {
    case 'p': return Syntax::kDim;
    case 'r': case 'v': return Syntax::kJump;
    case 'm': return Syntax::kCompare;
    case 's': return Syntax::kSimd;
    case 'd': return Syntax::kNumber;
    case 'i': return Syntax::kCall;
    default: return Syntax::kMove;
    }
}

void LayoutBytes(const std::string& bytes, const std::string& layout)
{
    std::istringstream bs(bytes);
    std::vector<std::string> b;
    for (std::string x; bs >> x;) b.push_back(x);
    const bool ok = layout.size() == b.size();
    for (size_t k = 0; k < b.size(); k++)
    {
        if (k) ImGui::SameLine(0, ImGui::CalcTextSize(" ").x);
        ImGui::TextColored(ok ? ByteRoleColor(layout[k]) : Syntax::kNumber, "%s", b[k].c_str());
    }
}

// ------------------------------------------------------------------------------------- encoding breakdown

struct ByteField
{
    int from = 0, to = 0; // [from, to)
    std::string name, meaning;
    ImVec4 color;
};

const char* PrefixMeaning(uint8_t b)
{
    switch (b)
    {
    case 0xF0: return "lock: the memory update is atomic";
    case 0xF2: return "repne, or selects the scalar-double (sd) form of an SSE opcode";
    case 0xF3: return "rep, or selects the scalar-single (ss) form of an SSE opcode";
    case 0x66: return "operand size: 16-bit instead of 32, or the packed-double / integer form of an SSE opcode";
    case 0x67: return "address size: 32-bit addressing";
    case 0x64: return "fs segment (thread data on Linux / Windows x86)";
    case 0x65: return "gs segment (the TEB / thread data on Windows x64)";
    case 0x2E: case 0x3E: return "segment override, or a branch hint (ignored)";
    default: return "segment override";
    }
}

std::string Bits(unsigned v, int n)
{
    std::string s;
    for (int i = n - 1; i >= 0; i--) s += (v >> i) & 1 ? '1' : '0';
    return s;
}

// Splits a decoded instruction into its parts with what each byte means.
std::vector<ByteField> SplitInstruction(const ZydisDecodedInstruction& ins, const uint8_t* bytes)
{
    const auto& raw = ins.raw;
    std::vector<int> owner(ins.length, -1);
    std::vector<ByteField> f;
    auto add = [&](int from, int len, const std::string& name, const std::string& meaning, const ImVec4& col) {
        if (len <= 0 || from < 0 || from + len > ins.length) return;
        for (int i = from; i < from + len; i++) owner[i] = (int)f.size();
        f.push_back({ from, from + len, name, meaning, col });
    };
    const bool rex = ins.attributes & ZYDIS_ATTRIB_HAS_REX;
    const int rexAt = rex ? raw.rex.offset : -1;
    for (int i = 0; i < raw.prefix_count && i < ins.length; i++)
        if (i != rexAt) add(i, 1, "prefix", PrefixMeaning(bytes[i]), Syntax::kDim);
    if (rex)
    {
        char m[200];
        snprintf(m, sizeof(m), "REX  W=%d %s   R=%d (ModRM.reg +8)   X=%d (SIB.index +8)   B=%d (ModRM.rm / base +8)",
                 raw.rex.W, raw.rex.W ? "64-bit operand" : "default size", raw.rex.R, raw.rex.X, raw.rex.B);
        add(raw.rex.offset, 1, "REX", m, Syntax::kJump);
    }
    if (ins.attributes & ZYDIS_ATTRIB_HAS_VEX)
    {
        char m[160];
        snprintf(m, sizeof(m), "VEX (AVX): %d-byte form, L=%d (%s), vvvv = extra source register %d", raw.vex.size,
                 raw.vex.L, raw.vex.L ? "256-bit ymm" : "128-bit xmm", (~raw.vex.vvvv) & 15);
        add(raw.vex.offset, raw.vex.size, "VEX", m, Syntax::kJump);
    }
    if (ins.attributes & ZYDIS_ATTRIB_HAS_EVEX) add(raw.evex.offset, 4, "EVEX", "EVEX (AVX-512) prefix", Syntax::kJump);
    if (ins.attributes & ZYDIS_ATTRIB_HAS_MODRM)
    {
        static const char* kMod[] = { "[reg], no displacement", "[reg + disp8]", "[reg + disp32]", "register, not memory" };
        std::string m = "mod=" + Bits(raw.modrm.mod, 2) + " " + kMod[raw.modrm.mod & 3] + "   reg=" + Bits(raw.modrm.reg, 3) +
                        " (register " + std::to_string(raw.modrm.reg + (rex && raw.rex.R ? 8 : 0)) +
                        ", or /" + std::to_string(raw.modrm.reg) + " opcode extension)   rm=" + Bits(raw.modrm.rm, 3);
        if (raw.modrm.mod != 3 && raw.modrm.rm == 4) m += " (SIB byte follows)";
        else if (raw.modrm.mod == 0 && raw.modrm.rm == 5) m += " (RIP-relative: [rip + disp32])";
        else m += " (register " + std::to_string(raw.modrm.rm + (rex && raw.rex.B ? 8 : 0)) + ")";
        add(raw.modrm.offset, 1, "ModRM", m, Syntax::kCompare);
    }
    if (ins.attributes & ZYDIS_ATTRIB_HAS_SIB)
    {
        const int index = raw.sib.index + (rex && raw.rex.X ? 8 : 0);
        std::string m = "scale=" + Bits(raw.sib.scale, 2) + " (x" + std::to_string(1 << raw.sib.scale) + ")   index=" +
                        Bits(raw.sib.index, 3) + (index == 4 ? " (none)" : " (register " + std::to_string(index) + ")") +
                        "   base=" + Bits(raw.sib.base, 3) + " (register " + std::to_string(raw.sib.base + (rex && raw.rex.B ? 8 : 0)) + ")";
        add(raw.sib.offset, 1, "SIB", m, Syntax::kSimd);
    }
    if (raw.disp.size)
    {
        const int64_t d = raw.disp.value;
        const std::string v = d < 0 ? "-" + Hex((uint64_t)-d) : "+" + Hex((uint64_t)d);
        add(raw.disp.offset, raw.disp.size / 8, "disp" + std::to_string(raw.disp.size),
            "displacement " + v + " (signed, little-endian: lowest byte first)", Syntax::kNumber);
    }
    for (int k = 0; k < 2; k++)
    {
        const auto& im = raw.imm[k];
        if (!im.size) continue;
        std::string m;
        if (im.is_relative)
            m = "relative target: next instruction " + std::string(im.value.s < 0 ? "- " : "+ ") +
                Hex((uint64_t)(im.value.s < 0 ? -im.value.s : im.value.s));
        else
            m = "immediate " + Hex(im.value.u & (im.size >= 64 ? ~0ull : (1ull << im.size) - 1)) + " = " +
                std::to_string(im.is_signed ? im.value.s : (int64_t)im.value.u) + " (little-endian)";
        add(im.offset, im.size / 8, "imm" + std::to_string(im.size), m, Syntax::kCall);
    }
    // Whatever is left is the opcode itself.
    for (int i = 0; i < ins.length;)
    {
        if (owner[i] >= 0) { i++; continue; }
        int j = i;
        while (j < ins.length && owner[j] < 0) j++;
        std::string m = std::string("opcode: ") + ZydisMnemonicGetString(ins.mnemonic);
        if (j - i >= 2 && bytes[i] == 0x0F)
            m += j - i >= 3 && (bytes[i + 1] == 0x38 || bytes[i + 1] == 0x3A) ? " (0F 38 / 0F 3A: three-byte map)" : " (0F: two-byte map)";
        add(i, j - i, "opcode", m, Syntax::kMove);
        for (int k = i; k < j; k++) owner[k] = (int)f.size() - 1;
        i = j;
    }
    std::sort(f.begin(), f.end(), [](const ByteField& a, const ByteField& b) { return a.from < b.from; });
    return f;
}

// ------------------------------------------------------------------------------------- flags lab

enum FlagOp { kAdd, kSub, kCmp, kAdc, kSbb, kAnd, kOr, kXor, kTest, kInc, kDec, kNeg, kShl, kShr, kSar, kOpCount };
const char* kFlagOpNames[kOpCount] = { "add", "sub", "cmp", "adc", "sbb", "and", "or", "xor", "test", "inc", "dec", "neg", "shl", "shr", "sar" };

struct FlagResult
{
    uint64_t result = 0, flags = 0;
    bool flagsChanged = true; // a shift by 0 changes nothing
};

FlagResult RunFlagOp(int op, uint64_t a, uint64_t b, int bits, bool carryIn)
{
    const uint64_t mask = bits == 64 ? ~0ull : (1ull << bits) - 1, sign = 1ull << (bits - 1);
    a &= mask;
    b &= mask;
    const uint64_t c = carryIn ? 1 : 0;
    FlagResult r;
    bool CF = carryIn, OF = false, AF = false;
    uint64_t v = 0;
    switch (op)
    {
    case kAdd: case kAdc: case kInc:
    {
        const uint64_t add = op == kInc ? 1 : b, cin = op == kAdc ? c : 0;
        v = (a + add + cin) & mask;
        if (op != kInc) CF = bits == 64 ? (v < a || (cin && v == a)) : (a + add + cin) > mask;
        OF = ((a ^ v) & (add ^ v) & sign) != 0;
        AF = ((a ^ add ^ v) & 0x10) != 0;
        break;
    }
    case kSub: case kCmp: case kSbb: case kDec:
    {
        const uint64_t sub = op == kDec ? 1 : b, bin = op == kSbb ? c : 0;
        v = (a - sub - bin) & mask;
        if (op != kDec) CF = a < sub || (a - sub) < bin;
        OF = ((a ^ sub) & (a ^ v) & sign) != 0;
        AF = ((a ^ sub ^ v) & 0x10) != 0;
        break;
    }
    case kNeg:
        v = (0 - a) & mask;
        CF = a != 0;
        OF = a == sign;
        AF = ((a ^ v) & 0x10) != 0;
        break;
    case kAnd: case kTest: v = a & b; CF = false; break;
    case kOr: v = a | b; CF = false; break;
    case kXor: v = a ^ b; CF = false; break;
    case kShl: case kShr: case kSar:
    {
        const unsigned n = (unsigned)(b & (bits == 64 ? 63 : 31));
        if (!n) { r.result = a; r.flagsChanged = false; return r; }
        if (op == kShl)
        {
            v = n >= 64 ? 0 : (a << n) & mask;
            CF = n <= (unsigned)bits && ((a >> (bits - n)) & 1);
            OF = (((v & sign) != 0) != CF);
        }
        else if (op == kShr)
        {
            v = n >= 64 ? 0 : a >> n;
            CF = (a >> (n - 1)) & 1;
            OF = (a & sign) != 0;
        }
        else
        {
            const int64_t sa = (int64_t)(a << (64 - bits)) >> (64 - bits);
            v = (uint64_t)(sa >> std::min(n, 63u)) & mask;
            CF = (sa >> std::min(n - 1, 63u)) & 1;
            OF = false;
        }
        break;
    }
    }
    int ones = 0;
    for (int i = 0; i < 8; i++) ones += (v >> i) & 1;
    r.result = v;
    r.flags = (CF ? 0x1 : 0) | (ones % 2 == 0 ? 0x4 : 0) | (AF ? 0x10 : 0) | (v == 0 ? 0x40 : 0) | (v & sign ? 0x80 : 0) |
              (OF ? 0x800 : 0);
    return r;
}

// Which lab operation an entry is about (-1: the lab doesn't apply).
int FlagOpFor(const OpcodeRef& e)
{
    for (int i = 0; i < kOpCount; i++)
        if (e.mnemonic == kFlagOpNames[i]) return i;
    if (e.mnemonic == "shl / sal") return kShl;
    if (e.category == "Conditional jumps" || e.mnemonic == "setcc" || e.mnemonic == "cmovcc") return kCmp;
    return -1;
}

int64_t Signed(uint64_t v, int bits) { return bits == 64 ? (int64_t)v : (int64_t)(v << (64 - bits)) >> (64 - bits); }

// Words in an entry's text that name another entry: "jumps like jne" -> jne. Built again when the
// downloaded docs replace the built-in ones (the indices change).
const std::unordered_map<std::string, int>& OpcodeWordIndex()
{
    static int builtFor = -1;
    static std::unordered_map<std::string, int> index;
    if (builtFor == OnlineDocs::Version()) return index;
    builtFor = OnlineDocs::Version();
    index = [] {
        std::unordered_map<std::string, int> m;
        const auto& ref = OpcodeReference();
        for (int i = 0; i < (int)ref.size(); i++)
        {
            if (IsTopic(ref[i])) continue;
            std::istringstream ws(Lower(ref[i].mnemonic) + " " + Lower(ref[i].aliases));
            for (std::string w; ws >> w;)
                if (w != "/" && !m.count(w)) m[w] = i;
        }
        // English words that are also mnemonics would link everywhere.
        for (const char* w : { "and", "or", "not", "int", "std", "test", "rep", "lock", "ret", "call", "push", "pop", "loop" })
            m.erase(w);
        return m;
    }();
    return index;
}
} // namespace

// ------------------------------------------------------------------------------------- Opcodes

// ------------------------------------------------------------------------------------- downloaded docs

void App::PollDocs()
{
    // The full docs are fetched the first time either reference window is open.
    if (m_showOpcodes || m_showHookGuide) OnlineDocs::Start();
    if (!OnlineDocs::Poll()) return;
    // A new list: every index into the old one is meaningless now.
    m_opcSelected = 0;
    m_opcBack.clear();
    m_opcForward.clear();
    m_opcPickBest = true;
    m_opcScrollList = true;
    m_opcTryFor = -1;
    m_opcLabFor = -1;
    m_opcCategory = 0;
    m_hgSelected = 0;
    m_hgCategory = 0;
    m_hgPickBest = true;
}

// One line at the bottom of a docs window: which docs are in use, and the buttons for the site.
void App::DocsBar(const std::string& route)
{
    const OnlineDocs::State st = OnlineDocs::GetState();
    const std::string status = OnlineDocs::Status();
    ImGui::AlignTextToFramePadding();
    if (st == OnlineDocs::State::Working) ImGui::TextColored(Glass::kAccentHi, ICON_REFRESH "  %s", status.c_str());
    else if (st == OnlineDocs::State::Offline) ImGui::TextColored(kColChanged, ICON_INFO "  %s", status.c_str());
    else ImGui::TextDisabled(ICON_INFO "  %s", status.c_str());
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("The full docs (every hook topic, every opcode with all its encoded forms) come from\n%s\n"
                          "and are kept in %%APPDATA%%\\x90\\docs for offline use.",
                          OnlineDocs::kSite);
    const float bw = ImGui::CalcTextSize(ICON_REFRESH " Check for updates").x + ImGui::CalcTextSize(ICON_OPEN " Open in browser").x +
                     ImGui::GetStyle().FramePadding.x * 4 + ImGui::GetStyle().ItemSpacing.x;
    ImGui::SameLine(std::max(ImGui::GetCursorPosX(), ImGui::GetWindowContentRegionMax().x - bw));
    ImGui::BeginDisabled(st == OnlineDocs::State::Working);
    if (ImGui::SmallButton(ICON_REFRESH " Check for updates")) OnlineDocs::Start(true);
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::SmallButton(ICON_OPEN " Open in browser")) OnlineDocs::OpenInBrowser(route);
    ImGui::SetItemTooltip("Open this page on the docs site");
}

// "See also" buttons from the downloaded docs: opcodes and hook topics open here, guides in the browser.
void App::DocLinks(const std::vector<DocLink>& see)
{
    if (see.empty()) return;
    ImGui::SeparatorText("See also");
    int shown = 0;
    for (size_t k = 0; k < see.size(); k++)
    {
        const DocLink& l = see[k];
        if (shown++ && ImGui::GetContentRegionAvail().x > ImGui::CalcTextSize(l.title.c_str()).x + Px(40)) ImGui::SameLine();
        ImGui::PushID((int)k);
        const bool op = l.kind == "opcodes";
        if (op && m_mono) ImGui::PushFont(m_mono);
        const bool clicked = ImGui::SmallButton((l.kind == "pages" ? std::string(ICON_OPEN " ") + l.title : l.title).c_str());
        if (op && m_mono) ImGui::PopFont();
        ImGui::PopID();
        if (!clicked) continue;
        if (l.kind == "opcodes")
        {
            const auto& ref = OpcodeReference();
            for (int i = 0; i < (int)ref.size(); i++)
                if (ref[i].id == l.id)
                {
                    m_opcSearch[0] = 0;
                    m_opcCategory = 0;
                    OpcodeGo(i);
                    m_opcScrollList = true;
                    OpenWindow(m_showOpcodes, kWinOpcodes);
                }
        }
        else if (l.kind == "hooks")
        {
            const auto& docs = HookDocs();
            for (int i = 0; i < (int)docs.size(); i++)
                if (docs[i].id == l.id)
                {
                    m_hgSearch[0] = 0;
                    m_hgCategory = 0;
                    m_hgSelected = i;
                    OpenWindow(m_showHookGuide, kWinHookGuide);
                }
        }
        else OnlineDocs::OpenInBrowser("page/" + l.id);
    }
}

void App::OpenOpcodes(const std::string& query)
{
    // Given a whole instruction ("lock cmpxchg [rcx], edx"), search for its mnemonic.
    std::istringstream in(query);
    std::string word, pick;
    static const char* kPrefixes[] = { "lock", "rep", "repe", "repz", "repne", "repnz", "bnd", "notrack" };
    while (in >> word)
    {
        bool prefix = false;
        for (const char* p : kPrefixes)
            if (word == p) prefix = true;
        pick = word;
        if (!prefix) break;
    }
    snprintf(m_opcSearch, sizeof(m_opcSearch), "%s", pick.empty() ? query.c_str() : pick.c_str());
    // The whole instruction goes into the Try it box, so its encoding is shown straight away.
    snprintf(m_opcTry, sizeof(m_opcTry), "%s", query.c_str());
    m_opcTryFor = -2;
    m_opcCategory = 0;
    m_opcPickBest = true;
    OpenWindow(m_showOpcodes, kWinOpcodes);
}

void App::OpcodeGo(int index)
{
    if (index == m_opcSelected) return;
    m_opcBack.push_back(m_opcSelected);
    m_opcForward.clear();
    m_opcSelected = index;
}

void App::DrawOpcodes()
{
    ImGui::SetNextWindowSize(ImVec2(Px(1040), Px(700)), ImGuiCond_FirstUseEver);
    if (!Glass::BeginPanel(kWinOpcodes, &m_showOpcodes)) return;
    const auto& ref = OpcodeReference();
    const auto& cats = OpcodeCategories();

    // Search row: text or raw bytes, plus a category filter.
    const float catW = Px(210);
    if (ImGui::IsWindowAppearing() || m_opcFocusSearch)
    {
        ImGui::SetKeyboardFocusHere();
        m_opcFocusSearch = false;
    }
    ImGui::SetNextItemWidth(-catW - ImGui::GetStyle().ItemSpacing.x);
    if (ImGui::InputTextWithHint("##opcsearch", "Search: jne, flags, float, return, 0F 84, 48 8B 05 10 00 00 00 ...",
                                 m_opcSearch, sizeof(m_opcSearch)))
        m_opcPickBest = true;
    ImGui::SameLine();
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (ImGui::BeginCombo("##opccat", m_opcCategory == 0 ? "All categories" : cats[m_opcCategory - 1].c_str()))
    {
        if (ImGui::Selectable("All categories", m_opcCategory == 0)) m_opcCategory = 0, m_opcPickBest = true;
        for (size_t c = 0; c < cats.size(); c++)
            if (ImGui::Selectable(cats[c].c_str(), m_opcCategory == (int)c + 1)) m_opcCategory = (int)c + 1, m_opcPickBest = true;
        ImGui::EndCombo();
    }

    // Understand the query: words to match, and whether it is a run of hex bytes to decode.
    std::string q = Lower(Trim(m_opcSearch));
    std::vector<std::string> words;
    {
        std::istringstream ws(q);
        for (std::string w; ws >> w;) words.push_back(w);
    }
    std::vector<uint8_t> qbytes;
    const bool bytesQuery = ParseHexBytes(q, qbytes);
    std::vector<InstructionRow> decoded;
    std::vector<std::string> decodedMnemonics;
    if (bytesQuery)
    {
        DisassembleBytes(qbytes, 0, m_proc.IsOpen() ? m_proc.Is64() : true, decoded);
        for (const auto& r : decoded)
        {
            std::istringstream ts(r.text);
            std::string m;
            while (ts >> m && (m == "lock" || m == "rep" || m == "repe" || m == "repne" || m == "repz" || m == "repnz")) {}
            decodedMnemonics.push_back(m);
        }
    }

    // Score every entry. Exact mnemonic / alias matches first, then prefixes, then text matches.
    struct Hit { int idx; int score; };
    std::vector<Hit> hits;
    for (int i = 0; i < (int)ref.size(); i++)
    {
        const OpcodeRef& e = ref[i];
        if (m_opcCategory > 0 && e.category != cats[m_opcCategory - 1]) continue;
        if (q.empty())
        {
            hits.push_back({ i, 0 });
            continue;
        }
        const std::string mn = Lower(e.mnemonic), al = Lower(e.aliases);
        int score = 0;
        if (bytesQuery)
        {
            for (const auto& m : decodedMnemonics)
            {
                std::istringstream as(mn + " " + al);
                for (std::string x; as >> x;)
                    if (x == m) score = std::max(score, 1000);
            }
            std::string compact;
            for (char c : e.encodings + " " + e.exampleBytes)
                if (!isspace((unsigned char)c)) compact += (char)toupper((unsigned char)c);
            std::string qhex;
            for (uint8_t b : qbytes) qhex += ToHex(b, 2);
            if (compact.find(qhex) != std::string::npos) score = std::max(score, 300);
        }
        else
        {
            const std::string hay = mn + " " + al + " " + Lower(e.category) + " " + Lower(e.summary) + " " +
                                    Lower(e.details) + " " + Lower(e.encodings) + " " + Lower(e.example) + " " +
                                    Lower(e.exampleBytes) + " " + Lower(e.tip) + " " + Lower(e.flags) + " " + Lower(e.pseudo);
            score = Score(q, words, mn, al, Lower(e.summary), hay);
            // cmovge / setnz / jnae -> the family entry
            if (!score && ((q.rfind("cmov", 0) == 0 && mn == "cmovcc") || (q.rfind("set", 0) == 0 && mn == "setcc")))
                score = 800;
        }
        if (score) hits.push_back({ i, score });
    }
    if (!q.empty())
        std::stable_sort(hits.begin(), hits.end(), [](const Hit& a, const Hit& b) { return a.score > b.score; });

    // Keep a valid selection: the best hit after the search changes.
    bool selVisible = false;
    for (const Hit& h : hits) selVisible |= h.idx == m_opcSelected;
    if (!hits.empty() && (m_opcPickBest || !selVisible)) m_opcSelected = hits.front().idx;
    m_opcPickBest = false;

    // Bytes typed in: show what they decode to.
    if (bytesQuery)
    {
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(Glass::kAccent.x, Glass::kAccent.y, Glass::kAccent.z, 0.08f));
        ImGui::BeginChild("##opcdecode", ImVec2(0, 0), ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY);
        ImGui::TextDisabled("These bytes decode as (placed at address 0, so relative targets are offsets):");
        if (m_mono) ImGui::PushFont(m_mono);
        if (decoded.empty()) ImGui::TextColored(kColErr, "(not a valid instruction)");
        for (const auto& r : decoded)
        {
            ImGui::TextDisabled("%-24s", BytesToHex(r.bytes.data(), r.bytes.size()).c_str());
            ImGui::SameLine(0, 0);
            Syntax::Instruction(r.text.c_str());
        }
        if (m_mono) ImGui::PopFont();
        ImGui::EndChild();
        ImGui::PopStyleColor();
    }

    // Up / Down walk the list even while typing in the search box; Alt+Left / Right and the mouse's
    // back / forward buttons walk the history of entries opened.
    if (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows))
    {
        if (!hits.empty())
        {
            int pos = 0;
            for (int k = 0; k < (int)hits.size(); k++)
                if (hits[k].idx == m_opcSelected) pos = k;
            if (ImGui::IsKeyPressed(ImGuiKey_DownArrow)) pos = std::min(pos + 1, (int)hits.size() - 1);
            if (ImGui::IsKeyPressed(ImGuiKey_UpArrow)) pos = std::max(pos - 1, 0);
            m_opcSelected = hits[pos].idx;
        }
        if ((ImGui::IsKeyChordPressed(ImGuiMod_Alt | ImGuiKey_LeftArrow) || ImGui::IsMouseClicked(ImGuiMouseButton_Middle + 1)) &&
            !m_opcBack.empty())
        {
            m_opcForward.push_back(m_opcSelected);
            m_opcSelected = m_opcBack.back();
            m_opcBack.pop_back();
        }
        if ((ImGui::IsKeyChordPressed(ImGuiMod_Alt | ImGuiKey_RightArrow) || ImGui::IsMouseClicked(ImGuiMouseButton_Middle + 2)) &&
            !m_opcForward.empty())
        {
            m_opcBack.push_back(m_opcSelected);
            m_opcSelected = m_opcForward.back();
            m_opcForward.pop_back();
        }
    }

    // Left: the list. Right: the selected entry.
    const float listW = std::max(Px(300), ImGui::GetContentRegionAvail().x * 0.33f);
    const float barH = ImGui::GetFrameHeightWithSpacing();
    ImGui::BeginChild("##opclist", ImVec2(listW, -barH), ImGuiChildFlags_Borders);
    if (hits.empty())
        ImGui::TextDisabled(bytesQuery ? "No entry for these bytes." : "Nothing matches. Try fewer words.");
    std::string lastCat;
    const float mnW = Px(118);
    for (const Hit& h : hits)
    {
        const OpcodeRef& e = ref[h.idx];
        if (q.empty() && e.category != lastCat)
        {
            ImGui::SeparatorText(e.category.c_str());
            lastCat = e.category;
        }
        ImGui::PushID(h.idx);
        const bool sel = h.idx == m_opcSelected;
        ImVec2 rowPos = ImGui::GetCursorScreenPos();
        if (ImGui::Selectable("##row", sel, 0, ImVec2(0, ImGui::GetTextLineHeight()))) OpcodeGo(h.idx);
        if (sel && (ImGui::IsWindowAppearing() || m_opcScrollList)) ImGui::SetScrollHereY(0.3f);
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const bool topic = IsTopic(e);
        ImVec4 mc = topic ? Glass::kAccentHi : Syntax::MnemonicColor(e.mnemonic);
        if (m_mono && !topic) ImGui::PushFont(m_mono);
        dl->AddText(rowPos, ImGui::ColorConvertFloat4ToU32(mc), e.mnemonic.c_str());
        const float nameW = ImGui::CalcTextSize(e.mnemonic.c_str()).x;
        if (m_mono && !topic) ImGui::PopFont();
        if (!topic)
        {
            // Summaries line up in a column, pushed right only past an unusually long name.
            ImVec2 sp(rowPos.x + std::max(mnW, nameW + Px(12)), rowPos.y);
            ImVec4 clip(sp.x, sp.y, ImGui::GetWindowPos().x + ImGui::GetWindowWidth() - Px(8), sp.y + ImGui::GetTextLineHeight());
            dl->AddText(nullptr, 0.f, sp, ImGui::GetColorU32(ImGuiCol_TextDisabled), e.summary.c_str(), nullptr, 0.f, &clip);
        }
        ImGui::PopID();
    }
    m_opcScrollList = false;
    ImGui::EndChild();

    ImGui::SameLine();
    ImGui::BeginChild("##opcdetail", ImVec2(0, -barH), ImGuiChildFlags_Borders);
    const bool valid = m_opcSelected >= 0 && m_opcSelected < (int)ref.size();
    if (valid) DrawOpcodeEntry(ref[m_opcSelected]);
    ImGui::EndChild();
    DocsBar(valid ? "opcodes/" + (ref[m_opcSelected].id.empty() ? Slug(ref[m_opcSelected].mnemonic) : ref[m_opcSelected].id) : "opcodes");
    ImGui::End();
}

void App::DrawOpcodeEntry(const OpcodeRef& e)
{
    const auto& ref = OpcodeReference();
    const bool topic = IsTopic(e);
    const float wrap = ImGui::GetContentRegionAvail().x;
    auto go = [&](int i) {
        OpcodeGo(i);
        m_opcScrollList = true;
    };

    // Heading, with back / forward through the entries opened.
    ImGui::BeginDisabled(m_opcBack.empty());
    if (ImGui::SmallButton(ICON_BACK))
    {
        m_opcForward.push_back(m_opcSelected);
        m_opcSelected = m_opcBack.back();
        m_opcBack.pop_back();
        m_opcScrollList = true;
    }
    ImGui::EndDisabled();
    ImGui::SetItemTooltip("Back (Alt+Left)");
    ImGui::SameLine(0, Px(2));
    ImGui::BeginDisabled(m_opcForward.empty());
    if (ImGui::SmallButton(ICON_FORWARD))
    {
        m_opcBack.push_back(m_opcSelected);
        m_opcSelected = m_opcForward.back();
        m_opcForward.pop_back();
        m_opcScrollList = true;
    }
    ImGui::EndDisabled();
    ImGui::SetItemTooltip("Forward (Alt+Right)");
    ImGui::SameLine();
    if (Glass::GetFonts().title) ImGui::PushFont(Glass::GetFonts().title);
    ImGui::TextColored(topic ? Glass::kAccentHi : Syntax::MnemonicColor(e.mnemonic), "%s", e.mnemonic.c_str());
    if (Glass::GetFonts().title) ImGui::PopFont();
    ImGui::SameLine();
    ImGui::AlignTextToFramePadding();
    ImGui::TextDisabled("%s", e.category.c_str());
    if (!e.aliases.empty() && !topic) // topics use aliases only as search keywords
    {
        ImGui::SameLine();
        ImGui::TextDisabled("- also: %s", e.aliases.c_str());
    }
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + wrap);
    if (Glass::GetFonts().bold) ImGui::PushFont(Glass::GetFonts().bold);
    ImGui::TextUnformatted(e.summary.c_str());
    if (Glass::GetFonts().bold) ImGui::PopFont();

    if (!e.pseudo.empty())
    {
        ImGui::SeparatorText("Operation");
        CodeBlock("##pseudo", e.pseudo, m_mono);
    }
    if (!e.encodings.empty())
    {
        ImGui::SeparatorText(topic ? "Form" : "Encoding");
        if (m_mono) ImGui::PushFont(m_mono);
        ImGui::TextColored(Syntax::kNumber, "%s", e.encodings.c_str());
        if (m_mono) ImGui::PopFont();
        if (!topic) ImGui::TextDisabled("/r ModRM names a register   /0-/7 ModRM.reg picks the operation   +r register in the opcode   "
                                        "ib iw id io immediate   cb cd relative offset");
    }
    if (!e.details.empty())
    {
        ImGui::SeparatorText(topic ? "How it works" : "What it does");
        if (e.markdown) Markdown(e.details, m_mono, false);
        else
        {
            // Multi-line details (tables, step lists) keep their layout in the mono font.
            const size_t split = e.details.find('\n');
            ImGui::TextUnformatted(e.details.substr(0, split).c_str());
            if (split != std::string::npos)
            {
                if (m_mono) ImGui::PushFont(m_mono);
                ImGui::TextUnformatted(e.details.substr(split + 1).c_str());
                if (m_mono) ImGui::PopFont();
            }
        }
    }
    if (!topic)
    {
        ImGui::SeparatorText("Flags");
        const bool detailed = !(e.flagsRead + e.flagsWritten + e.flagsCleared + e.flagsSet + e.flagsUndefined).empty();
        if (detailed)
        {
            // Each flag as a tile: read, written, cleared, set or undefined.
            auto has = [](const std::string& list, const char* f) { return (" " + list + " ").find(std::string(" ") + f + " ") != std::string::npos; };
            std::vector<std::string> all = { "CF", "PF", "AF", "ZF", "SF", "OF" };
            std::istringstream extra(e.flagsRead + " " + e.flagsWritten + " " + e.flagsCleared + " " + e.flagsSet + " " + e.flagsUndefined);
            for (std::string f; extra >> f;)
                if (std::find(all.begin(), all.end(), f) == all.end()) all.push_back(f);
            if (m_mono) ImGui::PushFont(m_mono);
            for (size_t k = 0; k < all.size(); k++)
            {
                const char* f = all[k].c_str();
                const char* what = "-";
                ImVec4 col = ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled);
                if (has(e.flagsCleared, f)) what = "=0", col = kColOk;
                else if (has(e.flagsSet, f)) what = "=1", col = kColOk;
                else if (has(e.flagsUndefined, f)) what = "?", col = Syntax::kDim;
                else if (has(e.flagsWritten, f)) what = has(e.flagsRead, f) ? "rw" : "w", col = kColChanged;
                else if (has(e.flagsRead, f)) what = "r", col = Syntax::kCompare;
                if (k) ImGui::SameLine(0, Px(14));
                ImGui::TextColored(col, "%s %s", f, what);
            }
            if (m_mono) ImGui::PopFont();
            ImGui::TextDisabled("r read   w written   =0 cleared   =1 set   ? undefined afterwards   - unchanged");
        }
        else if (e.flags.empty()) ImGui::TextDisabled("No flags changed.");
        else ImGui::TextColored(Syntax::kCompare, "%s", e.flags.c_str());
    }
    if (!e.example.empty())
    {
        ImGui::SeparatorText("Example");
        if (m_mono) ImGui::PushFont(m_mono);
        if (!e.exampleBytes.empty() && !e.exampleLayout.empty())
        {
            // Bytes coloured by part (prefix, REX, opcode, ModRM, SIB, displacement, immediate).
            const float x0 = ImGui::GetCursorPosX();
            LayoutBytes(e.exampleBytes, e.exampleLayout);
            ImGui::SameLine(std::max(ImGui::GetCursorPosX(), x0 + ImGui::CalcTextSize("00 00 00 00 00 00 00 00 ").x));
        }
        else if (!e.exampleBytes.empty())
        {
            ImGui::TextDisabled("%-26s", e.exampleBytes.c_str());
            ImGui::SameLine(0, 0);
        }
        Syntax::Instruction(e.example.c_str());
        if (m_mono) ImGui::PopFont();
        if (!e.exampleBytes.empty() && ImGui::SmallButton(ICON_COPY " Copy bytes")) ImGui::SetClipboardText(e.exampleBytes.c_str());
    }
    ImGui::PopTextWrapPos();

    if (!e.tip.empty())
    {
        ImGui::Spacing();
        Callout("##tip", Syntax::kCall, ICON_FLASH "  Modding tip", e.markdown ? StripInline(e.tip) : e.tip);
    }
    for (size_t k = 0; k < e.sections.size(); k++)
    {
        ImGui::PushID((int)k + 1000);
        ImGui::SeparatorText(StripInline(e.sections[k].title).c_str());
        Markdown(e.sections[k].body, m_mono, false);
        ImGui::PopID();
    }

    // Interactive parts.
    const int labOp = FlagOpFor(e);
    if (!topic || !e.exampleBytes.empty())
    {
        ImGui::Spacing();
        if (ImGui::CollapsingHeader(ICON_EDIT "  Try it: encode and decode", ImGuiTreeNodeFlags_DefaultOpen)) DrawOpcodeTryIt(e);
    }
    if (labOp >= 0)
    {
        if (m_opcLabFor != m_opcSelected)
        {
            m_opcLabOp = labOp;
            m_opcLabFor = m_opcSelected;
        }
        if (ImGui::CollapsingHeader(ICON_PULSE "  Flags lab", ImGuiTreeNodeFlags_DefaultOpen)) DrawOpcodeFlagsLab(e);
    }
    if (!e.forms.empty() &&
        ImGui::CollapsingHeader((std::string(ICON_LAYERS "  Encoded forms (") + std::to_string(e.forms.size()) + ")###forms").c_str()))
        DrawOpcodeForms(e);
    DocLinks(e.see);

    // Instructions this entry talks about, then its neighbours.
    std::vector<int> mentioned;
    {
        const auto& idx = OpcodeWordIndex();
        std::string text = Lower(e.details + " " + e.tip + " " + e.pseudo);
        for (char& c : text)
            if (!isalnum((unsigned char)c)) c = ' ';
        std::istringstream ws(text);
        for (std::string w; ws >> w && mentioned.size() < 16;)
        {
            auto it = idx.find(w);
            if (it == idx.end() || &ref[it->second] == &e) continue;
            if (std::find(mentioned.begin(), mentioned.end(), it->second) == mentioned.end()) mentioned.push_back(it->second);
        }
    }
    auto links = [&](const char* heading, const std::vector<int>& list) {
        if (list.empty()) return;
        ImGui::SeparatorText(heading);
        int shown = 0;
        for (int i : list)
        {
            if (shown++ && ImGui::GetContentRegionAvail().x > ImGui::CalcTextSize(ref[i].mnemonic.c_str()).x + Px(40))
                ImGui::SameLine();
            ImGui::PushID(i);
            ImGui::PushStyleColor(ImGuiCol_Text, IsTopic(ref[i]) ? Glass::kAccentHi : Syntax::MnemonicColor(ref[i].mnemonic));
            if (ImGui::SmallButton(ref[i].mnemonic.c_str())) go(i);
            ImGui::PopStyleColor();
            ImGui::PopID();
            ImGui::SetItemTooltip("%s", ref[i].summary.c_str());
        }
    };
    links("Mentioned here", mentioned);
    std::vector<int> related;
    for (int i = 0; i < (int)ref.size() && related.size() < 14; i++)
        if (&ref[i] != &e && ref[i].category == e.category &&
            std::find(mentioned.begin(), mentioned.end(), i) == mentioned.end())
            related.push_back(i);
    links("Related", related);
}

void App::DrawOpcodeTryIt(const OpcodeRef& e)
{
    // A new entry fills the box with its example (OpenOpcodes fills it with the instruction itself).
    if (m_opcTryFor == -2) m_opcTryFor = m_opcSelected;
    if (m_opcTryFor != m_opcSelected)
    {
        snprintf(m_opcTry, sizeof(m_opcTry), "%s", e.example.c_str());
        m_opcTryFor = m_opcSelected;
    }
    ImGui::TextDisabled("Type an instruction to see its bytes, or bytes to see the instruction.");
    if (m_mono) ImGui::PushFont(m_mono);
    ImGui::SetNextItemWidth(-FLT_MIN);
    ImGui::InputTextWithHint("##opctry", "mov eax, dword ptr [rcx+0x24]    or    8B 41 24", m_opcTry, sizeof(m_opcTry));
    if (m_mono) ImGui::PopFont();

    // Bytes in, or assemble the text (as if at 0x140001000, so RIP-relative operands work).
    constexpr uint64_t kAt = 0x140001000;
    std::vector<uint8_t> bytes;
    std::string err;
    const std::string text = Trim(m_opcTry);
    if (text.empty()) return;
    bool fromBytes = ParseHexBytes(text, bytes);
    if (!fromBytes && !AssembleInstruction(text, true, kAt, bytes, err))
    {
        // Examples like "jne +0x10" use notation the assembler doesn't take: fall back to their bytes.
        std::vector<uint8_t> exb;
        if (text == e.example && ParseHexBytes(e.exampleBytes, exb)) bytes = exb, fromBytes = true;
        else
        {
            ErrorText("%s", err.c_str());
            ImGui::TextDisabled("Relative jumps and calls can't be assembled here; type their bytes instead (E9 10 00 00 00).");
            return;
        }
    }
    ZydisDecoder dec = MakeDecoder(true);
    ZydisDecodedInstruction ins;
    ZydisDecodedOperand ops[ZYDIS_MAX_OPERAND_COUNT];
    if (!ZYAN_SUCCESS(ZydisDecoderDecodeFull(&dec, bytes.data(), bytes.size(), &ins, ops)))
    {
        ImGui::TextColored(kColErr, "(not a valid instruction)");
        return;
    }
    const auto fields = SplitInstruction(ins, bytes.data());

    // The bytes as coloured tiles, each part a colour, then the instruction they make.
    if (m_mono) ImGui::PushFont(m_mono);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 cell = ImGui::CalcTextSize("00");
    const float padX = Px(5), padY = Px(3), gap = Px(3);
    ImVec2 p = ImGui::GetCursorScreenPos();
    p.y += Px(2);
    for (const auto& f : fields)
        for (int i = f.from; i < f.to; i++)
        {
            const ImVec2 a(p.x, p.y), b(p.x + cell.x + 2 * padX, p.y + cell.y + 2 * padY);
            dl->AddRectFilled(a, b, ImGui::GetColorU32(ImVec4(f.color.x, f.color.y, f.color.z, 0.22f)), Px(3));
            dl->AddRect(a, b, ImGui::GetColorU32(ImVec4(f.color.x, f.color.y, f.color.z, 0.6f)), Px(3));
            char hx[4];
            snprintf(hx, sizeof(hx), "%02X", bytes[i]);
            dl->AddText(ImVec2(a.x + padX, a.y + padY), ImGui::GetColorU32(f.color), hx);
            p.x = b.x + gap;
        }
    ImGui::Dummy(ImVec2(p.x - ImGui::GetCursorScreenPos().x, cell.y + 2 * padY + Px(4)));
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Hover the table below for what each part means.");
    ImGui::SameLine(0, Px(12));
    ImGui::AlignTextToFramePadding();
    Syntax::Instruction(FormatInsn(MakeFormatter(), ins, ops, fromBytes ? 0 : kAt).c_str());
    if (m_mono) ImGui::PopFont();
    ImGui::SameLine();
    ImGui::TextDisabled("%d byte%s", ins.length, ins.length == 1 ? "" : "s");
    ImGui::SameLine();
    if (ImGui::SmallButton(ICON_COPY " Copy bytes")) ImGui::SetClipboardText(BytesToHex(bytes.data(), ins.length).c_str());
    if (bytes.size() > ins.length) ImGui::TextDisabled("Only the first instruction is shown (%d of %zu bytes).", ins.length, bytes.size());

    // Part by part.
    if (ImGui::BeginTable("##parts", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_SizingFixedFit))
    {
        ImGui::TableSetupColumn("Bytes");
        ImGui::TableSetupColumn("Part");
        ImGui::TableSetupColumn("Meaning", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableHeadersRow();
        for (const auto& f : fields)
        {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            if (m_mono) ImGui::PushFont(m_mono);
            ImGui::TextColored(f.color, "%s", BytesToHex(bytes.data() + f.from, f.to - f.from).c_str());
            if (m_mono) ImGui::PopFont();
            ImGui::TableNextColumn();
            ImGui::TextColored(f.color, "%s", f.name.c_str());
            ImGui::TableNextColumn();
            ImGui::PushTextWrapPos(0.f);
            ImGui::TextUnformatted(f.meaning.c_str());
            ImGui::PopTextWrapPos();
        }
        ImGui::EndTable();
    }

    // Operands: what is read, what is written.
    if (ImGui::BeginTable("##operands", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_SizingFixedFit))
    {
        ImGui::TableSetupColumn("Operand");
        ImGui::TableSetupColumn("Kind");
        ImGui::TableSetupColumn("Size");
        ImGui::TableSetupColumn("Access", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableHeadersRow();
        for (int i = 0; i < ins.operand_count; i++)
        {
            const ZydisDecodedOperand& op = ops[i];
            if (op.type == ZYDIS_OPERAND_TYPE_REGISTER &&
                (op.reg.value == ZYDIS_REGISTER_RFLAGS || op.reg.value == ZYDIS_REGISTER_EFLAGS || op.reg.value == ZYDIS_REGISTER_FLAGS))
                continue; // the Flags section covers these
            std::string what, kind;
            switch (op.type)
            {
            case ZYDIS_OPERAND_TYPE_REGISTER: kind = "register"; what = ZydisRegisterGetString(op.reg.value); break;
            case ZYDIS_OPERAND_TYPE_MEMORY:
                kind = op.mem.type == ZYDIS_MEMOP_TYPE_AGEN ? "address (not read)" : "memory";
                what = "[";
                if (op.mem.base != ZYDIS_REGISTER_NONE) what += ZydisRegisterGetString(op.mem.base);
                if (op.mem.index != ZYDIS_REGISTER_NONE)
                    what += std::string(what.size() > 1 ? "+" : "") + ZydisRegisterGetString(op.mem.index) + "*" + std::to_string(op.mem.scale);
                if (op.mem.disp.value || what.size() == 1)
                    what += (op.mem.disp.value < 0 ? "-" : (what.size() > 1 ? "+" : "")) +
                            Hex((uint64_t)(op.mem.disp.value < 0 ? -op.mem.disp.value : op.mem.disp.value));
                what += "]";
                break;
            case ZYDIS_OPERAND_TYPE_IMMEDIATE:
                kind = op.imm.is_relative ? "relative target" : "immediate";
                what = op.imm.is_signed ? std::to_string(op.imm.value.s) : Hex(op.imm.value.u);
                break;
            case ZYDIS_OPERAND_TYPE_POINTER: kind = "far pointer"; what = Hex(op.ptr.offset); break;
            default: continue;
            }
            if (op.visibility != ZYDIS_OPERAND_VISIBILITY_EXPLICIT) kind += ", implicit";
            const bool rd = op.actions & ZYDIS_OPERAND_ACTION_MASK_READ, wr = op.actions & ZYDIS_OPERAND_ACTION_MASK_WRITE;
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            if (m_mono) ImGui::PushFont(m_mono);
            ImGui::TextUnformatted(what.c_str());
            if (m_mono) ImGui::PopFont();
            ImGui::TableNextColumn();
            ImGui::TextDisabled("%s", kind.c_str());
            ImGui::TableNextColumn();
            ImGui::Text("%u-bit", op.size);
            ImGui::TableNextColumn();
            ImGui::TextColored(wr ? kColChanged : kColOk, "%s", rd && wr ? "read + write" : wr ? "write" : rd ? "read" : "-");
        }
        ImGui::EndTable();
    }
}

// Every encoded form of the instruction (from the downloaded docs): bytes coloured by part.
void App::DrawOpcodeForms(const OpcodeRef& e)
{
    ImGui::SetNextItemWidth(Px(260));
    ImGui::InputTextWithHint("##formfilter", "Filter: r64, imm8, xmm, 48 8B ...", m_opcFormFilter, sizeof(m_opcFormFilter));
    ImGui::SameLine();
    ImGui::TextDisabled("Click a row to copy its bytes.");
    const std::string f = Lower(Trim(m_opcFormFilter));
    bool flagsDiffer = false;
    for (const auto& form : e.forms) flagsDiffer |= form.flags != e.forms.front().flags;
    const int cols = flagsDiffer ? 6 : 5;
    if (!ImGui::BeginTable("##forms", cols, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_SizingFixedFit))
        return;
    ImGui::TableSetupColumn("Operands");
    ImGui::TableSetupColumn("Example");
    ImGui::TableSetupColumn("Bytes");
    ImGui::TableSetupColumn("Len");
    ImGui::TableSetupColumn("Ext", flagsDiffer ? 0 : ImGuiTableColumnFlags_WidthStretch);
    if (flagsDiffer) ImGui::TableSetupColumn("Flags", ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableHeadersRow();
    for (size_t k = 0; k < e.forms.size(); k++)
    {
        const OpcodeForm& form = e.forms[k];
        if (!f.empty() && Lower(form.operands + " " + form.text + " " + form.bytes + " " + form.ext).find(f) == std::string::npos) continue;
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::PushID((int)k);
        if (m_mono) ImGui::PushFont(m_mono);
        if (ImGui::Selectable(form.operands.empty() ? "-" : form.operands.c_str(), false, ImGuiSelectableFlags_SpanAllColumns))
            ImGui::SetClipboardText(form.bytes.c_str());
        ImGui::SetItemTooltip("Copy %s", form.bytes.c_str());
        ImGui::TableNextColumn();
        Syntax::Instruction(form.text.c_str());
        ImGui::TableNextColumn();
        LayoutBytes(form.bytes, form.layout);
        if (m_mono) ImGui::PopFont();
        ImGui::TableNextColumn();
        ImGui::Text("%d", form.length);
        ImGui::TableNextColumn();
        ImGui::TextDisabled("%s", form.ext.c_str());
        if (flagsDiffer)
        {
            ImGui::TableNextColumn();
            ImGui::TextDisabled("%s", form.flags.c_str());
        }
        ImGui::PopID();
    }
    ImGui::EndTable();
    static const struct { char role; const char* name; } kLegend[] = {
        { 'p', "prefix" }, { 'r', "REX / VEX" }, { 'o', "opcode" }, { 'm', "ModRM" }, { 's', "SIB" }, { 'd', "displacement" }, { 'i', "immediate" },
    };
    ImGui::TextDisabled("Bytes:");
    for (const auto& l : kLegend)
    {
        ImGui::SameLine();
        ImGui::TextColored(ByteRoleColor(l.role), "%s", l.name);
    }
}

void App::DrawOpcodeFlagsLab(const OpcodeRef& e)
{
    ImGui::TextDisabled("Run it on numbers: see the result, every flag, and which conditional jumps would be taken.");
    ImGui::SetNextItemWidth(Px(80));
    ImGui::Combo("##labop", &m_opcLabOp, kFlagOpNames, kOpCount);
    const bool unary = m_opcLabOp == kInc || m_opcLabOp == kDec || m_opcLabOp == kNeg;
    const bool shift = m_opcLabOp >= kShl;
    ImGui::SameLine();
    static const int kSizes[] = { 8, 16, 32, 64 };
    static const char* kSizeNames[] = { "8-bit (al)", "16-bit (ax)", "32-bit (eax)", "64-bit (rax)" };
    int sizeIdx = 2;
    for (int i = 0; i < 4; i++)
        if (kSizes[i] == m_opcLabBits) sizeIdx = i;
    ImGui::SetNextItemWidth(Px(120));
    if (ImGui::Combo("##labsize", &sizeIdx, kSizeNames, 4)) m_opcLabBits = kSizes[sizeIdx];
    ImGui::SameLine();
    ImGui::SetNextItemWidth(Px(110));
    ImGui::InputText("##laba", m_opcLabA, sizeof(m_opcLabA));
    ImGui::SetItemTooltip("First operand (dst): decimal, -5, or 0x1F");
    if (!unary)
    {
        ImGui::SameLine();
        ImGui::TextDisabled(",");
        ImGui::SameLine();
        ImGui::SetNextItemWidth(Px(110));
        ImGui::InputText("##labb", m_opcLabB, sizeof(m_opcLabB));
        ImGui::SetItemTooltip(shift ? "Shift count" : "Second operand (src)");
    }
    if (m_opcLabOp == kAdc || m_opcLabOp == kSbb || m_opcLabOp == kInc || m_opcLabOp == kDec)
    {
        ImGui::SameLine();
        ImGui::Checkbox("CF in", &m_opcLabCarry);
    }

    uint64_t a = 0, b = 0;
    if (!ParseNumber(m_opcLabA, a) || (!unary && !ParseNumber(m_opcLabB, b)))
    {
        ImGui::TextColored(kColErr, "Type numbers: 25, -7 or 0x1F.");
        return;
    }
    const int bits = m_opcLabBits;
    const uint64_t mask = bits == 64 ? ~0ull : (1ull << bits) - 1;
    const FlagResult r = RunFlagOp(m_opcLabOp, a, b, bits, m_opcLabCarry);
    const bool discards = m_opcLabOp == kCmp || m_opcLabOp == kTest;

    if (m_mono) ImGui::PushFont(m_mono);
    char expr[160];
    if (unary) snprintf(expr, sizeof(expr), "%s %lld", kFlagOpNames[m_opcLabOp], (long long)Signed(a & mask, bits));
    else snprintf(expr, sizeof(expr), "%s %lld, %lld", kFlagOpNames[m_opcLabOp], (long long)Signed(a & mask, bits), (long long)Signed(b & mask, bits));
    ImGui::TextColored(Syntax::MnemonicColor(kFlagOpNames[m_opcLabOp]), "%s", expr);
    ImGui::SameLine();
    ImGui::TextDisabled(discards ? "->  (result discarded)" : "->");
    ImGui::SameLine();
    ImGui::TextColored(Syntax::kNumber, "%s", Hex(r.result).c_str());
    ImGui::SameLine();
    ImGui::TextDisabled("= %llu unsigned = %lld signed", (unsigned long long)r.result, (long long)Signed(r.result, bits));
    if (m_mono) ImGui::PopFont();
    if (!r.flagsChanged)
    {
        ImGui::TextDisabled("A shift by 0 leaves every flag as it was.");
        return;
    }

    // The flags as lit / unlit pills.
    static const struct { const char* name; uint64_t bit; const char* what; } kFlags[] = {
        { "CF", 0x1, "carry: an unsigned result didn't fit (or borrowed)" },
        { "PF", 0x4, "parity: the low byte has an even number of 1 bits" },
        { "AF", 0x10, "adjust: carry out of bit 3 (BCD maths only)" },
        { "ZF", 0x40, "zero: the result is 0" },
        { "SF", 0x80, "sign: the result's top bit (negative if signed)" },
        { "OF", 0x800, "overflow: a signed result didn't fit" },
    };
    for (const auto& f : kFlags)
    {
        const bool on = r.flags & f.bit;
        ImGui::PushStyleColor(ImGuiCol_Button, on ? ImVec4(Syntax::kCompare.x, Syntax::kCompare.y, Syntax::kCompare.z, 0.45f)
                                                  : ImGui::GetStyleColorVec4(ImGuiCol_FrameBg));
        ImGui::PushStyleColor(ImGuiCol_Text, on ? ImGui::GetStyleColorVec4(ImGuiCol_Text) : ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
        ImGui::SmallButton((std::string(f.name) + (on ? "=1" : "=0")).c_str());
        ImGui::PopStyleColor(2);
        ImGui::SetItemTooltip("%s", f.what);
        ImGui::SameLine();
    }
    ImGui::NewLine();

    // Every condition: taken or not. The one this entry is about is marked; click a row to open it.
    const auto& ref = OpcodeReference();
    const auto& conds = OpcodeConditions();
    if (ImGui::BeginTable("##conds", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_SizingFixedFit))
    {
        ImGui::TableSetupColumn("Jump");
        ImGui::TableSetupColumn("When");
        ImGui::TableSetupColumn("Test");
        ImGui::TableSetupColumn("Result", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableHeadersRow();
        for (const auto& c : conds)
        {
            const std::string mn = std::string("j") + c.name;
            int idx = -1;
            for (int i = 0; i < (int)ref.size(); i++)
                if (ref[i].mnemonic == mn) idx = i;
            const bool taken = ConditionHolds(c.cc, r.flags);
            ImGui::TableNextRow();
            if (e.mnemonic == mn)
                ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg1, ImGui::GetColorU32(ImVec4(Glass::kAccent.x, Glass::kAccent.y, Glass::kAccent.z, 0.18f)));
            ImGui::TableNextColumn();
            ImGui::PushID(c.cc);
            if (m_mono) ImGui::PushFont(m_mono);
            ImGui::PushStyleColor(ImGuiCol_Text, Syntax::kJump);
            if (ImGui::Selectable(mn.c_str(), false, ImGuiSelectableFlags_SpanAllColumns) && idx >= 0)
            {
                OpcodeGo(idx);
                m_opcScrollList = true;
            }
            ImGui::PopStyleColor();
            if (m_mono) ImGui::PopFont();
            ImGui::PopID();
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(c.meaning);
            ImGui::TableNextColumn();
            ImGui::TextDisabled("%s", c.test);
            ImGui::TableNextColumn();
            if (taken) ImGui::TextColored(kColOk, ICON_CHECK "  jumps");
            else ImGui::TextDisabled("falls through");
        }
        ImGui::EndTable();
    }
}

// ------------------------------------------------------------------------------------- C++ Hooks guide

void App::OpenHookGuide(const std::string& query)
{
    snprintf(m_hgSearch, sizeof(m_hgSearch), "%s", query.c_str());
    m_hgCategory = 0;
    m_hgPickBest = !query.empty();
    OpenWindow(m_showHookGuide, kWinHookGuide);
}

void App::DrawHookGuide()
{
    ImGui::SetNextWindowSize(ImVec2(Px(980), Px(680)), ImGuiCond_FirstUseEver);
    if (!Glass::BeginPanel(kWinHookGuide, &m_showHookGuide)) return;
    const auto& docs = HookDocs();
    const auto& cats = HookDocCategories();

    const float catW = Px(210);
    if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
    ImGui::SetNextItemWidth(-catW - ImGui::GetStyle().ItemSpacing.x);
    if (ImGui::InputTextWithHint("##hgsearch", "Search: skip, return, float, pointer, print, crash ...", m_hgSearch, sizeof(m_hgSearch)))
        m_hgPickBest = true;
    ImGui::SameLine();
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (ImGui::BeginCombo("##hgcat", m_hgCategory == 0 ? "All topics" : cats[m_hgCategory - 1].c_str()))
    {
        if (ImGui::Selectable("All topics", m_hgCategory == 0)) m_hgCategory = 0, m_hgPickBest = true;
        for (size_t c = 0; c < cats.size(); c++)
            if (ImGui::Selectable(cats[c].c_str(), m_hgCategory == (int)c + 1)) m_hgCategory = (int)c + 1, m_hgPickBest = true;
        ImGui::EndCombo();
    }

    const std::string q = Lower(Trim(m_hgSearch));
    std::vector<std::string> words;
    {
        std::istringstream ws(q);
        for (std::string w; ws >> w;) words.push_back(w);
    }
    struct Hit { int idx; int score; };
    std::vector<Hit> hits;
    for (int i = 0; i < (int)docs.size(); i++)
    {
        const HookDoc& d = docs[i];
        if (m_hgCategory > 0 && d.category != cats[m_hgCategory - 1]) continue;
        if (q.empty()) { hits.push_back({ i, 0 }); continue; }
        const std::string title = Lower(d.title);
        const std::string hay = title + " " + Lower(d.keywords) + " " + Lower(d.category) + " " + Lower(d.summary) + " " +
                                Lower(d.syntax) + " " + Lower(d.details) + " " + Lower(d.example) + " " + Lower(d.notes);
        // "skip" finds "ctx.Skip()": compare against the title's words too.
        std::string bare;
        for (char c : title) bare += isalnum((unsigned char)c) ? c : ' ';
        int s = Score(q, words, title, Lower(d.keywords) + " " + bare, Lower(d.summary), hay);
        if (s) hits.push_back({ i, s });
    }
    if (!q.empty())
        std::stable_sort(hits.begin(), hits.end(), [](const Hit& a, const Hit& b) { return a.score > b.score; });
    bool selVisible = false;
    for (const Hit& h : hits) selVisible |= h.idx == m_hgSelected;
    if (!hits.empty() && (m_hgPickBest || !selVisible)) m_hgSelected = hits.front().idx;
    m_hgPickBest = false;
    if (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) && !hits.empty())
    {
        int pos = 0;
        for (int k = 0; k < (int)hits.size(); k++)
            if (hits[k].idx == m_hgSelected) pos = k;
        if (ImGui::IsKeyPressed(ImGuiKey_DownArrow)) pos = std::min(pos + 1, (int)hits.size() - 1);
        if (ImGui::IsKeyPressed(ImGuiKey_UpArrow)) pos = std::max(pos - 1, 0);
        m_hgSelected = hits[pos].idx;
    }

    const float listW = std::max(Px(260), ImGui::GetContentRegionAvail().x * 0.30f);
    const float barH = ImGui::GetFrameHeightWithSpacing();
    ImGui::BeginChild("##hglist", ImVec2(listW, -barH), ImGuiChildFlags_Borders);
    if (hits.empty()) ImGui::TextDisabled("Nothing matches. Try fewer words.");
    std::string lastCat;
    for (const Hit& h : hits)
    {
        const HookDoc& d = docs[h.idx];
        if (q.empty() && d.category != lastCat)
        {
            ImGui::SeparatorText(d.category.c_str());
            lastCat = d.category;
        }
        ImGui::PushID(h.idx);
        const bool api = !d.syntax.empty();
        if (api && m_mono) ImGui::PushFont(m_mono);
        if (api) ImGui::PushStyleColor(ImGuiCol_Text, Syntax::kMove);
        if (ImGui::Selectable(d.title.c_str(), h.idx == m_hgSelected)) m_hgSelected = h.idx;
        if (api) ImGui::PopStyleColor();
        if (api && m_mono) ImGui::PopFont();
        ImGui::SetItemTooltip("%s", d.summary.c_str());
        if (h.idx == m_hgSelected && ImGui::IsWindowAppearing()) ImGui::SetScrollHereY(0.3f);
        ImGui::PopID();
    }
    ImGui::EndChild();

    ImGui::SameLine();
    ImGui::BeginChild("##hgdetail", ImVec2(0, -barH), ImGuiChildFlags_Borders);
    if (m_hgSelected >= 0 && m_hgSelected < (int)docs.size())
    {
        const HookDoc& d = docs[m_hgSelected];
        const bool api = !d.syntax.empty();
        if (Glass::GetFonts().title) ImGui::PushFont(Glass::GetFonts().title);
        ImGui::TextColored(api ? Syntax::kMove : Glass::kAccentHi, "%s", d.title.c_str());
        if (Glass::GetFonts().title) ImGui::PopFont();
        ImGui::SameLine();
        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("%s", d.category.c_str());
        if (Glass::GetFonts().bold) ImGui::PushFont(Glass::GetFonts().bold);
        ImGui::TextWrapped("%s", d.summary.c_str());
        if (Glass::GetFonts().bold) ImGui::PopFont();

        if (api)
        {
            ImGui::SeparatorText("Syntax");
            CodeBlock("##syntax", d.syntax, m_mono);
        }
        if (!d.details.empty())
        {
            ImGui::SeparatorText(api ? "What it does" : "Details");
            if (d.markdown) Markdown(d.details, m_mono, true);
            else Prose(d.details, m_mono);
        }
        if (!d.example.empty())
        {
            ImGui::SeparatorText("Example");
            CodeBlock("##example", d.example, m_mono);
            if (ImGui::SmallButton(ICON_COPY " Copy")) ImGui::SetClipboardText(d.example.c_str());
            ImGui::SameLine();
            if (ImGui::SmallButton(ICON_ADD " Insert into the editor"))
            {
                CppLoadSource();
                if (!m_cppSource.empty() && m_cppSource.back() != '\n') m_cppSource += '\n';
                m_cppSource += "\n" + d.example;
                m_cppSaveAt = ImGui::GetTime() + 0.5;
                OpenWindow(m_showCppHook, kWinCppHook);
            }
            ImGui::SetItemTooltip("Appends this example to the end of the code in the C++ Hooks window.\n"
                                  "Change the addresses to ones in your game before pressing F5.");
        }
        if (!d.notes.empty())
        {
            ImGui::Spacing();
            Callout("##notes", Syntax::kCall, ICON_WARNING "  Watch out", d.markdown ? StripInline(d.notes) : d.notes);
        }
        for (size_t k = 0; k < d.sections.size(); k++)
        {
            ImGui::PushID((int)k + 1000);
            ImGui::SeparatorText(StripInline(d.sections[k].title).c_str());
            Markdown(d.sections[k].body, m_mono, true);
            ImGui::PopID();
        }
        DocLinks(d.see);
        ImGui::SeparatorText(("More in " + d.category).c_str());
        int shown = 0;
        for (int i = 0; i < (int)docs.size(); i++)
        {
            if (i == m_hgSelected || docs[i].category != d.category) continue;
            if (shown++ && ImGui::GetContentRegionAvail().x > ImGui::CalcTextSize(docs[i].title.c_str()).x + Px(40)) ImGui::SameLine();
            ImGui::PushID(i);
            if (ImGui::SmallButton(docs[i].title.c_str())) m_hgSelected = i;
            ImGui::PopID();
            ImGui::SetItemTooltip("%s", docs[i].summary.c_str());
        }
    }
    ImGui::EndChild();
    const bool valid = m_hgSelected >= 0 && m_hgSelected < (int)docs.size();
    DocsBar(valid ? "hooks/" + (docs[m_hgSelected].id.empty() ? Slug(docs[m_hgSelected].title) : docs[m_hgSelected].id) : "hooks");
    ImGui::End();
}
