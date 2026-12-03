#pragma once
// Small string helpers shared across the app (one copy instead of one per file).
#include <cctype>
#include <cstdint>
#include <cstdio>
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
template <class Path> inline bool WriteTextFile(const Path& path, const std::string& text)
{
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    if (!f) return false;
    f.write(text.data(), (std::streamsize)text.size());
    return (bool)f;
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
