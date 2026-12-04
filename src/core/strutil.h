#pragma once
// Small string helpers shared across the app (one copy instead of one per file).
#include <cctype>
#include <cerrno>
#include <cstdlib>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

// Whole-file read / write, binary (path: std::string or std::wstring).
template <class Path> inline bool ReadTextFile(const Path& path, std::string& out)
{
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    out.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    return true;
}
// Writes a temp file next to `path` and then replaces it, so a failed write (disk full, share gone)
// leaves the old file intact instead of a truncated one; the flush on close is checked too.
template <class Path> inline bool WriteTextFile(const Path& path, const std::string& text)
{
    const std::filesystem::path dst(path);
    std::filesystem::path tmp = dst;
    tmp += L".tmp";
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f) return false;
        f.write(text.data(), (std::streamsize)text.size());
        f.close();
        if (!f)
        {
            std::error_code ec;
            std::filesystem::remove(tmp, ec);
            return false;
        }
    }
    std::error_code ec;
    std::filesystem::rename(tmp, dst, ec); // MoveFileExW(MOVEFILE_REPLACE_EXISTING) on Windows
    if (!ec) return true;
    std::filesystem::remove(tmp, ec);
    return false;
}
// Keeps a growing log bounded: past `maxBytes`, drops whole lines from the front down to ~`keepBytes`.
inline void TrimLog(std::string& log, size_t maxBytes, size_t keepBytes)
{
    if (log.size() <= maxBytes) return;
    const size_t cut = log.find('\n', log.size() - keepBytes);
    log.erase(0, cut == std::string::npos ? log.size() - keepBytes : cut + 1);
}

inline std::string Trim(const std::string& s)
{
    size_t a = s.find_first_not_of(" \t\r\n");
    if (a == std::string::npos) return {};
    size_t b = s.find_last_not_of(" \t\r\n");
    return s.substr(a, b - a + 1);
}

// A number typed by the user: decimal ("28") or hex with 0x ("0x1C"), optionally signed ("-5" is
// stored as its 64-bit two's complement). A leading 0 is still decimal: "010" is 10, not octal 8.
// False for anything else, including values that don't fit in 64 bits.
inline bool ParseNumber(const char* s, uint64_t& out)
{
    std::string t = Trim(s ? s : "");
    if (t.empty()) return false;
    const bool neg = t[0] == '-';
    if (neg || t[0] == '+') t.erase(0, 1);
    int base = 10;
    if (t.size() >= 2 && t[0] == '0' && (t[1] == 'x' || t[1] == 'X'))
    {
        base = 16;
        t.erase(0, 2);
    }
    // strtoull would also skip spaces and take its own sign: only digits may follow.
    if (t.empty() || !isxdigit((unsigned char)t[0])) return false;
    char* end = nullptr;
    errno = 0;
    const unsigned long long v = strtoull(t.c_str(), &end, base);
    if (*end || errno == ERANGE) return false;
    if (neg && v > 0x8000000000000000ull) return false; // below INT64_MIN
    out = neg ? (uint64_t)0 - v : (uint64_t)v;
    return true;
}

inline std::string Lower(std::string s)
{
    for (char& c : s) c = (char)tolower((unsigned char)c);
    return s;
}

// "0x1A2B" - for messages and generated code (ToHex in values.h is the bare, padded form).
inline std::string Hex(uint64_t v)
{
    char b[24];
    snprintf(b, sizeof(b), "0x%llX", (unsigned long long)v);
    return b;
}
