#include "app/structs.h"
#include "core/values.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>

namespace
{
const char* kNames[] = { "hex8", "hex16", "hex32", "hex64", "int8", "int16", "int32", "int64",
                         "uint8", "uint16", "uint32", "uint64", "float", "double", "pointer", "ascii", "utf16" };
static_assert(sizeof(kNames) / sizeof(kNames[0]) == (size_t)FieldKind::Count);

bool PlausibleFloat(float f)
{
    if (!std::isfinite(f) || f == 0.0f) return false;
    float a = std::fabs(f);
    return a >= 1e-4f && a <= 1e7f;
}

bool PlausibleDouble(uint64_t bits)
{
    double d;
    memcpy(&d, &bits, 8);
    if (!std::isfinite(d) || d == 0.0) return false;
    double a = std::fabs(d);
    if (a < 1e-4 || a > 1e9) return false;
    // A double built from a small int pair is unlikely: require an exponent near 1.0.
    uint32_t exp = (uint32_t)((bits >> 52) & 0x7FF);
    return exp >= 0x3F0 && exp <= 0x420;
}

// A value a person would write: survives a round trip through 6 significant digits.
bool IsRound(double v)
{
    char b[32];
    snprintf(b, sizeof(b), "%.6g", v);
    return strtod(b, nullptr) == v;
}
bool IsRound(float v)
{
    char b[32];
    snprintf(b, sizeof(b), "%.6g", v);
    return (float)strtod(b, nullptr) == v;
}

// Readable committed memory, cached per 64 KB granule for the duration of one guess.
struct PtrCheck
{
    const Process& proc;
    std::map<uint64_t, bool> cache;
    bool operator()(uint64_t v)
    {
        if (v < 0x10000 || v > proc.MaxAddress()) return false;
        uint64_t key = v >> 16;
        auto it = cache.find(key);
        if (it != cache.end()) return it->second;
        RegionInfo r;
        bool ok = proc.QueryRegion(v, r) && r.state == MEM_COMMIT && IsReadable(r.protect);
        cache[key] = ok;
        return ok;
    }
};

// Printable ASCII run at p (bounded by n), terminated by a NUL inside the bound. Returns its length.
uint32_t AsciiRun(const uint8_t* p, uint32_t n)
{
    uint32_t i = 0;
    while (i < n && p[i] >= 0x20 && p[i] < 0x7F) i++;
    return (i < n && p[i] == 0) ? i : 0;
}

// UTF-16 text of plain ASCII characters at p (bounded by n bytes), ended by a 0000 inside the bound.
// Returns its length in characters.
uint32_t Utf16Run(const uint8_t* p, uint32_t n)
{
    uint32_t i = 0;
    while ((i + 1) * 2 <= n && p[i * 2] >= 0x20 && p[i * 2] < 0x7F && p[i * 2 + 1] == 0) i++;
    return ((i + 1) * 2 <= n && p[i * 2] == 0 && p[i * 2 + 1] == 0) ? i : 0;
}

// Bytes a text field takes: the text and its terminator, plus the zero padding after it
// (char name[24] holding "Hero" is one field, not a string and four zero ints). Stops on a
// 4-byte boundary before the next non-zero byte.
uint32_t TextBytes(const uint8_t* p, uint32_t used, uint32_t limit)
{
    uint32_t len = used;
    while (len < limit && len < 256 && p[len] == 0) len++;
    if (len < limit) len &= ~3u;
    return std::min(std::max(len, (used + 3) & ~3u), limit);
}

std::string Sanitize(const std::string& s, const char* fallback)
{
    std::string out;
    for (char c : s)
        out += (isalnum((unsigned char)c) || c == '_') ? c : '_';
    if (out.empty() || isdigit((unsigned char)out[0])) out = fallback + out;
    return out;
}
} // namespace

const char* FieldKindName(FieldKind k) { return kNames[(int)k]; }

