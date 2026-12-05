// What the C++ editor's helpers need from the app: the hook docs for hover, the header viewer that
// Ctrl+click opens, and the headers generated from the Structures window and the cheat table.
#include "app/app.h"
#include "app/structs.h"
#include "code/hookdocs.h"
#include "code/onlinedocs.h"
#include "core/paths.h"
#include "core/strutil.h"
#include "ui/glass.h"
#include "ui/icons.h"
#include "ui/ui.h"
#include "imgui.h"

#include <windows.h>
#include <shellapi.h>

#include <algorithm>
#include <cctype>
#include <cstring>
#include <map>
#include <set>

// ------------------------------------------------------------------------------------- docs for hover

std::string App::CodeDoc(const std::string& name)
{
    static int version = -1;
    static std::map<std::string, std::string> cache;
    if (version != OnlineDocs::Version())
    {
        version = OnlineDocs::Version();
        cache.clear();
    }
    auto it = cache.find(name);
    if (it != cache.end()) return it->second;
    std::string out;
    for (const HookDoc& d : HookDocs())
    {
        // "Mem<T>(addr)", "ctx.Skip()", "Print(fmt, ...)"
        const std::string& t = d.title;
        if (t.compare(0, name.size(), name) != 0) continue;
        const char next = t.size() > name.size() ? t[name.size()] : '\0';
        if (next != '\0' && next != '(' && next != '<' && next != ' ') continue;
        out = d.summary;
        std::string para = d.details.substr(0, d.details.find("\n\n"));
        if (d.markdown) // light clean-up: `code` and **bold** read fine without the marks
        {
            std::string clean;
            for (size_t i = 0; i < para.size(); i++)
            {
                if (para[i] == '`') continue;
                if (para[i] == '*' && i + 1 < para.size() && para[i + 1] == '*') { i++; continue; }
                clean += para[i];
            }
            para.swap(clean);
        }
        for (char& c : para)
            if (c == '\n') c = ' ';
        if (!para.empty()) out += (out.empty() ? "" : "\n\n") + para;
        if (!d.syntax.empty()) out = d.syntax + "\n\n" + out;
        break;
    }
    cache[name] = out;
    return out;
}

// ------------------------------------------------------------------------------------- header viewer

void App::OpenHeaderPeek(const std::string& path, int line)
{
    std::string all;
    if (!ReadTextFile(Utf8ToWide(path.c_str()), all)) return;
    // Just the part around the declaration: a 20,000-line SDK header would be slow to draw whole.
    const int before = 150, after = 350;
    m_peek.first = line > before ? line - before : 1;
    size_t a = 0;
    for (int l = 1; l < m_peek.first && a < all.size(); a++)
        if (all[a] == '\n') l++;
    size_t b = a;
    for (int l = m_peek.first; l < line + after && b < all.size(); b++)
        if (all[b] == '\n') l++;
    m_peek.text = all.substr(a, b - a);
    m_peek.text.erase(std::remove(m_peek.text.begin(), m_peek.text.end(), '\r'), m_peek.text.end());
    m_peek.path = path;
    m_peek.line = line;
    m_peek.open = true;
    m_peek.scroll = true;
    ImGui::SetWindowFocus("###x90headerpeek");
}

