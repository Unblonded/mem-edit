#pragma once
// Small string helpers shared across the app (one copy instead of one per file).
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <string>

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