const char* FieldKindCType(FieldKind k)
{
    switch (k)
    {
    case FieldKind::Hex8: case FieldKind::UInt8: return "uint8_t";
    case FieldKind::Hex16: case FieldKind::UInt16: return "uint16_t";
    case FieldKind::Hex32: case FieldKind::UInt32: return "uint32_t";
    case FieldKind::Hex64: case FieldKind::UInt64: return "uint64_t";
    case FieldKind::Int8: return "int8_t";
    case FieldKind::Int16: return "int16_t";
    case FieldKind::Int32: return "int32_t";
    case FieldKind::Int64: return "int64_t";
    case FieldKind::Float: return "float";
    case FieldKind::Double: return "double";
    case FieldKind::Pointer: return "uintptr_t";
    case FieldKind::Ascii: return "char";
    case FieldKind::Utf16: return "wchar_t";
    default: return "uint8_t";
    }
}

uint32_t FieldSize(FieldKind k, uint32_t len, bool is64)
{
    switch (k)
    {
    case FieldKind::Hex8: case FieldKind::Int8: case FieldKind::UInt8: return 1;
    case FieldKind::Hex16: case FieldKind::Int16: case FieldKind::UInt16: return 2;
    case FieldKind::Hex32: case FieldKind::Int32: case FieldKind::UInt32: case FieldKind::Float: return 4;
    case FieldKind::Hex64: case FieldKind::Int64: case FieldKind::UInt64: case FieldKind::Double: return 8;
    case FieldKind::Pointer: return is64 ? 8 : 4;
    case FieldKind::Ascii: return std::max<uint32_t>(1, len);
    case FieldKind::Utf16: return std::max<uint32_t>(1, len) * 2;
    default: return 1;
    }
}

std::vector<StructField> GuessLayout(const Process& proc, uint64_t base, const uint8_t* mem, uint32_t size,
                                     const std::vector<StructField>& keep)
{
    (void)base;
    const bool is64 = proc.Is64();
    const uint32_t ps = is64 ? 8 : 4;
    PtrCheck validPtr{ proc, {} };

    // Hand-typed fields stay; guesses fill the gaps between them.
    std::vector<StructField> user;
    for (const auto& f : keep)
        if (f.user && f.offset < size) user.push_back(f);
    std::sort(user.begin(), user.end(), [](const StructField& a, const StructField& b) { return a.offset < b.offset; });

    std::vector<StructField> out;
    uint32_t o = 0;
    size_t ui = 0;
    while (o < size)
    {
        if (ui < user.size() && user[ui].offset == o)
        {
            out.push_back(user[ui]);
            o += FieldSize(user[ui].kind, user[ui].len, is64);
            ui++;
            continue;
        }
        if (ui < user.size() && user[ui].offset < o) { ui++; continue; } // overlapped by an earlier field
        const uint32_t limit = (ui < user.size() ? user[ui].offset : size) - o; // room before the next user field
        const uint8_t* p = mem + o;
        StructField f;
        f.offset = o;
        auto take = [&](FieldKind k, uint32_t len = 0) { f.kind = k; f.len = len; };

        if (o % ps == 0 && limit >= ps)
        {
            uint64_t v = 0;
            memcpy(&v, p, ps);
            uint32_t run = AsciiRun(p, std::min<uint32_t>(limit, 64));
            uint32_t wrun = Utf16Run(p, std::min<uint32_t>(limit, 128));
            if (v && validPtr(v)) take(FieldKind::Pointer);
            else if (run >= 4) take(FieldKind::Ascii, TextBytes(p, run + 1, limit));
            else if (wrun >= 3) take(FieldKind::Utf16, TextBytes(p, (wrun + 1) * 2, limit) / 2);
            else if (is64 && PlausibleDouble(v))
            {
                // Two 4-byte fields can pass for a double (int 100 + float 5.5 reads as 4096.0).
                int32_t loI;
                float loF, hiF;
                double d;
                memcpy(&loI, p, 4);
                memcpy(&loF, p, 4);
                memcpy(&hiF, p + 4, 4);
                memcpy(&d, p, 8);
                bool smallInt = loI != 0 && loI > -0x100000 && loI < 0x100000;
                bool isDouble;
                if (loI == 0) isDouble = IsRound(d) && !IsRound(hiF); // 1234.5 vs 4.6028... -> double
                else isDouble = !smallInt && !PlausibleFloat(loF);
                if (isDouble) take(FieldKind::Double);
            }
        }
        if (o % 4 == 0 && limit >= 4 && f.kind == FieldKind::Hex8 && f.len == 0)
        {
            int32_t i;
            float fl;
            memcpy(&i, p, 4);
            memcpy(&fl, p, 4);
            uint32_t run = AsciiRun(p, std::min<uint32_t>(limit, 64));
            uint32_t wrun = Utf16Run(p, std::min<uint32_t>(limit, 128));
            if (run >= 4) take(FieldKind::Ascii, TextBytes(p, run + 1, limit));
            else if (wrun >= 3) take(FieldKind::Utf16, TextBytes(p, (wrun + 1) * 2, limit) / 2);
            else if (i == 0 || (i > -0x100000 && i < 0x100000)) take(FieldKind::Int32);
            else if (PlausibleFloat(fl)) take(FieldKind::Float);
            else take(FieldKind::Hex32);
        }
        if (f.kind == FieldKind::Hex8 && f.len == 0 && o % 2 == 0 && limit >= 2 && o % 4 != 0)
            take(FieldKind::Hex16);
        uint32_t sz = FieldSize(f.kind, f.len, is64);
        if (sz > limit) { f.kind = FieldKind::Hex8; f.len = 0; sz = 1; }
        out.push_back(f);
        o += sz;
    }
    return out;
}

