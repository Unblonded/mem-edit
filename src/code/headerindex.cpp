// A light C / C++ declaration scanner for editor completion. See headerindex.h.
//
// It doesn't preprocess: comments are dropped, #define and #include are read, every other directive is
// ignored (so both sides of an #if count). Declarations are found by shape: `type name(...)` is a
// function, `struct X { ... }` a type with members, `typedef ... X;` an alias, enum bodies constants.
#include "code/headerindex.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <cctype>
#include <fstream>
#include <functional>
#include <mutex>
#include <sstream>
#include <thread>
#include <unordered_set>

namespace HeaderIndex
{
namespace
{
constexpr int kMaxFiles = 6000;
constexpr size_t kMaxBytes = 96u << 20;
constexpr size_t kMaxDetail = 96;

bool IsIdStart(char c) { return isalpha((unsigned char)c) || c == '_'; }
bool IsId(char c) { return isalnum((unsigned char)c) || c == '_'; }

std::string Lower(std::string s)
{
    for (char& c : s) c = (char)tolower((unsigned char)c);
    return s;
}

std::string Trim(const std::string& s)
{
    size_t a = 0, b = s.size();
    while (a < b && isspace((unsigned char)s[a])) a++;
    while (b > a && isspace((unsigned char)s[b - 1])) b--;
    return s.substr(a, b - a);
}

std::string Shorten(std::string s, size_t max = kMaxDetail)
{
    if (s.size() > max) s = s.substr(0, max - 3) + "...";
    return s;
}

const std::unordered_set<std::string>& Keywords()
{
    static const std::unordered_set<std::string> k = {
        "if", "else", "while", "for", "do", "switch", "case", "default", "return", "break", "continue", "goto",
        "sizeof", "alignof", "decltype", "static_assert", "catch", "try", "throw", "new", "delete", "typeid",
        "noexcept", "operator", "template", "typename", "using", "namespace", "struct", "class", "union", "enum",
        "typedef", "const", "volatile", "public", "private", "protected", "friend", "virtual", "static", "extern",
        "inline", "explicit", "constexpr", "unsigned", "signed", "auto", "register", "mutable", "co_return",
    };
    return k;
}
bool Kw(const std::string& s) { return Keywords().count(s) != 0; }

// ------------------------------------------------------------------------------------- lexing

struct Tok
{
    char t;          // 'i' identifier, 'p' punctuation, 's' string / char, 'n' number, 'B' a closed { } block
    std::string v;   // for 'B': the struct / enum name it closed ("" for other blocks)
    int line = 0;    // 1-based
};

struct DirLine
{
    int line;
    std::string text;
};

// ------------------------------------------------------------------------------------- #if
//
// Each file is read on its own, so a condition can only be decided from what x90's builds always have
// (x64, Unicode, C++20, MSVC) and the file's own #defines. A branch is dropped only when its condition
// is known to be false; one that depends on anything else keeps every branch.

struct Val
{
    bool known = false;
    long long v = 0;
};

struct Conditions
{
    std::unordered_map<std::string, Val> defs; // defined (value known or not)
    std::unordered_set<std::string> undef;     // known not to be defined

    Conditions()
    {
        for (const auto& d : std::initializer_list<std::pair<const char*, long long>>{
                 { "_WIN32", 1 }, { "_WIN64", 1 }, { "_M_X64", 100 }, { "_M_AMD64", 100 }, { "_MSC_VER", 1940 },
                 { "__cplusplus", 202002 }, { "_MSVC_LANG", 202002 }, { "UNICODE", 1 }, { "_UNICODE", 1 }, { "_MT", 1 },
                 { "_CPPUNWIND", 1 }, { "_NATIVE_WCHAR_T_DEFINED", 1 }, { "_WCHAR_T_DEFINED", 1 }, { "_INTEGRAL_MAX_BITS", 64 },
                 { "_CPPRTTI", 1 } })
            defs[d.first] = { true, d.second };
        for (const char* u : { "_M_IX86", "_M_ARM", "_M_ARM64", "_M_ARM64EC", "_M_IA64", "_MAC", "_M_PPC", "_M_MRX000", "_M_ALPHA",
                               "_M_HYBRID", "_M_CEE", "_M_CEE_PURE", "_MANAGED", "__cplusplus_cli", "_KERNEL_MODE", "_DEBUG", "_DLL",
                               "__INTELLISENSE__", "__clang__", "__GNUC__", "__MINGW32__", "__CYGWIN__", "__midl", "MIDL_PASS",
                               "RC_INVOKED", "_CHAR_UNSIGNED", "__STDC__", "NONAMELESSUNION", "_68K_", "_MPPC_", "SORTPP_PASS",
                               "__cplusplus_winrt", "_M_ARM64EC_OR_ARM64", "_PREFAST_", "_USE_32BIT_TIME_T" })
            undef.insert(u);
    }

    // Tri-state evaluation of a directive's expression.
    struct Eval
    {
        const Conditions& c;
        std::vector<std::string> t;
        size_t k = 0;
        bool bad = false;

        const std::string& Peek() const { static const std::string e; return k < t.size() ? t[k] : e; }
        bool Take(const char* s) { if (Peek() == s) { k++; return true; } return false; }

        Val Primary()
        {
            if (k >= t.size()) { bad = true; return {}; }
            const std::string s = t[k++];
            if (s == "(") { Val v = Or(); if (!Take(")")) bad = true; return v; }
            if (s == "!") { Val v = Primary(); return v.known ? Val{ true, !v.v } : Val{}; }
            if (s == "-") { Val v = Primary(); return v.known ? Val{ true, -v.v } : Val{}; }
            if (s == "~") { Val v = Primary(); return v.known ? Val{ true, ~v.v } : Val{}; }
            if (s == "defined")
            {
                const bool paren = Take("(");
                const std::string name = k < t.size() ? t[k++] : "";
                if (paren && !Take(")")) bad = true;
                if (c.defs.count(name)) return { true, 1 };
                if (c.undef.count(name)) return { true, 0 };
                return {};
            }
            if (isdigit((unsigned char)s[0]))
            {
                std::string num = s;
                while (!num.empty() && (num.back() == 'L' || num.back() == 'l' || num.back() == 'U' || num.back() == 'u')) num.pop_back();
                char* e = nullptr;
                const long long v = strtoll(num.c_str(), &e, 0);
                if (e && *e) return {};
                return { true, v };
            }
            if (IsIdStart(s[0]))
            {
                if (Peek() == "(") // a function-like macro: can't tell
                {
                    int d = 0;
                    for (; k < t.size(); k++)
                    {
                        if (t[k] == "(") d++;
                        else if (t[k] == ")" && --d == 0) { k++; break; }
                    }
                    return {};
                }
                auto it = c.defs.find(s);
                if (it != c.defs.end()) return it->second;
                if (c.undef.count(s)) return { true, 0 };
                return {};
            }
            bad = true;
            return {};
        }
        template <class F> Val Binary(Val (Eval::*next)(), std::initializer_list<const char*> ops, F apply)
        {
            Val a = (this->*next)();
            for (;;)
            {
                const char* op = nullptr;
                for (const char* o : ops)
                    if (Peek() == o) op = o;
                if (!op) return a;
                k++;
                Val b = (this->*next)();
                a = a.known && b.known ? Val{ true, apply(op, a.v, b.v) } : Val{};
            }
        }
        Val Mul()
        {
            return Binary(&Eval::Primary, { "*", "/", "%" }, [](const char* o, long long a, long long b) {
                return *o == '*' ? a * b : b == 0 ? 0 : *o == '/' ? a / b : a % b;
            });
        }
        Val Add() { return Binary(&Eval::Mul, { "+", "-" }, [](const char* o, long long a, long long b) { return *o == '+' ? a + b : a - b; }); }
        Val Shift() { return Binary(&Eval::Add, { "<<", ">>" }, [](const char* o, long long a, long long b) { return *o == '<' ? a << (b & 63) : a >> (b & 63); }); }
        Val Rel()
        {
            return Binary(&Eval::Shift, { "<", ">", "<=", ">=" }, [](const char* o, long long a, long long b) -> long long {
                const std::string s = o;
                return s == "<" ? a < b : s == ">" ? a > b : s == "<=" ? a <= b : a >= b;
            });
        }
        Val Eq() { return Binary(&Eval::Rel, { "==", "!=" }, [](const char* o, long long a, long long b) -> long long { return *o == '=' ? a == b : a != b; }); }
        Val BitAnd() { return Binary(&Eval::Eq, { "&" }, [](const char*, long long a, long long b) { return a & b; }); }
        Val BitXor() { return Binary(&Eval::BitAnd, { "^" }, [](const char*, long long a, long long b) { return a ^ b; }); }
        Val BitOr() { return Binary(&Eval::BitXor, { "|" }, [](const char*, long long a, long long b) { return a | b; }); }
        Val And()
        {
            Val a = BitOr();
            while (Take("&&"))
            {
                Val b = BitOr();
                if ((a.known && !a.v) || (b.known && !b.v)) a = { true, 0 };
                else a = a.known && b.known ? Val{ true, 1 } : Val{};
            }
            return a;
        }
        Val Or()
        {
            Val a = And();
            while (Take("||"))
            {
                Val b = And();
                if ((a.known && a.v) || (b.known && b.v)) a = { true, 1 };
                else a = a.known && b.known ? Val{ true, 0 } : Val{};
            }
            return a;
        }
    };

