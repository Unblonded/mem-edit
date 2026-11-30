#pragma once
// Everything x90 keeps between runs (layout and settings, hotkeys, structures, the C++ hooks source)
// lives in %APPDATA%\x90. Older builds wrote these files to the working directory: the first time a
// file is asked for, a copy left there is moved over.
#include <windows.h>
#include <string>

inline const std::wstring& DataDir()
{
    static const std::wstring dir = [] {
        wchar_t buf[MAX_PATH];
        DWORD n = GetEnvironmentVariableW(L"APPDATA", buf, MAX_PATH);
        std::wstring d;
        if (n && n < MAX_PATH) d = std::wstring(buf, n) + L"\\x90";
        else
        {
            // No APPDATA: keep them beside x90.exe.
            n = GetModuleFileNameW(nullptr, buf, MAX_PATH);
            d.assign(buf, n);
            d.resize(d.find_last_of(L"\\/") == std::wstring::npos ? 0 : d.find_last_of(L"\\/"));
            if (d.empty()) d = L".";
        }
        CreateDirectoryW(d.c_str(), nullptr);
        return d;
    }();
    return dir;
}

// Full path of `name` in the data directory. `oldName` is what an older build called it (defaults to
// `name`): if `name` isn't there yet, a file of the old name is moved over, from the data directory
// first, then from the working directory. A full path in `oldName` is used as is.
inline std::wstring DataPath(const wchar_t* name, const wchar_t* oldName = nullptr)
{
    std::wstring path = DataDir() + L"\\" + name;
    if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES)
    {
        const wchar_t* old = oldName ? oldName : name;
        const std::wstring inDir = DataDir() + L"\\" + old;
        if (wcspbrk(old, L"\\/:") == nullptr && GetFileAttributesW(inDir.c_str()) != INVALID_FILE_ATTRIBUTES)
            MoveFileW(inDir.c_str(), path.c_str());
        else if (GetFileAttributesW(old) != INVALID_FILE_ATTRIBUTES)
            MoveFileW(old, path.c_str());
    }
    return path;
}

inline std::string DataPathUtf8(const wchar_t* name, const wchar_t* oldName = nullptr)
{
    const std::wstring w = DataPath(name, oldName);
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), s.data(), n, nullptr, nullptr);
    return s;
}