std::string RttiClassName(const Process& proc, uint64_t obj)
{
    const bool is64 = proc.Is64();
    uint64_t vtable = 0, col = 0;
    if (!proc.ReadPointer(obj, vtable) || !vtable) return {};
    if (!proc.ReadPointer(vtable - (is64 ? 8 : 4), col) || !col) return {};
    struct Col { uint32_t signature, offset, cdOffset, typeDesc, classDesc, self; } c{};
    if (!proc.ReadExact(col, &c, is64 ? sizeof(Col) : 20)) return {};
    uint64_t td;
    if (is64)
    {
        if (c.signature != 1) return {};
        td = (col - c.self) + c.typeDesc; // RVAs relative to the image base
    }
    else
    {
        if (c.signature != 0) return {};
        td = c.typeDesc; // absolute on x86
    }
    char raw[128] = {};
    if (!proc.ReadExact(td + (is64 ? 16 : 8), raw, sizeof(raw) - 1)) return {};
    std::string n = raw;
    if (n.rfind(".?AV", 0) != 0 && n.rfind(".?AU", 0) != 0) return {};
    n = n.substr(4);
    size_t end = n.find("@@");
    if (end == std::string::npos) return {};
    n = n.substr(0, end);
    // "Inner@Outer@ns" -> "ns::Outer::Inner"
    std::vector<std::string> parts;
    std::stringstream ss(n);
    std::string part;
    while (std::getline(ss, part, '@')) if (!part.empty()) parts.push_back(part);
    std::string out;
    for (auto it = parts.rbegin(); it != parts.rend(); ++it) out += (out.empty() ? "" : "::") + *it;
    return out;
}