    Val Evaluate(const std::string& expr) const
    {
        Eval e{ *this };
        for (size_t i = 0; i < expr.size();)
        {
            const char ch = expr[i];
            if (isspace((unsigned char)ch)) { i++; continue; }
            size_t j = i + 1;
            if (IsIdStart(ch)) while (j < expr.size() && IsId(expr[j])) j++;
            else if (isdigit((unsigned char)ch)) while (j < expr.size() && (IsId(expr[j]))) j++;
            else if (j < expr.size())
            {
                const std::string two = expr.substr(i, 2);
                if (two == "&&" || two == "||" || two == "==" || two == "!=" || two == "<=" || two == ">=" || two == "<<" || two == ">>") j++;
            }
            e.t.push_back(expr.substr(i, j - i));
            i = j;
        }
        if (e.t.empty()) return {};
        const Val v = e.Or();
        if (e.bad || e.k != e.t.size()) return {};
        return v;
    }
};

// Drops comments and joins continued lines; directives go to `directives`, the rest to `code`. Newlines
// are kept, so a line of `code` is the same line of the source. Branches of an #if that are known not
// to be compiled (see Conditions) are left out.
void Clean(const std::string& in, std::string& code, std::vector<DirLine>& directives)
{
    code.reserve(in.size());
    const size_t n = in.size();
    size_t i = 0;
    int line = 1, pendingNl = 0;
    bool lineStart = true;
    auto continuation = [&](size_t at) { // "\\\n" or "\\\r\n" at `at`: its length, else 0
        if (in[at] != '\\' || at + 1 >= n) return 0;
        if (in[at + 1] == '\n') return 2;
        if (in[at + 1] == '\r' && at + 2 < n && in[at + 2] == '\n') return 3;
        return 0;
    };

    Conditions cond;
    struct Frame
    {
        int state;      // 1 compiled, 0 not, 2 can't tell (kept)
        int taken;      // an earlier branch was: 0 no, 1 yes, 2 maybe
        bool parent;    // the enclosing branch is kept
        std::string guard; // #ifndef X waiting to see whether the next line is #define X (an include guard)
    };
    std::vector<Frame> stack;
    auto active = [&] {
        for (const Frame& f : stack)
            if (f.state == 0) return false;
        return true;
    };
    auto uncertain = [&] {
        for (const Frame& f : stack)
            if (f.state == 2) return true;
        return false;
    };
    auto onDirective = [&](const std::string& d) -> bool { // false: drop the directive (inside a dead branch)
        size_t p = d.find('#') + 1;
        while (p < d.size() && isspace((unsigned char)d[p])) p++;
        size_t q = p;
        while (q < d.size() && IsId(d[q])) q++;
        const std::string word = d.substr(p, q - p), rest = Trim(d.substr(q));
        std::string guard;
        if (!stack.empty()) std::swap(guard, stack.back().guard);
        auto open = [&](Val v) {
            const bool parent = active();
            Frame f{ 0, 0, parent, "" };
            if (parent)
            {
                f.state = !v.known ? 2 : v.v ? 1 : 0;
                f.taken = !v.known ? 2 : v.v ? 1 : 0;
            }
            stack.push_back(f);
        };
        auto firstIdent = [&] {
            size_t a = 0;
            while (a < rest.size() && IsId(rest[a])) a++;
            return rest.substr(0, a);
        };
        if (word == "if") { open(cond.Evaluate(rest)); return false; }
        if (word == "ifdef" || word == "ifndef")
        {
            const std::string name = firstIdent();
            Val v;
            if (cond.defs.count(name)) v = { true, 1 };
            else if (cond.undef.count(name)) v = { true, 0 };
            if (v.known && word == "ifndef") v.v = !v.v;
            open(v);
            if (!v.known && word == "ifndef") stack.back().guard = name;
            return false;
        }
        if (word == "elif" || word == "else")
        {
            if (stack.empty()) return false;
            Frame& f = stack.back();
            if (!f.parent || f.taken == 1) { f.state = 0; return false; }
            Val v = word == "else" ? Val{ true, 1 } : cond.Evaluate(rest);
            if (v.known && !v.v) f.state = 0;
            else if (v.known) { f.state = f.taken == 0 ? 1 : 2; f.taken = 1; }
            else { f.state = 2; f.taken = 2; }
            return false;
        }
        if (word == "endif") { if (!stack.empty()) stack.pop_back(); return false; }
        if (!active()) return false;
        if (word == "define")
        {
            const std::string name = firstIdent();
            if (!guard.empty() && name == guard && Trim(rest.substr(name.size())).empty())
            {
                stack.back().state = 1; // #ifndef X / #define X: an include guard, the file is read
                stack.back().taken = 1;
            }
            if (name.empty()) return true;
            const bool fn = name.size() < rest.size() && rest[name.size()] == '(';
            if (uncertain()) { cond.defs.erase(name); cond.undef.erase(name); return true; }
            cond.undef.erase(name);
            Val v;
            if (!fn)
            {
                std::string value = Trim(rest.substr(name.size()));
                while (value.size() >= 2 && value.front() == '(' && value.back() == ')') value = Trim(value.substr(1, value.size() - 2));
                if (!value.empty()) v = cond.Evaluate(value);
                if (!v.known && value.empty()) v = { false, 0 };
            }
            cond.defs[name] = v;
            return true;
        }
        if (word == "undef")
        {
            const std::string name = firstIdent();
            cond.defs.erase(name);
            if (uncertain()) cond.undef.erase(name);
            else cond.undef.insert(name);
            return true;
        }
        return true;
    };

    while (i < n)
    {
        const char c = in[i];
        if (int k = continuation(i)) { i += k; pendingNl++; line++; continue; }
        if (c == '/' && i + 1 < n && in[i + 1] == '/')
        {
            while (i < n && in[i] != '\n')
            {
                if (int k = continuation(i)) { i += k; pendingNl++; line++; }
                else i++;
            }
            continue;
        }
        if (c == '/' && i + 1 < n && in[i + 1] == '*')
        {
            const size_t e = in.find("*/", i + 2);
            const size_t end = e == std::string::npos ? n : e + 2;
            for (size_t k = i; k < end; k++)
                if (in[k] == '\n') { pendingNl++; line++; }
            i = end;
            code += ' ';
            continue;
        }
        if (c == '"' || c == '\'')
        {
            size_t j = i + 1;
            while (j < n && in[j] != c && in[j] != '\n') j += in[j] == '\\' ? 2 : 1;
            j = std::min(j + 1, n);
            if (active()) code.append(in, i, j - i);
            i = j;
            lineStart = false;
            continue;
        }
        if (lineStart && c == '#')
        {
            const int at = line;
            std::string d;
            while (i < n && in[i] != '\n')
            {
                if (int k = continuation(i)) { i += k; d += ' '; pendingNl++; line++; continue; }
                if (in[i] == '/' && i + 1 < n && in[i + 1] == '/') { while (i < n && in[i] != '\n') i++; break; }
                if (in[i] == '/' && i + 1 < n && in[i + 1] == '*')
                {
                    const size_t e = in.find("*/", i + 2);
                    const size_t end = e == std::string::npos ? n : e + 2;
                    for (size_t k = i; k < end; k++)
                        if (in[k] == '\n') { pendingNl++; line++; }
                    i = end;
                    d += ' ';
                    continue;
                }
                d += in[i++];
            }
            if (onDirective(d)) directives.push_back({ at, d });
            continue; // the newline is copied below
        }
        if (c == '\n')
        {
            lineStart = true;
            line++;
            code.append((size_t)pendingNl + 1, '\n');
            pendingNl = 0;
            i++;
            continue;
        }
        if (!isspace((unsigned char)c)) lineStart = false;
        if (active()) code += c;
        i++;
    }
}

void Lex(const std::string& s, std::vector<Tok>& out)
{
    const size_t n = s.size();
    size_t i = 0;
    int line = 1;
    auto push = [&](char t, std::string v) { out.push_back({ t, std::move(v), line }); };
    while (i < n)
    {
        const char c = s[i];
        if (c == '\n') { line++; i++; continue; }
        if (isspace((unsigned char)c)) { i++; continue; }
        if (IsIdStart(c))
        {
            size_t j = i + 1;
            while (j < n && IsId(s[j])) j++;
            if (j < n && (s[j] == '"' || s[j] == '\'') && j - i <= 2) { i = j; continue; } // L"..", u8".."
            const std::string w = s.substr(i, j - i);
            i = j;
            // The macros the MSVC headers open and close their scopes with.
            if (w == "_STD_BEGIN") { push('i', "namespace"); push('i', "std"); push('p', "{"); continue; }
            if (w == "_STDEXT_BEGIN") { push('i', "namespace"); push('i', "stdext"); push('p', "{"); continue; }
            if (w == "_EXTERN_C" || w == "_EXTERN_C_UNLESS_PURE" || w == "_CRT_BEGIN_C_HEADER" || w == "EXTERN_C_START")
            {
                push('i', "extern");
                push('s', "\"C\"");
                push('p', "{");
                continue;
            }
            if (w == "_STD_END" || w == "_STDEXT_END" || w == "_END_EXTERN_C" || w == "_END_EXTERN_C_UNLESS_PURE" ||
                w == "_CRT_END_C_HEADER" || w == "EXTERN_C_END")
            {
                push('p', "}");
                continue;
            }
            push('i', w);
            continue;
        }
        if (isdigit((unsigned char)c))
        {
            size_t j = i + 1;
            while (j < n && (IsId(s[j]) || s[j] == '.' || (s[j] == '\'' && j + 1 < n && IsId(s[j + 1])))) j++;
            push('n', s.substr(i, j - i));
            i = j;
            continue;
        }
        if (c == '"' || c == '\'')
        {
            size_t j = i + 1;
            while (j < n && s[j] != c && s[j] != '\n') j += s[j] == '\\' ? 2 : 1;
            j = std::min(j + 1, n);
            push('s', s.substr(i, j - i));
            i = j;
            continue;
        }
        if (c == ':' && i + 1 < n && s[i + 1] == ':') { push('p', "::"); i += 2; continue; }
        if (c == '-' && i + 1 < n && s[i + 1] == '>') { push('p', "->"); i += 2; continue; }
        push('p', std::string(1, c));
        i++;
    }
}

bool Is(const Tok& t, const char* v) { return t.v == v && t.t != 's'; }

// Without the noise that only gets in the way: SAL (_In_, _Out_writes_(n)), __declspec(...), [[...]].
std::vector<Tok> Filter(const std::vector<Tok>& s)
{
    std::vector<Tok> o;
    o.reserve(s.size());
    for (size_t k = 0; k < s.size(); k++)
    {
        const Tok& x = s[k];
        if (x.t == 'i')
        {
            const std::string& v = x.v;
            const bool sal = v.size() > 2 && v.front() == '_' && v.back() == '_' && v != "__";
            const bool attr = v == "__declspec" || v == "__attribute__" || v == "alignas" || v == "DECLSPEC_ALIGN" ||
                              v == "__pragma" || v == "_Pragma" || v == "DECLSPEC_DEPRECATED" || v == "DEPRECATED";
            if (sal || attr)
            {
                if (k + 1 < s.size() && Is(s[k + 1], "("))
                {
                    int d = 0;
                    for (k = k + 1; k < s.size(); k++)
                    {
                        if (Is(s[k], "(")) d++;
                        else if (Is(s[k], ")") && --d == 0) break;
                    }
                }
                continue;
            }
        }
        if (Is(x, "[") && k + 1 < s.size() && Is(s[k + 1], "["))
        {
            int d = 0;
            for (; k < s.size(); k++)
            {
                if (Is(s[k], "[")) d++;
                else if (Is(s[k], "]") && --d == 0) break;
            }
            continue;
        }
        o.push_back(x);
    }
    return o;
}

// Tokens back to readable text: "HWND CreateWindowExW(DWORD dwExStyle, LPCWSTR lpClassName, ...)".
std::string Join(const std::vector<Tok>& t, size_t a, size_t b)
{
    std::string o;
    for (size_t k = a; k < b && k < t.size(); k++)
    {
        const Tok& x = t[k];
        if (x.t == 'B') { o += " {...}"; continue; }
        const std::string& v = x.v;
        if (!o.empty())
        {
            const char last = o.back();
            bool space = true;
            if (v == "," || v == ")" || v == "]" || v == ";" || v == "::" || v == "<" || v == ">" || v == "[") space = false;
            if (last == '(' || last == '[' || last == '<' || last == '~') space = false;
            if (o.size() >= 2 && last == ':' && o[o.size() - 2] == ':') space = false;
            if (v == "(" && (IsId(last) || last == ')' || last == '>')) space = false;
            if ((v == "*" || v == "&") && (IsId(last) || last == '*' || last == '&' || last == '>')) space = false;
            if (last == ',') space = true;
            if (space) o += ' ';
        }
        o += v;
        if (o.size() > 420) break;
    }
    return o;
}

bool CallConv(const std::string& v)
{
    static const std::unordered_set<std::string> k = {
        "WINAPI", "WINAPIV", "APIENTRY", "CALLBACK", "NTAPI", "STDAPICALLTYPE", "STDMETHODCALLTYPE", "PASCAL", "WSAAPI",
        "__stdcall", "__cdecl", "__fastcall", "__vectorcall", "__thiscall", "_stdcall", "_cdecl", "__clrcall", "__CRTDECL",
        "__declspec", "NTSYSAPI", "WINBASEAPI", "WINUSERAPI", "WINADVAPI", "WINGDIAPI", "_ACRTIMP", "_CRTIMP", "IMAGEAPI",
    };
    return k.count(v) != 0;
}

// SAL-free SDK spelling of an anonymous member: struct { ... } DUMMYSTRUCTNAME;  union { ... } DUMMYUNIONNAME2;
bool DummyName(const std::string& v)
{
    return v.rfind("DUMMYSTRUCTNAME", 0) == 0 || v.rfind("DUMMYUNIONNAME", 0) == 0;
}

// The type name a declaration's tokens [a, b) end with: "const struct _POINT*" -> "_POINT", "std::vector<T>" -> "vector".
std::string TypeBefore(const std::vector<Tok>& t, size_t a, size_t b)
{
    for (long k = (long)b - 1; k >= (long)a; k--)
    {
        const Tok& x = t[k];
        if (x.t == 'p')
        {
            if (x.v == "*" || x.v == "&" || x.v == "::") continue;
            if (x.v == ">")
            {
                int d = 0;
                for (; k >= (long)a; k--)
                {
                    if (Is(t[k], ">")) d++;
                    else if (Is(t[k], "<") && --d == 0) break;
                }
                continue;
            }
            return {};
        }
        if (x.t != 'i') return {};
        if (x.v == "const" || x.v == "volatile" || x.v == "struct" || x.v == "class" || x.v == "union" || x.v == "enum" ||
            x.v == "unsigned" || x.v == "signed" || x.v == "typename" || CallConv(x.v))
            continue;
        return x.v;
    }
    return {};
}

// The function a statement declares: index of its name, -1 if none, -2 when an `=` comes first (a variable).
int FunctionName(const std::vector<Tok>& t, size_t from)
{
    int depth = 0, best = -1;
    for (size_t k = from; k < t.size(); k++)
    {
        const Tok& x = t[k];
        if (x.t == 'i' && x.v == "operator") return -1;
        if (x.t != 'p') continue;
        if (x.v == "(")
        {
            if (depth == 0 && k >= from + 2 && t[k - 1].t == 'i' && !Kw(t[k - 1].v))
            {
                const Tok& p = t[k - 2];
                if ((p.t == 'i' && p.v != "return") || p.v == "*" || p.v == "&" || p.v == ">" || p.v == "::")
                    best = (int)k - 1;
            }
            depth++;
        }
        else if (x.v == ")") depth--;
        else if (x.v == "=" && depth == 0) return best >= 0 ? best : -2;
    }
    return best;
}

size_t CloseParen(const std::vector<Tok>& t, size_t open)
{
    int d = 0;
    for (size_t k = open; k < t.size(); k++)
    {
        if (Is(t[k], "(")) d++;
        else if (Is(t[k], ")") && --d == 0) return k;
    }
    return t.size() - 1;
}

// Leading words that don't help in a signature.
size_t SkipStorage(const std::vector<Tok>& t, size_t a, size_t limit)
{
    while (a < limit && t[a].t == 'i')
    {
        const std::string& v = t[a].v;
        bool allCapsApi = v.size() > 3 && v.compare(v.size() - 3, 3, "API") == 0;
        for (char c : v) allCapsApi &= !islower((unsigned char)c);
        if (v == "extern" || v == "static" || v == "inline" || v == "__inline" || v == "__forceinline" || v == "FORCEINLINE" ||
            v == "virtual" || v == "explicit" || v == "constexpr" || v == "friend" || allCapsApi)
            a++;
        else if (v == "extern" || (a + 1 < limit && t[a + 1].t == 's' && v == "extern")) a += 2;
        else break;
        if (a < limit && t[a].t == 's') a++; // extern "C"
    }
    return a;
}

// ------------------------------------------------------------------------------------- the scanner

struct Parser
{
    FileResult& out;
    bool system;
    std::string file;
    int anon = 0;
    int line = 0;                 // first line of the statement being read (for symbols without their own)
    std::vector<std::string> ns;  // namespaces we're in ("std", "chrono")
    std::string scope;            // ns joined with ::