void App::DrawHeaderPeek()
{
    if (!m_peek.open) return;
    const size_t slash = m_peek.path.find_last_of("\\/");
    const std::string base = slash == std::string::npos ? m_peek.path : m_peek.path.substr(slash + 1);
    const std::string title = std::string(ICON_LAYERS "  ") + base + "###x90headerpeek";
    if (!Glass::BeginPanel(title.c_str(), &m_peek.open, ImVec2(Px(760), Px(560)))) return;
    int lines = 1;
    for (char c : m_peek.text) lines += c == '\n';
    ImGui::TextDisabled("%s   line %d   (showing %d-%d, read-only)", m_peek.path.c_str(), m_peek.line, m_peek.first, m_peek.first + lines - 1);
    if (ImGui::SmallButton(ICON_OPEN "  Open file"))
        ShellExecuteW(nullptr, L"open", Utf8ToWide(m_peek.path.c_str()).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    ImGui::SameLine();
    if (ImGui::SmallButton(ICON_COPY "  Copy path")) ImGui::SetClipboardText(m_peek.path.c_str());
    std::string copy = m_peek.text; // edits are thrown away
    Glass::CodeEditor("##peek", copy, ImVec2(-FLT_MIN, -FLT_MIN), 0, m_mono, m_peek.line - m_peek.first + 1, m_peek.scroll);
    m_peek.scroll = false;
    ImGui::End();
}

// ------------------------------------------------------------------------------------- generated headers

namespace
{
// An x90 address expression ([[game.exe+10]+8]+4) as C++ that works out the same address inside the
// game: [x] reads a pointer, a module name is its base, numbers are hex (#123 decimal).
struct ExprToCpp
{
    const std::string& s;
    size_t pos = 0;
    std::string error;

    void Ws() { while (pos < s.size() && isspace((unsigned char)s[pos])) pos++; }
    bool Fail(const std::string& e) { if (error.empty()) error = e; return false; }

    bool Expr(std::string& out)
    {
        if (!Term(out)) return false;
        for (;;)
        {
            Ws();
            if (pos >= s.size() || (s[pos] != '+' && s[pos] != '-')) return true;
            const char op = s[pos++];
            std::string r;
            if (!Term(r)) return false;
            out += std::string(" ") + op + " " + r;
        }
    }
    bool Term(std::string& out)
    {
        if (!Factor(out)) return false;
        for (;;)
        {
            Ws();
            if (pos >= s.size() || s[pos] != '*') return true;
            pos++;
            std::string r;
            if (!Factor(r)) return false;
            out += " * " + r;
        }
    }
    bool Factor(std::string& out)
    {
        Ws();
        if (pos >= s.size()) return Fail("it ends too early");
        const char c = s[pos];
        if (c == '[' || c == '(')
        {
            pos++;
            std::string inner;
            if (!Expr(inner)) return false;
            Ws();
            if (pos >= s.size() || s[pos] != (c == '[' ? ']' : ')')) return Fail("a bracket isn't closed");
            pos++;
            out = c == '[' ? "memhook::Read<uint64_t>(" + inner + ")" : "(" + inner + ")";
            return true;
        }
        if (c == '"')
        {
            const size_t e = s.find('"', pos + 1);
            if (e == std::string::npos) return Fail("a quote isn't closed");
            out = "memhook::Module(\"" + s.substr(pos + 1, e - pos - 1) + "\")";
            pos = e + 1;
            return true;
        }
        const size_t start = pos;
        while (pos < s.size() && (isalnum((unsigned char)s[pos]) || s[pos] == '_' || s[pos] == '.' || s[pos] == '#')) pos++;
        // A module name with '-' in it (test-prog.exe): the longest dashed run that ends in .exe / .dll.
        {
            size_t end = pos, best = 0;
            while (end + 1 < s.size() && s[end] == '-' && (isalnum((unsigned char)s[end + 1]) || s[end + 1] == '_'))
            {
                end++;
                while (end < s.size() && (isalnum((unsigned char)s[end]) || s[end] == '_' || s[end] == '.')) end++;
                if (end - start > 4 && (_strnicmp(s.c_str() + end - 4, ".exe", 4) == 0 || _strnicmp(s.c_str() + end - 4, ".dll", 4) == 0))
                    best = end;
            }
            if (best) pos = best;
        }
        const std::string tok = s.substr(start, pos - start);
        if (tok.empty()) return Fail(std::string("'") + c + "' isn't understood");
        if (tok[0] == '#')
        {
            out = tok.substr(1);
            return !out.empty() && out.find_first_not_of("0123456789") == std::string::npos ? true : Fail("bad number " + tok);
        }
        if (tok.find_first_not_of("0123456789abcdefABCDEF") == std::string::npos)
        {
            out = "0x" + tok;
            return true;
        }
        if (tok.find('.') != std::string::npos)
        {
            out = "memhook::Module(\"" + tok + "\")";
            return true;
        }
        return Fail("'" + tok + "' is only known to x90");
    }
};

bool TranslateExpr(const std::string& expr, std::string& out, std::string& error)
{
    ExprToCpp p{ expr };
    if (!p.Expr(out)) { error = p.error; return false; }
    p.Ws();
    if (p.pos != expr.size()) { error = "unexpected '" + expr.substr(p.pos) + "'"; return false; }
    return true;
}

// A C++ name for a table entry: "Ammo (clip)" -> Ammo_clip, unique within `used`.
std::string Ident(const std::string& name, std::set<std::string>& used)
{
    std::string s;
    for (char c : name)
    {
        if (isalnum((unsigned char)c)) s += c;
        else if (!s.empty() && s.back() != '_') s += '_';
    }
    while (!s.empty() && s.back() == '_') s.pop_back();
    if (s.empty()) s = "value";
    if (isdigit((unsigned char)s[0])) s = "_" + s;
    std::string u = s;
    for (int n = 2; used.count(u); n++) u = s + "_" + std::to_string(n);
    used.insert(u);
    return u;
}

const char* CType(ValueType t)
{
    switch (t)
    {
    case ValueType::Int8: return "int8_t";
    case ValueType::UInt8: return "uint8_t";
    case ValueType::Int16: return "int16_t";
    case ValueType::UInt16: return "uint16_t";
    case ValueType::Int32: return "int32_t";
    case ValueType::UInt32: return "uint32_t";
    case ValueType::Int64: return "int64_t";
    case ValueType::UInt64: return "uint64_t";
    case ValueType::Float: return "float";
    case ValueType::Double: return "double";
    default: return nullptr; // strings / byte arrays: the address only
    }
}

std::string OneLine(std::string s)
{
    for (char& c : s)
        if (c == '\n' || c == '\r') c = ' ';
    return s;
}

std::string StructsHeader(const std::vector<StructDef>& defs, bool is64)
{
    std::string h = "// x90_structs.h - written by x90 from the Structures window; it's rewritten when they change,\n"
                    "// so edit the structures there rather than here. #include \"x90_structs.h\" in a script.\n"
                    "#pragma once\n#include <cstdint>\n#include \"memhook.h\"\n\n";
    std::set<std::string> names;
    for (const StructDef& def : defs)
    {
        // Only named / hand-typed fields are saved: the bytes between them become padding (ExportStruct
        // folds runs of unnamed hex8 into one array), so every field keeps its offset.
        StructDef s = def;
        std::vector<StructField> sorted = def.fields;
        std::sort(sorted.begin(), sorted.end(), [](const StructField& a, const StructField& b) { return a.offset < b.offset; });
        s.fields.clear();
        uint32_t at = 0;
        auto pad = [&](uint32_t to) {
            for (; at < to; at++)
            {
                StructField f;
                f.offset = at;
                s.fields.push_back(f);
            }
        };
        for (const StructField& f : sorted)
        {
            const uint32_t size = FieldSize(f.kind, f.len, is64);
            if (f.offset < at || f.offset + size > def.size) continue; // overlaps the one before / past the end
            pad(f.offset);
            s.fields.push_back(f);
            at = f.offset + size;
        }
        pad(def.size);
        std::string code = ExportStruct(s, is64);
        // ExportStruct's name for it: "struct <name> {"
        const size_t a = code.find("struct ");
        const size_t b = a == std::string::npos ? std::string::npos : code.find(" {", a);
        if (b == std::string::npos) continue;
        const std::string name = code.substr(a + 7, b - a - 7);
        if (!names.insert(name).second) continue; // two tabs with the same name: the first one
        h += code;
        // Where it lives: an instance address the C++ can follow too.
        const std::string inst = s.instances.empty() ? std::string() : s.instances[0];
        std::string cpp, err;
        if (!inst.empty() && TranslateExpr(inst, cpp, err))
            h += "// " + name + " at " + OneLine(inst) + "\ninline " + name + "* " + name + "_at() { return (" + name +
                 "*)(uintptr_t)(" + cpp + "); }\n";
        else if (!inst.empty())
            h += "// " + name + " is at " + OneLine(inst) + " (" + err + ")\n";
        h += "\n";
    }
    return h;
}

std::string TableHeader(CheatTable& table)
{
    std::string h = "// x90_table.h - written by x90 from the cheat table \"" + OneLine(table.name) +
                    "\"; it's rewritten when the table changes.\n"
                    "// #include \"x90_table.h\" in a script: table::Health() is the value as a variable "
                    "(read it, assign it, +=),\n// table::Health_addr() its address, worked out again on every call.\n"
                    "#pragma once\n#include <cstdint>\n#include \"memhook.h\"\n\nnamespace table\n{\n";
    std::set<std::string> used;
    std::vector<std::string> path; // group names, for the comments
    ForEachEntry(table.entries, [&](CtEntry& e, int depth) {
        path.resize(depth);
        if (e.kind == CtKind::Group)
        {
            path.push_back(e.name);
            return;
        }
        if (e.kind != CtKind::Value || e.address.empty()) return;
        std::string where;
        for (const std::string& g : path) where += g + " / ";
        const std::string id = Ident(e.name, used);
        std::string cpp, err;
        h += "// " + OneLine(where + e.name) + ": " + OneLine(e.address) + "  (" + ValueTypeName(e.type) + ")\n";
        if (!TranslateExpr(e.address, cpp, err))
        {
            h += "//   not available here: " + err + "\n";
            return;
        }
        h += "inline uint64_t " + id + "_addr() { return " + cpp + "; }\n";
        if (const char* t = CType(e.type))
            h += "inline memhook::Ref<" + std::string(t) + "> " + id + "() { return memhook::Mem<" + t + ">(" + id + "_addr()); }\n";
    });
    h += "} // namespace table\n";
    return h;
}

void WriteIfChanged(const std::wstring& path, const std::string& text, std::string& last)
{
    if (text == last) return;
    std::string onDisk;
    if (!ReadTextFile(path, onDisk) || onDisk != text) WriteTextFile(path, text);
    last = text;
}
} // namespace

void App::UpdateGeneratedHeaders()
{
    if (!m_cppGenHeaders) return;
    const double now = ImGui::GetTime();
    if (now - m_genHeadersAt < 1.0) return;
    m_genHeadersAt = now;
    if (!m_structsLoaded)
    {
        m_structs = LoadStructs(DataPath(L"structs.txt", L"x90_structs.txt").c_str());
        for (auto& s : m_structs) m_structNextId = std::max(m_structNextId, s.id + 1);
        m_structsLoaded = true;
    }
    const std::wstring dir = DataDir() + L"\\include";
    CreateDirectoryW(DataDir().c_str(), nullptr);
    CreateDirectoryW(dir.c_str(), nullptr);
    const bool is64 = m_proc.IsOpen() ? m_proc.Is64() : true;
    WriteIfChanged(dir + L"\\x90_structs.h", StructsHeader(m_structs, is64), m_genStructs);
    WriteIfChanged(dir + L"\\x90_table.h", TableHeader(m_table), m_genTable);
}