std::string FormatField(const Process& proc, const StructField& f, const uint8_t* p, bool is64)
{
    char buf[256];
    switch (f.kind)
    {
    case FieldKind::Hex8: snprintf(buf, sizeof(buf), "%02X", p[0]); break;
    case FieldKind::Hex16: { uint16_t v; memcpy(&v, p, 2); snprintf(buf, sizeof(buf), "%04X", v); break; }
    case FieldKind::Hex32: { uint32_t v; memcpy(&v, p, 4); snprintf(buf, sizeof(buf), "%08X", v); break; }
    case FieldKind::Hex64: { uint64_t v; memcpy(&v, p, 8); snprintf(buf, sizeof(buf), "%016llX", (unsigned long long)v); break; }
    case FieldKind::Int8: snprintf(buf, sizeof(buf), "%d", (int)(int8_t)p[0]); break;
    case FieldKind::UInt8: snprintf(buf, sizeof(buf), "%u", (unsigned)p[0]); break;
    case FieldKind::Int16: { int16_t v; memcpy(&v, p, 2); snprintf(buf, sizeof(buf), "%d", (int)v); break; }
    case FieldKind::UInt16: { uint16_t v; memcpy(&v, p, 2); snprintf(buf, sizeof(buf), "%u", (unsigned)v); break; }
    case FieldKind::Int32: { int32_t v; memcpy(&v, p, 4); snprintf(buf, sizeof(buf), "%d", v); break; }
    case FieldKind::UInt32: { uint32_t v; memcpy(&v, p, 4); snprintf(buf, sizeof(buf), "%u", v); break; }
    case FieldKind::Int64: { int64_t v; memcpy(&v, p, 8); snprintf(buf, sizeof(buf), "%lld", (long long)v); break; }
    case FieldKind::UInt64: { uint64_t v; memcpy(&v, p, 8); snprintf(buf, sizeof(buf), "%llu", (unsigned long long)v); break; }
    case FieldKind::Float: { float v; memcpy(&v, p, 4); snprintf(buf, sizeof(buf), "%.6g", v); break; }
    case FieldKind::Double: { double v; memcpy(&v, p, 8); snprintf(buf, sizeof(buf), "%.10g", v); break; }
    case FieldKind::Pointer:
    {
        uint64_t v = 0;
        memcpy(&v, p, is64 ? 8 : 4);
        if (!v) return "null";
        std::string sym = proc.Symbolize(v);
        std::string hex = ToHex(v, is64 ? 12 : 8);
        return sym == ToHex(v, is64 ? 16 : 8) || sym.empty() ? hex : hex + "  " + sym;
    }
    case FieldKind::Ascii:
    {
        std::string s;
        for (uint32_t i = 0; i < f.len && p[i]; i++) s += (p[i] >= 0x20 && p[i] < 0x7F) ? (char)p[i] : '.';
        return "\"" + s + "\"";
    }
    case FieldKind::Utf16:
    {
        std::string s;
        for (uint32_t i = 0; i < f.len; i++)
        {
            uint16_t c;
            memcpy(&c, p + i * 2, 2);
            if (!c) break;
            s += (c >= 0x20 && c < 0x7F) ? (char)c : '.';
        }
        return "L\"" + s + "\"";
    }
    default: return "?";
    }
    return buf;
}

std::string ExportStruct(const StructDef& s, bool is64)
{
    const std::string name = Sanitize(s.name, "S_");
    std::string out = "#pragma pack(push, 1)\nstruct " + name + " {\n";
    char line[256];
    size_t i = 0;
    while (i < s.fields.size())
    {
        const StructField& f = s.fields[i];
        // Runs of unnamed hex bytes collapse into one padding array.
        if (f.name.empty() && f.kind == FieldKind::Hex8)
        {
            size_t j = i;
            while (j < s.fields.size() && s.fields[j].name.empty() && s.fields[j].kind == FieldKind::Hex8) j++;
            uint32_t n = (uint32_t)(j - i);
            snprintf(line, sizeof(line), "    /*0x%03X*/ uint8_t _pad_%03X[%u];\n", f.offset, f.offset, n);
            out += line;
            i = j;
            continue;
        }
        char fname[64];
        if (f.name.empty()) snprintf(fname, sizeof(fname), "field_%03X", f.offset);
        std::string nm = f.name.empty() ? fname : Sanitize(f.name, "f_");
        if (f.kind == FieldKind::Ascii || f.kind == FieldKind::Utf16)
            snprintf(line, sizeof(line), "    /*0x%03X*/ %s %s[%u];\n", f.offset, FieldKindCType(f.kind), nm.c_str(), std::max<uint32_t>(1, f.len));
        else
            snprintf(line, sizeof(line), "    /*0x%03X*/ %s %s;\n", f.offset, f.kind == FieldKind::Pointer && !is64 ? "uint32_t" : FieldKindCType(f.kind), nm.c_str());
        out += line;
        i++;
    }
    snprintf(line, sizeof(line), "};\n#pragma pack(pop)\nstatic_assert(sizeof(%s) == 0x%X, \"%s layout\");\n", name.c_str(), s.size, name.c_str());
    out += line;
    return out;
}