    struct Blk
    {
        char kind;               // 't' file / namespace / extern "C", 's' struct, 'e' enum, 'b' body or initializer
        std::string name;
        std::vector<Tok> saved;  // the statement it opened in, carried on after the closing brace
        bool clearAfter = false; // a function body: nothing carries on after it
        bool scoped = false;     // enum class
        std::vector<Tok> inner;  // enum: the tokens between the braces
        int nsPushed = 0;        // namespace: names it added to `ns`
    };

    bool Reserved(const std::string& n) const
    {
        return system && n.size() > 1 && n[0] == '_' && (n[1] == '_' || isupper((unsigned char)n[1]));
    }

    void Add(Symbol s)
    {
        if (s.name.empty() || Reserved(s.name)) return;
        s.detail = Shorten(s.detail, s.kind == Kind::Function || s.kind == Kind::Method ? 400 : kMaxDetail);
        s.file = file;
        if (!s.line) s.line = line;
        if (s.kind != Kind::Macro) s.scope = scope;
        out.symbols.push_back(std::move(s));
    }

    void AddMember(const std::string& owner, Symbol s)
    {
        if (s.name.empty() || owner.empty() || Reserved(s.name)) return;
        s.detail = Shorten(s.detail, s.kind == Kind::Function || s.kind == Kind::Method ? 400 : kMaxDetail);
        s.file = file;
        if (!s.line) s.line = line;
        out.members[owner].push_back(std::move(s));
    }

    void SetScope()
    {
        scope.clear();
        for (const std::string& n : ns)
            if (!n.empty()) scope += (scope.empty() ? "" : "::") + n;
    }

    // The name after struct / class / union / enum at `kw`: the last plain identifier before `:` or the end.
    std::string TagName(const std::vector<Tok>& t, size_t kw)
    {
        std::string name;
        for (size_t k = kw + 1; k < t.size(); k++)
        {
            if (Is(t[k], ":")) break;
            if (Is(t[k], "("))
            {
                k = CloseParen(t, k);
                continue;
            }
            if (t[k].t == 'i' && !Kw(t[k].v) && t[k].v != "final" && !(k + 1 < t.size() && Is(t[k + 1], "("))) name = t[k].v;
        }
        return name;
    }

    void Function(const std::vector<Tok>& t, size_t from, int f, const std::string& owner)
    {
        const size_t start = SkipStorage(t, from, (size_t)f);
        const size_t close = CloseParen(t, (size_t)f + 1);
        Symbol s;
        s.name = t[f].v;
        s.line = t[f].line;
        s.detail = Join(t, start, close + 1);
        s.type = TypeBefore(t, start, (size_t)f);
        if (owner.empty())
        {
            s.kind = Kind::Function;
            Add(std::move(s));
        }
        else if (s.name != owner)
        {
            s.kind = Kind::Method;
            AddMember(owner, std::move(s));
        }
    }

    size_t SkipTemplate(const std::vector<Tok>& t, size_t s)
    {
        if (s < t.size() && t[s].v == "template" && s + 1 < t.size() && Is(t[s + 1], "<"))
        {
            int d = 0;
            for (size_t k = s + 1; k < t.size(); k++)
            {
                if (Is(t[k], "<")) d++;
                else if (Is(t[k], ">") && --d == 0) return k + 1;
            }
        }
        return s;
    }

    void Typedef(const std::vector<Tok>& t, size_t s)
    {
        // typedef RET (CALLCONV *NAME)(ARGS);
        for (size_t k = s; k + 1 < t.size(); k++)
        {
            if (t[k].t == 'B') break;
            if (!Is(t[k], "(")) continue;
            const size_t close = CloseParen(t, k);
            for (size_t j = k + 1; j < close; j++)
                if (Is(t[j], "*") && j + 1 < close && t[j + 1].t == 'i')
                {
                    Add({ t[close - 1].t == 'i' ? t[close - 1].v : t[j + 1].v, "typedef " + Join(t, s, t.size()), "", "", Kind::Type });
                    return;
                }
            break;
        }
        size_t bpos = 0;
        for (size_t k = s; k < t.size(); k++)
            if (t[k].t == 'B') bpos = k;
        const std::string tag = bpos ? t[bpos].v : "";
        std::string kwWord;
        for (size_t k = s; k < (bpos ? bpos : t.size()); k++)
            if (t[k].v == "struct" || t[k].v == "union" || t[k].v == "enum" || t[k].v == "class") { kwWord = t[k].v; break; }
        int depth = 0;
        size_t firstName = 0;
        for (size_t k = bpos ? bpos + 1 : s; k < t.size(); k++)
        {
            if (Is(t[k], "(") || Is(t[k], "[")) depth++;
            else if (Is(t[k], ")") || Is(t[k], "]")) depth--;
            if (depth || t[k].t != 'i' || Kw(t[k].v)) continue;
            const bool end = k + 1 == t.size() || Is(t[k + 1], ",") || Is(t[k + 1], "[");
            if (!end) continue;
            if (!firstName) firstName = k;
            const std::string target = bpos ? tag : TypeBefore(t, s, firstName);
            Symbol sym;
            sym.name = t[k].v;
            sym.kind = Kind::Type;
            sym.detail = bpos ? "typedef " + kwWord + " {...} " + t[k].v : "typedef " + Join(t, s, k + 1);
            sym.type = target;
            Add(sym);
            if (!target.empty() && target != t[k].v) out.aliases.emplace(t[k].v, target);
        }
    }

    // A statement ending in `;` at file / namespace level.
    void Decl(const std::vector<Tok>& raw)
    {
        const std::vector<Tok> t = Filter(raw);
        if (t.empty()) return;
        line = t[0].line;
        const size_t s = SkipTemplate(t, 0);
        if (s >= t.size()) return;
        const std::string& w = t[s].v;
        if (w == "typedef") { Typedef(t, s + 1); return; }
        if (w == "using")
        {
            if (s + 2 < t.size() && t[s + 1].t == 'i' && Is(t[s + 2], "="))
            {
                const std::string target = TypeBefore(t, s + 3, t.size());
                Add({ t[s + 1].v, Join(t, s, t.size()), target, "", Kind::Type });
                if (!target.empty() && target != t[s + 1].v) out.aliases.emplace(t[s + 1].v, target);
            }
            return;
        }
        if (w == "static_assert" || w == "namespace") return;
        // DECLARE_HANDLE(HWND); and friends declare a type.
        if (t.size() == 4 && t[s].t == 'i' && t[s].v.rfind("DECLARE_HANDLE", 0) == 0 && t[s + 2].t == 'i')
        {
            Add({ t[s + 2].v, "handle type", "", "", Kind::Type });
            return;
        }
        bool hasBlock = false;
        for (const Tok& x : t) hasBlock |= x.t == 'B';
        if (hasBlock) return; // struct X { ... } x;  the type was added when it opened
        const int f = FunctionName(t, s);
        if (f >= 0) { Function(t, s, f, ""); return; }
        if (t.size() - s == 2 && (w == "struct" || w == "class" || w == "union") && t[s + 1].t == 'i')
        {
            Add({ t[s + 1].v, w + " " + t[s + 1].v, "", "", Kind::Type });
            return;
        }
        // A variable: the last name before `=`, `[` or the end.
        int depth = 0;
        size_t name = 0;
        for (size_t k = s; k < t.size(); k++)
        {
            if (Is(t[k], "(") || Is(t[k], "<")) depth++;
            else if (Is(t[k], ")") || Is(t[k], ">")) depth--;
            else if (depth == 0 && (Is(t[k], "=") || Is(t[k], "[") || Is(t[k], ","))) break;
            else if (depth == 0 && t[k].t == 'i' && !Kw(t[k].v)) name = k;
        }
        if (name > s && t[name].t == 'i')
        {
            const size_t start = SkipStorage(t, s, name);
            Add({ t[name].v, Join(t, start, name + 1), TypeBefore(t, start, name), "", Kind::Variable, t[name].line });
        }
    }