FieldCompare CompareField(const std::vector<const uint8_t*>& values, const std::vector<uint8_t>& groups, uint32_t size)
{
    FieldCompare r;
    const uint8_t* first = nullptr;
    const uint8_t* firstOf[2] = {};
    bool groupSame[2] = { true, true };
    for (size_t i = 0; i < values.size(); i++)
    {
        const uint8_t* v = values[i];
        if (!v) continue;
        if (!first) first = v;
        else if (memcmp(v, first, size)) r.allSame = false;
        const int g = i < groups.size() && groups[i] ? 1 : 0;
        if (!firstOf[g]) firstOf[g] = v;
        else if (memcmp(v, firstOf[g], size)) groupSame[g] = false;
    }
    r.splitsGroups = firstOf[0] && firstOf[1] && groupSame[0] && groupSame[1] && memcmp(firstOf[0], firstOf[1], size) != 0;
    return r;
}

bool FieldShown(StructFilter filter, const FieldCompare& c)
{
    switch (filter)
    {
    case StructFilter::Differ: return !c.allSame;
    case StructFilter::SplitGroups: return c.splitsGroups;
    case StructFilter::Same: return c.allSame;
    default: return true;
    }
}

void SaveStructs(const std::vector<StructDef>& defs, const wchar_t* path)
{
    std::ofstream f(path, std::ios::trunc);
    if (!f) return;
    f << "# x90 structures\n";
    for (const auto& d : defs)
    {
        f << "struct " << std::hex << d.size << std::dec << " " << d.name << "\n";
        for (size_t i = 0; i < d.instances.size(); i++)
            f << (i < d.groups.size() && d.groups[i] ? "addrb " : "addr ") << d.instances[i] << "\n";
        for (const auto& fl : d.fields)
            if (fl.user || !fl.name.empty())
                f << "field " << std::hex << fl.offset << std::dec << " " << FieldKindName(fl.kind) << " " << fl.len << " "
                  << (fl.user ? 1 : 0) << " " << fl.name << "\n";
        f << "end\n";
    }
}

std::vector<StructDef> LoadStructs(const wchar_t* path)
{
    std::vector<StructDef> out;
    std::ifstream f(path);
    std::string line;
    StructDef* cur = nullptr;
    int id = 1;
    while (std::getline(f, line))
    {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        std::istringstream ss(line);
        std::string tag;
        ss >> tag;
        if (tag == "struct")
        {
            out.push_back(StructDef{});
            cur = &out.back();
            cur->id = id++;
            cur->instances.clear();
            cur->groups.clear();
            ss >> std::hex >> cur->size >> std::dec;
            std::getline(ss >> std::ws, cur->name);
            if (cur->size == 0 || cur->size > 0x10000) cur->size = 0x100;
        }
        else if ((tag == "addr" || tag == "addrb") && cur) // addrb: an instance in compare group B
        {
            std::string a;
            std::getline(ss >> std::ws, a);
            if (cur->instances.size() < kMaxStructInstances)
            {
                cur->instances.push_back(a);
                cur->groups.push_back(tag == "addrb" ? 1 : 0);
            }
        }
        else if (tag == "field" && cur)
        {
            StructField fl;
            std::string kind;
            int user = 0;
            ss >> std::hex >> fl.offset >> std::dec >> kind >> fl.len >> user;
            std::getline(ss >> std::ws, fl.name);
            for (int k = 0; k < (int)FieldKind::Count; k++)
                if (kind == kNames[k]) fl.kind = (FieldKind)k;
            fl.user = user != 0;
            cur->fields.push_back(fl);
        }
        else if (tag == "end" && cur)
        {
            if (cur->instances.empty()) { cur->instances.push_back(""); cur->groups.push_back(0); }
            cur = nullptr;
        }
    }
    return out;
}