    // A statement ending in `;` inside struct `owner`.
    void Member(const std::vector<Tok>& raw, const std::string& owner)
    {
        const std::vector<Tok> t = Filter(raw);
        if (t.empty()) return;
        line = t[0].line;
        const size_t s = SkipTemplate(t, 0);
        if (s >= t.size()) return;
        const std::string& w = t[s].v;
        if (w == "friend" || w == "using" || w == "typedef" || w == "static_assert") return;
        // struct { int x, y; };  inside another struct: its members belong to the outer one.
        bool onlyBlock = true;
        std::string inner;
        for (size_t k = s; k < t.size(); k++)
        {
            if (t[k].t == 'B') inner = t[k].v;
            else if (!(t[k].t == 'i' && (t[k].v == "struct" || t[k].v == "union" || DummyName(t[k].v)))) onlyBlock = false;
        }
        if (onlyBlock && !inner.empty())
        {
            auto it = out.members.find(inner);
            if (it != out.members.end())
            {
                const std::vector<Symbol> copy = it->second;
                for (const Symbol& m : copy) out.members[owner].push_back(m);
            }
            return;
        }
        const int f = FunctionName(t, s);
        if (f >= 0) { Function(t, s, f, owner); return; }
        int depth = 0;
        for (size_t k = s; k < t.size(); k++)
        {
            if (Is(t[k], "(")) depth++;
            else if (Is(t[k], ")")) depth--;
            if (depth == 0 && Is(t[k], "(")) return; // a constructor / operator / macro we don't follow
        }
        // Fields: "int a, *b, c[4];"  "void (*cb)(int);"  "unsigned x : 3;"
        std::vector<std::pair<size_t, size_t>> parts;
        size_t a = s;
        depth = 0;
        for (size_t k = s; k <= t.size(); k++)
        {
            if (k < t.size())
            {
                if (Is(t[k], "(") || Is(t[k], "<") || Is(t[k], "[")) depth++;
                else if (Is(t[k], ")") || Is(t[k], ">") || Is(t[k], "]")) depth--;
            }
            if (k == t.size() || (depth == 0 && Is(t[k], ",")))
            {
                parts.push_back({ a, k });
                a = k + 1;
            }
        }
        std::string baseType;
        size_t typeEnd = s;
        for (size_t p = 0; p < parts.size(); p++)
        {
            const size_t pa = parts[p].first, pb = parts[p].second;
            size_t name = 0;
            int d = 0;
            bool fnPtr = false;
            for (size_t k = pa; k < pb; k++)
            {
                if (Is(t[k], "(") && d == 0)
                {
                    // function pointer field: the name inside the first parentheses
                    for (size_t j = k + 1; j < pb && !Is(t[j], ")"); j++)
                        if (t[j].t == 'i' && !CallConv(t[j].v)) name = j;
                    fnPtr = name != 0;
                    break;
                }
                if (Is(t[k], "<")) d++;
                else if (Is(t[k], ">")) d--;
                else if (d == 0 && (Is(t[k], "[") || Is(t[k], ":") || Is(t[k], "="))) break;
                else if (d == 0 && t[k].t == 'i' && !Kw(t[k].v)) name = k;
                else if (d == 0 && t[k].t == 'B') name = 0;
            }
            if (!name) continue;
            if (fnPtr)
            {
                Symbol m;
                m.name = t[name].v;
                m.line = t[name].line;
                m.kind = Kind::Field;
                m.detail = Join(t, SkipStorage(t, pa, name), pb);
                AddMember(owner, std::move(m));
                continue;
            }
            if (p == 0)
            {
                typeEnd = name;
                while (typeEnd > pa && (Is(t[typeEnd - 1], "*") || Is(t[typeEnd - 1], "&"))) typeEnd--;
                baseType = TypeBefore(t, pa, name);
                for (size_t k = pa; k < name; k++)
                    if (t[k].t == 'B') baseType = t[k].v;
            }
            Symbol m;
            m.name = t[name].v;
            m.line = t[name].line;
            m.kind = Kind::Field;
            m.type = baseType;
            const size_t start = SkipStorage(t, s, typeEnd);
            std::string type = Join(t, start, typeEnd);
            std::string ptr;
            for (size_t k = (p == 0 ? typeEnd : pa); k < name; k++)
                if (Is(t[k], "*") || Is(t[k], "&")) ptr += t[k].v;
            m.detail = type + (ptr.empty() ? " " : ptr + " ") + m.name;
            for (size_t k = name + 1; k < pb; k++)
                if (Is(t[k], "["))
                {
                    m.detail += Join(t, k, pb);
                    break;
                }
            AddMember(owner, std::move(m));
        }
    }

    void EnumBody(const Blk& b)
    {
        const std::vector<Tok>& t = b.inner;
        int depth = 0;
        size_t a = 0;
        for (size_t k = 0; k <= t.size(); k++)
        {
            if (k < t.size())
            {
                if (Is(t[k], "(") || Is(t[k], "<")) depth++;
                else if (Is(t[k], ")") || Is(t[k], ">")) depth--;
            }
            if (k == t.size() || (depth == 0 && Is(t[k], ",")))
            {
                if (a < k && t[a].t == 'i')
                {
                    Symbol c;
                    c.name = t[a].v;
                    c.line = t[a].line;
                    c.kind = Kind::Constant;
                    c.type = b.name;
                    std::string value;
                    for (size_t j = a + 1; j < k; j++)
                        if (Is(t[j], "=")) { value = Join(t, j + 1, k); break; }
                    c.detail = (b.name.empty() ? std::string("enum") : (b.scoped ? b.name + "::" + c.name : b.name)) +
                               (value.empty() ? "" : " = " + value);
                    if (!b.name.empty()) AddMember(b.name, c);
                    if (!b.scoped) Add(c);
                }
                a = k + 1;
            }
        }
    }

    void Directive(const DirLine& dl)
    {
        const std::string& d = dl.text;
        line = dl.line;
        size_t i = d.find('#');
        if (i == std::string::npos) return;
        i++;
        while (i < d.size() && isspace((unsigned char)d[i])) i++;
        size_t j = i;
        while (j < d.size() && IsId(d[j])) j++;
        const std::string word = d.substr(i, j - i);
        while (j < d.size() && isspace((unsigned char)d[j])) j++;
        if (word == "include")
        {
            if (j >= d.size()) return;
            const char open = d[j], close = open == '<' ? '>' : '"';
            if (open != '<' && open != '"') return;
            const size_t e = d.find(close, j + 1);
            if (e != std::string::npos) out.includes.push_back({ d.substr(j + 1, e - j - 1), open == '"' });
            return;
        }
        if (word != "define") return;
        size_t k = j;
        while (k < d.size() && IsId(d[k])) k++;
        const std::string name = d.substr(j, k - j);
        if (name.empty() || Reserved(name)) return;
        Symbol s;
        s.name = name;
        s.kind = Kind::Macro;
        if (k < d.size() && d[k] == '(')
        {
            const size_t e = d.find(')', k);
            s.detail = "#define " + name + d.substr(k, e == std::string::npos ? std::string::npos : e - k + 1);
        }
        else
        {
            const std::string value = Trim(d.substr(k));
            if (value.empty()) return; // include guards and on / off switches
            s.detail = "#define " + name + " " + value;
            bool ident = IsIdStart(value[0]);
            for (char c : value) ident &= IsId(c);
            if (ident) out.aliases.emplace(name, value);
        }
        Add(std::move(s));
    }

    void Run(const std::vector<Tok>& T)
    {
        std::vector<Blk> st;
        st.push_back({ 't' });
        std::vector<Tok> stmt;
        for (size_t k = 0; k < T.size(); k++)
        {
            const Tok& x = T[k];
            const char kind = st.back().kind;
            const bool open = x.t == 'p' && x.v == "{", close = x.t == 'p' && x.v == "}";
            if (kind == 'b' || kind == 'e')
            {
                if (open) st.push_back({ 'b', "", {}, true });
                else if (close) Close(st, stmt);
                else if (kind == 'e' && st.size() >= 1) st.back().inner.push_back(x);
                continue;
            }
            if (open) { Open(st, stmt); continue; }
            if (close) { Close(st, stmt); continue; }
            if (x.t == 'p' && x.v == ";")
            {
                if (kind == 't') Decl(stmt);
                else Member(stmt, st.back().name);
                stmt.clear();
                continue;
            }
            if (kind == 's' && x.t == 'p' && x.v == ":" && stmt.size() == 1 &&
                (stmt[0].v == "public" || stmt[0].v == "private" || stmt[0].v == "protected"))
            {
                stmt.clear();
                continue;
            }
            stmt.push_back(x);
            if (stmt.size() > 20000) stmt.clear(); // lost track: start over
        }
    }

    void Open(std::vector<Blk>& st, std::vector<Tok>& stmt)
    {
        const std::vector<Tok> t = Filter(stmt);
        int parens = 0;
        bool hasParen = false, hasNamespace = false;
        for (const Tok& x : t)
        {
            if (Is(x, "(")) { parens++; hasParen = true; }
            else if (Is(x, ")")) parens--;
            else if (x.t == 'i' && x.v == "namespace") hasNamespace = true;
        }
        if (parens > 0) // braces inside a parameter list: void f(T x = {})
        {
            st.push_back({ 'b', "", stmt, false });
            stmt.clear();
            return;
        }
        if (!t.empty()) line = t[0].line;
        if (hasNamespace || (t.size() == 2 && t[0].v == "extern" && t[1].t == 's'))
        {
            Blk b{ 't', "", {}, true };
            // namespace a::b {   inline namespace v1 {  (inline ones are see-through)   namespace {
            bool isInline = false;
            for (size_t k = 0; k < t.size(); k++)
            {
                if (t[k].v == "inline") isInline = true;
                if (t[k].v != "namespace") continue;
                if (isInline) break;
                bool any = false;
                for (size_t j = k + 1; j < t.size(); j++)
                    if (t[j].t == 'i')
                    {
                        ns.push_back(t[j].v);
                        b.nsPushed++;
                        any = true;
                    }
                if (!any) { ns.push_back(""); b.nsPushed++; }
                SetScope();
                break;
            }
            st.push_back(std::move(b));
            stmt.clear();
            return;
        }
        // struct / class / union / enum (and COM's MIDL_INTERFACE("...") IFoo : IUnknown)
        int kw = -1;
        for (size_t k = SkipTemplate(t, 0); k < t.size(); k++)
        {
            if (Is(t[k], "(") || Is(t[k], "=")) break;
            const std::string& v = t[k].v;
            if (t[k].t == 'i' && (v == "struct" || v == "class" || v == "union" || v == "enum" || v == "MIDL_INTERFACE" ||
                                  v == "DECLARE_INTERFACE_" || v == "DECLARE_INTERFACE"))
            {
                kw = (int)k;
                break;
            }
            if (k > 0 && (v == "*" || v == "&")) break;
        }
        bool tagged = kw >= 0 && !t.empty() && !Is(t.back(), ")");
        if (kw >= 0 && t[kw].v.rfind("DECLARE_INTERFACE", 0) == 0) tagged = true;
        if (tagged)
        {
            for (size_t k = kw + 1; k < t.size(); k++)
                if (Is(t[k], "*") || Is(t[k], "&")) tagged = false; // struct X* make() { ... }
        }
        if (tagged && t[kw].v == "enum")
        {
            size_t n = kw + 1;
            const bool scoped = n < t.size() && (t[n].v == "class" || t[n].v == "struct");
            std::string name = TagName(t, scoped ? n : kw);
            Blk b{ 'e', name, stmt, false };
            b.scoped = scoped;
            if (!name.empty() && st.back().kind == 't') Add({ name, (scoped ? "enum class " : "enum ") + name, "", "", Kind::Type });
            st.push_back(std::move(b));
            stmt.clear();
            return;
        }
        if (tagged)
        {
            std::string name;
            if (t[kw].v.rfind("DECLARE_INTERFACE", 0) == 0)
            {
                if (kw + 2 < (int)t.size() && t[kw + 2].t == 'i') name = t[kw + 2].v;
            }
            else name = TagName(t, (size_t)kw);
            if (name.empty()) name = "@" + file + "#" + std::to_string(++anon);
            else if (st.back().kind == 't')
                Add({ name, (t[kw].v == "MIDL_INTERFACE" ? std::string("interface") : t[kw].v) + " " + name, "", "", Kind::Type });
            st.push_back({ 's', name, stmt, false });
            stmt.clear();
            return;
        }
        if (hasParen) // a function's body: the declaration is everything before it
        {
            const int f = FunctionName(t, SkipTemplate(t, 0));
            if (f >= 0) Function(t, SkipTemplate(t, 0), f, st.back().kind == 's' ? st.back().name : "");
            st.push_back({ 'b', "", {}, true });
            stmt.clear();
            return;
        }
        st.push_back({ 'b', "", stmt, false }); // an initializer: int a[] = { ... };
        stmt.clear();
    }

    void Close(std::vector<Blk>& st, std::vector<Tok>& stmt)
    {
        if (st.size() <= 1) { stmt.clear(); return; } // unbalanced (an #if with a brace on both sides)
        Blk b = std::move(st.back());
        st.pop_back();
        switch (b.kind)
        {
        case 'e':
            EnumBody(b);
            stmt = std::move(b.saved);
            stmt.push_back({ 'B', b.name });
            break;
        case 's':
            stmt = std::move(b.saved);
            stmt.push_back({ 'B', b.name });
            break;
        case 'b':
            if (b.clearAfter) stmt.clear();
            else
            {
                stmt = std::move(b.saved);
                stmt.push_back({ 'B', "" });
            }
            break;
        default:
            for (; b.nsPushed > 0 && !ns.empty(); b.nsPushed--) ns.pop_back();
            SetScope();
            stmt.clear();
            break;
        }
    }
};

// ------------------------------------------------------------------------------------- files

std::wstring W(const std::string& s)
{
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), w.data(), n);
    return w;
}

std::string U(const std::wstring& w)
{
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), s.data(), n, nullptr, nullptr);
    return s;
}

std::vector<std::string> SplitDirs(const std::string& list)
{
    std::vector<std::string> out;
    std::string cur;
    for (char c : list + ";")
    {
        if (c != ';') { cur += c; continue; }
        cur = Trim(cur);
        while (cur.size() > 3 && (cur.back() == '\\' || cur.back() == '/')) cur.pop_back();
        if (!cur.empty() && std::find(out.begin(), out.end(), cur) == out.end()) out.push_back(cur);
        cur.clear();
    }
    return out;
}

struct FileInfo
{
    std::string path;   // full path
    uint64_t stamp = 0; // last write time
    uint64_t size = 0;
};

bool Stat(const std::string& path, FileInfo& fi)
{
    WIN32_FILE_ATTRIBUTE_DATA a;
    if (!GetFileAttributesExW(W(path).c_str(), GetFileExInfoStandard, &a) || (a.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) return false;
    wchar_t full[MAX_PATH * 2];
    const DWORD n = GetFullPathNameW(W(path).c_str(), MAX_PATH * 2, full, nullptr);
    fi.path = n && n < MAX_PATH * 2 ? U(full) : path;
    fi.stamp = ((uint64_t)a.ftLastWriteTime.dwHighDateTime << 32) | a.ftLastWriteTime.dwLowDateTime;
    fi.size = ((uint64_t)a.nFileSizeHigh << 32) | a.nFileSizeLow;
    return true;
}

std::string BaseName(const std::string& p)
{
    const size_t s = p.find_last_of("\\/");
    return s == std::string::npos ? p : p.substr(s + 1);
}

std::string DirName(const std::string& p)
{
    const size_t s = p.find_last_of("\\/");
    return s == std::string::npos ? std::string() : p.substr(0, s);
}

using Includes = std::vector<std::pair<std::string, bool>>;

Includes ExtractIncludes(const std::string& text)
{
    Includes out;
    size_t i = 0;
    while (i < text.size())
    {
        size_t e = text.find('\n', i);
        if (e == std::string::npos) e = text.size();
        size_t k = i;
        while (k < e && (text[k] == ' ' || text[k] == '\t')) k++;
        if (k < e && text[k] == '#')
        {
            k++;
            while (k < e && (text[k] == ' ' || text[k] == '\t')) k++;
            if (text.compare(k, 7, "include") == 0)
            {
                k += 7;
                while (k < e && (text[k] == ' ' || text[k] == '\t')) k++;
                if (k < e && (text[k] == '"' || text[k] == '<'))
                {
                    const char close = text[k] == '<' ? '>' : '"';
                    const size_t c = text.find(close, k + 1);
                    if (c != std::string::npos && c < e) out.push_back({ text.substr(k + 1, c - k - 1), close == '"' });
                }
            }
        }
        i = e + 1;
    }
    return out;
}

// ------------------------------------------------------------------------------------- background indexing

struct CacheEntry
{
    uint64_t stamp = 0, size = 0;
    std::shared_ptr<const FileResult> result;
};

struct Job
{
    Includes roots;
    std::vector<std::string> userDirs, systemDirs;
};

std::mutex g_lock;
std::shared_ptr<const Data> g_data;
std::string g_status;
bool g_busy = false;
std::unordered_map<std::string, CacheEntry> g_cache; // worker only (one worker at a time)
std::vector<std::string> g_lastFiles;                // worker only: the file list of the last index

bool StartsWithI(const std::string& s, const std::string& prefix)
{
    return s.size() >= prefix.size() && _strnicmp(s.c_str(), prefix.c_str(), prefix.size()) == 0;
}

void Index(const Job& job)
{
    auto data = std::make_shared<Data>();
    std::vector<std::shared_ptr<const FileResult>> order;
    std::vector<std::string> files;
    std::unordered_set<std::string> seen;
    bool reparsed = false;

    std::function<void(const std::string&, bool, const std::string&, int)> visit = [&](const std::string& name, bool quoted,
                                                                                      const std::string& fromDir, int depth) {
        const std::string base = Lower(BaseName(name));
        if (base == "cpphook_ipc.h") return;
        if (base == "memhook.h") // the editor knows its own names already; what it includes still counts
        {
            static const char* const kMemhookIncludes[] = { "windows.h", "intrin.h",  "malloc.h",    "csignal",          "cstdlib",
                                                            "cstddef",   "cstdint",   "cstdarg",     "cstdio",           "cstring",
                                                            "algorithm", "exception", "source_location", "vector",       "initializer_list",
                                                            "type_traits" };
            for (const char* inc : kMemhookIncludes) visit(inc, false, "", depth + 1);
            return;
        }
        FileInfo fi;
        bool found = false;
        if (quoted && !fromDir.empty()) found = Stat(fromDir + "\\" + name, fi);
        for (size_t k = 0; !found && k < job.userDirs.size(); k++) found = Stat(job.userDirs[k] + "\\" + name, fi);
        for (size_t k = 0; !found && k < job.systemDirs.size(); k++) found = Stat(job.systemDirs[k] + "\\" + name, fi);
        if (!found)
        {
            if (depth == 0) data->missing.push_back(name);
            return;
        }
        const std::string key = Lower(fi.path);
        if (!seen.insert(key).second) return;
        if (data->files >= kMaxFiles || data->bytes >= kMaxBytes) { data->truncated = true; return; }
        bool system = false;
        for (const std::string& d : job.systemDirs) system |= StartsWithI(fi.path, d + "\\");
        std::shared_ptr<const FileResult> res;
        auto it = g_cache.find(key);
        if (it != g_cache.end() && it->second.stamp == fi.stamp && it->second.size == fi.size) res = it->second.result;
        else
        {
            std::ifstream f(W(fi.path), std::ios::binary);
            std::stringstream ss;
            ss << f.rdbuf();
            auto r = std::make_shared<FileResult>();
            ParseSource(ss.str(), *r, system, BaseName(fi.path));
            res = r;
            g_cache[key] = { fi.stamp, fi.size, res };
            reparsed = true;
        }
        data->files++;
        data->bytes += (size_t)fi.size;
        files.push_back(key);
        data->paths.push_back(fi.path);
        order.push_back(res);
        if (depth < 48)
            for (const auto& inc : res->includes) visit(inc.first, inc.second, DirName(fi.path), depth + 1);
    };
    for (const auto& r : job.roots) visit(r.first, r.second, "", 0);

    if (!reparsed && files == g_lastFiles && Current()) // nothing changed on disk: keep the published index
    {
        std::lock_guard<std::mutex> l(g_lock);
        g_busy = false;
        return;
    }
    g_lastFiles = files;

    // Merge: one entry per name (a function or type wins over a macro, a macro over a variable).
    // One entry per name and namespace (a function or type wins over a macro, a macro over a variable).
    auto rank = [](Kind k) { return k == Kind::Variable ? 0 : k == Kind::Macro ? 1 : 2; };
    std::unordered_map<std::string, size_t> at;
    for (size_t fi = 0; fi < order.size(); fi++)
    {
        const auto& r = order[fi];
        for (const Symbol& s : r->symbols)
        {
            const std::string key = s.scope.empty() ? s.name : s.scope + "::" + s.name;
            auto it = at.find(key);
            if (it == at.end())
            {
                at.emplace(key, data->symbols.size());
                data->symbols.push_back(s);
                data->symbols.back().fileIndex = (int)fi;
            }
            else if (rank(s.kind) > rank(data->symbols[it->second].kind))
            {
                data->symbols[it->second] = s;
                data->symbols[it->second].fileIndex = (int)fi;
            }
        }
        for (const auto& m : r->members)
        {
            auto& dst = data->members[m.first];
            for (const Symbol& s : m.second)
            {
                bool dup = false;
                for (const Symbol& d : dst) dup |= d.name == s.name;
                if (!dup)
                {
                    dst.push_back(s);
                    dst.back().fileIndex = (int)fi;
                }
            }
        }
        for (const auto& a : r->aliases) data->aliases.emplace(a.first, a.second);
    }
    std::vector<std::pair<std::string, size_t>> order2;
    order2.reserve(data->symbols.size());
    for (size_t i = 0; i < data->symbols.size(); i++) order2.push_back({ Lower(data->symbols[i].name), i });
    std::sort(order2.begin(), order2.end(), [&](const auto& a, const auto& b) {
        return a.first != b.first ? a.first < b.first : data->symbols[a.second].name < data->symbols[b.second].name;
    });
    std::vector<Symbol> sorted;
    sorted.reserve(order2.size());
    for (const auto& o : order2)
    {
        sorted.push_back(std::move(data->symbols[o.second]));
        data->keys.push_back(o.first);
    }
    data->symbols.swap(sorted);
    for (size_t i = 0; i < data->symbols.size(); i++)
        if (!data->symbols[i].scope.empty()) data->scopes[data->symbols[i].scope].push_back(i);

    std::string status = std::to_string(data->files) + " header" + (data->files == 1 ? "" : "s") + ", " +
                         std::to_string(data->symbols.size()) + " names";
    if (data->truncated) status += " (stopped at the size limit)";
    if (!data->missing.empty()) status += "; not found: " + data->missing.front() + (data->missing.size() > 1 ? " ..." : "");
    std::lock_guard<std::mutex> l(g_lock);
    g_data = data->files || !data->missing.empty() ? std::shared_ptr<const Data>(data) : nullptr;
    g_status = status;
    g_busy = false;
}
} // namespace

// ------------------------------------------------------------------------------------- public

void ParseSource(const std::string& text, FileResult& out, bool system, const std::string& fileName)
{
    std::string code;
    std::vector<DirLine> directives;
    Clean(text, code, directives);
    Parser p{ out, system, fileName };
    for (const DirLine& d : directives) p.Directive(d);
    std::vector<Tok> toks;
    Lex(code, toks);
    p.Run(toks);
}

std::pair<size_t, size_t> Data::PrefixRange(const std::string& prefix) const
{
    const std::string p = Lower(prefix);
    const auto a = std::lower_bound(keys.begin(), keys.end(), p);
    const auto b = std::lower_bound(a, keys.end(), p + '\x7f');
    return { (size_t)(a - keys.begin()), (size_t)(b - keys.begin()) };
}

const Symbol* Data::Find(const std::string& name) const
{
    const auto r = PrefixRange(name);
    const Symbol* best = nullptr;
    for (size_t k = r.first; k < r.second; k++)
        if (symbols[k].name == name && (!best || (best->kind == Kind::Macro && symbols[k].kind != Kind::Macro) ||
                                         (!best->scope.empty() && symbols[k].scope.empty())))
            best = &symbols[k];
    return best;
}

const Symbol* Lookup(const std::string& name, const Data* headers, const FileResult* code, std::string* via)
{
    std::string n = name;
    const Symbol* first = nullptr;
    for (int hop = 0; hop < 4; hop++)
    {
        const Symbol* s = nullptr;
        if (code)
            for (const Symbol& c : code->symbols)
                if (c.name == n) { s = &c; break; }
        if (!s && headers) s = headers->Find(n);
        if (!s) return first;
        if (!first) first = s;
        if (s->kind != Kind::Macro) // reached the real thing
        {
            if (via && s != first) *via = name + " -> " + n;
            return s;
        }
        // #define MessageBox MessageBoxW
        const std::string prefix = "#define " + n + " ";
        if (s->detail.rfind(prefix, 0) != 0) return first;
        const std::string target = Trim(s->detail.substr(prefix.size()));
        bool ident = !target.empty() && IsIdStart(target[0]);
        for (char c : target) ident &= IsId(c);
        if (!ident || target == n) return first;
        n = target;
    }
    return first;
}

const Symbol* MemberOf(const std::string& type, const std::string& name, const Data* headers, const FileResult* code)
{
    if (const std::vector<Symbol>* m = MembersOf(type, headers, code))
        for (const Symbol& s : *m)
            if (s.name == name) return &s;
    return nullptr;
}

const std::vector<Symbol>* MembersOf(const std::string& type, const Data* headers, const FileResult* code)
{
    std::string t = type;
    for (int hop = 0; hop < 8 && !t.empty(); hop++)
    {
        if (code)
        {
            auto it = code->members.find(t);
            if (it != code->members.end() && !it->second.empty()) return &it->second;
        }
        if (headers)
        {
            auto it = headers->members.find(t);
            if (it != headers->members.end() && !it->second.empty()) return &it->second;
        }
        std::string next;
        if (code)
        {
            auto a = code->aliases.find(t);
            if (a != code->aliases.end()) next = a->second;
        }
        if (next.empty() && headers)
        {
            auto a = headers->aliases.find(t);
            if (a != headers->aliases.end()) next = a->second;
        }
        if (next.empty() || next == t) return nullptr;
        t = next;
    }
    return nullptr;
}

namespace
{
// The type `var` was declared with, from the last declaration of it before `before`.
std::string VariableType(const std::string& text, size_t before, const std::string& var)
{
    std::string found;
    for (size_t p = text.find(var); p != std::string::npos && p < before; p = text.find(var, p + 1))
    {
        const size_t after = p + var.size();
        if ((p > 0 && IsId(text[p - 1])) || (after < text.size() && IsId(text[after]))) continue;
        size_t a = after;
        while (a < text.size() && (text[a] == ' ' || text[a] == '\t')) a++;
        const char nc = a < text.size() ? text[a] : ';';
        if (!(nc == '=' || nc == ';' || nc == ',' || nc == ')' || nc == '[' || nc == '{' || nc == ':' || nc == '(')) continue;
        if (nc == ':' && a + 1 < text.size() && text[a + 1] == ':') continue;
        long q = (long)p - 1;
        while (q >= 0 && (isspace((unsigned char)text[q]) || text[q] == '*' || text[q] == '&')) q--;
        auto readIdent = [&](long& at) {
            long e = at;
            while (at >= 0 && IsId(text[at])) at--;
            return text.substr(at + 1, e - at);
        };
        std::string type;
        if (q >= 0 && text[q] == '>')
        {
            int d = 0;
            for (; q >= 0; q--)
            {
                if (text[q] == '>') d++;
                else if (text[q] == '<' && --d == 0) break;
            }
            q--;
            while (q >= 0 && isspace((unsigned char)text[q])) q--;
            type = readIdent(q);
        }
        else if (q >= 0 && IsId(text[q]))
        {
            type = readIdent(q);
            if (type == "const" || type == "volatile")
            {
                while (q >= 0 && isspace((unsigned char)text[q])) q--;
                type = readIdent(q);
            }
        }
        if (type.empty() || isdigit((unsigned char)type[0])) continue;
        if (type == "return" || type == "else" || type == "case" || type == "new" || type == "delete" || type == "goto" ||
            type == "throw" || type == "sizeof" || type == "typename" || type == "struct" || type == "class" || type == "co_return")
            continue;
        if (type == "auto" && nc == '=')
        {
            // auto e = (Entity*)p;  auto e = Mem<Entity>(p);  auto* e = new Entity;  auto e = Read<Entity*>(a);
            const size_t e = text.find_first_of(";\n", a);
            const std::string init = text.substr(a + 1, e == std::string::npos ? std::string::npos : e - a - 1);
            type.clear();
            size_t k = init.find('(');
            size_t lt = init.find('<');
            size_t nw = init.find("new ");
            auto identAt = [&](size_t i) {
                while (i < init.size() && (init[i] == ' ' || init[i] == '(')) i++;
                if (init.compare(i, 7, "struct ") == 0) i += 7;
                size_t j = i;
                while (j < init.size() && (IsId(init[j]) || init[j] == ':')) j++;
                std::string s = init.substr(i, j - i);
                const size_t c = s.rfind("::");
                return c == std::string::npos ? s : s.substr(c + 2);
            };
            if (nw != std::string::npos) type = identAt(nw + 4);
            else if (lt != std::string::npos && (k == std::string::npos || lt < k)) type = identAt(lt + 1);
            else if (k != std::string::npos) type = identAt(k + 1);
            if (type.empty()) continue;
        }
        found = type;
    }
    return found;
}

std::string FieldType(const std::string& type, const std::string& field, const Data* headers, const FileResult* code)
{
    if (const std::vector<Symbol>* m = MembersOf(type, headers, code))
        for (const Symbol& s : *m)
            if (s.name == field) return s.type;
    return {};
}
} // namespace

std::string ExpressionType(const std::string& text, int end, const Data* headers, const FileResult* code)
{
    // a.b->c  ->  ["a", "b", "c"]
    std::vector<std::string> parts;
    long i = end;
    size_t firstAt = 0;
    for (int guard = 0; guard < 8; guard++)
    {
        while (i > 0 && (text[i - 1] == ' ' || text[i - 1] == '\t')) i--;
        long e = i;
        while (i > 0 && IsId(text[i - 1])) i--;
        if (i == e || isdigit((unsigned char)text[i])) return {};
        parts.insert(parts.begin(), text.substr(i, e - i));
        firstAt = (size_t)i;
        while (i > 0 && (text[i - 1] == ' ' || text[i - 1] == '\t')) i--;
        if (i > 0 && text[i - 1] == '.') { i--; continue; }
        if (i > 1 && text[i - 1] == '>' && text[i - 2] == '-') { i -= 2; continue; }
        break;
    }
    if (parts.empty()) return {};
    std::string t = VariableType(text, firstAt, parts[0]);
    for (size_t k = 1; k < parts.size() && !t.empty(); k++) t = FieldType(t, parts[k], headers, code);
    return t;
}

void Watch(const std::string& editorId, const std::string& source, const std::string& userDirs, const std::string& systemDirs)
{
    struct Seen
    {
        unsigned long long scanned = 0, used = 0;
        Includes incs;
    };
    static std::unordered_map<std::string, Seen> seen;
    static std::string lastKey;
    static unsigned long long lastRun = 0;
    const unsigned long long now = GetTickCount64();
    Seen& s = seen[editorId];
    s.used = now;
    if (now - s.scanned > 600 || s.scanned == 0)
    {
        s.scanned = now;
        s.incs = ExtractIncludes(source);
    }
    // Every C++ box drawn lately counts (the hooks editor's tabs, a cheat table script).
    Includes all;
    for (const auto& e : seen)
        if (now - e.second.used < 4000) all.insert(all.end(), e.second.incs.begin(), e.second.incs.end());
    std::sort(all.begin(), all.end());
    all.erase(std::unique(all.begin(), all.end()), all.end());
    std::string key;
    for (const auto& inc : all) key += (inc.second ? "\"" : "<") + inc.first + ";";
    key += "|" + userDirs + "|" + systemDirs;
    const bool changed = key != lastKey;
    if (!changed && now - lastRun < 5000) return; // also re-check the files on disk every few seconds
    {
        std::lock_guard<std::mutex> l(g_lock);
        if (g_busy) return;
        if (all.empty())
        {
            g_data.reset();
            g_status.clear();
            lastKey = key;
            lastRun = now;
            return;
        }
        g_busy = true;
        if (changed) g_status = "Reading headers...";
    }
    lastKey = key;
    lastRun = now;
    Job job{ all, SplitDirs(userDirs), SplitDirs(systemDirs) };
    std::thread([job] { Index(job); }).detach();
}

std::shared_ptr<const Data> Current()
{
    std::lock_guard<std::mutex> l(g_lock);
    return g_data;
}

std::string Status()
{
    std::lock_guard<std::mutex> l(g_lock);
    return g_status;
}
}
