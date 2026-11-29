#include "code/embedded.h"

#include <windows.h>
#include <cstdint>
#include <cstdio>

bool EmbeddedDllPath(int resourceId, const wchar_t* besideExe, const wchar_t* stem, std::wstring& path,
                     std::string& error)
{
    wchar_t exePath[MAX_PATH];
    GetModuleFileNameW(nullptr, exePath, MAX_PATH);
    std::wstring dir = exePath;
    size_t slash = dir.find_last_of(L"\\/");
    dir = slash == std::wstring::npos ? L"" : dir.substr(0, slash + 1);
    path = dir + besideExe;
    if (GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES) return true;

    HRSRC res = FindResourceW(nullptr, MAKEINTRESOURCEW(resourceId), MAKEINTRESOURCEW(10) /*RT_RCDATA*/);
    HGLOBAL h = res ? LoadResource(nullptr, res) : nullptr;
    const uint8_t* data = h ? (const uint8_t*)LockResource(h) : nullptr;
    const DWORD size = res ? SizeofResource(nullptr, res) : 0;
    if (!data || !size)
    {
        std::wstring w(besideExe);
        error = std::string(w.begin(), w.end()) + " is missing (not next to x90.exe and not embedded in it).";
        return false;
    }

    uint64_t hash = 1469598103934665603ull; // FNV-1a
    for (DWORD i = 0; i < size; i++) hash = (hash ^ data[i]) * 1099511628211ull;
    wchar_t tmp[MAX_PATH];
    GetTempPathW(MAX_PATH, tmp);
    std::wstring outDir = std::wstring(tmp) + L"x90";
    CreateDirectoryW(outDir.c_str(), nullptr);
    wchar_t name[96];
    swprintf(name, 96, L"\\%s_%016llx.dll", stem, (unsigned long long)hash);
    path = outDir + name;

    WIN32_FILE_ATTRIBUTE_DATA fa;
    if (GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fa) && fa.nFileSizeHigh == 0 && fa.nFileSizeLow == size)
        return true; // already written by an earlier run

    // Write to a unique temp name, then move into place, so two x90s never see a half-written DLL.
    wchar_t part[128];
    swprintf(part, 128, L"\\%s_%016llx.%lu.part", stem, (unsigned long long)hash, GetCurrentProcessId());
    std::wstring partPath = outDir + part;
    HANDLE f = CreateFileW(partPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    DWORD wrote = 0;
    bool ok = f != INVALID_HANDLE_VALUE && WriteFile(f, data, size, &wrote, nullptr) && wrote == size;
    if (f != INVALID_HANDLE_VALUE) CloseHandle(f);
    if (ok) ok = MoveFileExW(partPath.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING) ||
                 GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES; // another x90 won the race
    if (!ok)
    {
        DeleteFileW(partPath.c_str());
        error = "Could not write an agent DLL to the temp folder (error " + std::to_string(GetLastError()) + ").";
        return false;
    }
    return true;
}

bool InjectDll(void* process, const std::wstring& dll, unsigned waitMs, std::string& error)
{
    HANDLE proc = (HANDLE)process;
    SIZE_T bytes = (dll.size() + 1) * sizeof(wchar_t);
    void* remote = VirtualAllocEx(proc, nullptr, bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!remote) { error = "VirtualAllocEx failed in the target."; return false; }
    if (!WriteProcessMemory(proc, remote, dll.c_str(), bytes, nullptr))
    {
        error = "WriteProcessMemory failed in the target.";
        VirtualFreeEx(proc, remote, 0, MEM_RELEASE);
        return false;
    }
    // kernel32 loads at the same address in every process this boot.
    auto loadLib = (LPTHREAD_START_ROUTINE)GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "LoadLibraryW");
    HANDLE th = CreateRemoteThread(proc, nullptr, 0, loadLib, remote, 0, nullptr);
    if (!th)
    {
        error = "CreateRemoteThread failed (error " + std::to_string(GetLastError()) + ").";
        VirtualFreeEx(proc, remote, 0, MEM_RELEASE);
        return false;
    }
    bool finished = WaitForSingleObject(th, waitMs) == WAIT_OBJECT_0;
    DWORD code = 0;
    GetExitCodeThread(th, &code);
    CloseHandle(th);
    if (finished) VirtualFreeEx(proc, remote, 0, MEM_RELEASE); // else the loader may still read it
    if (!finished) { error = "The target did not finish loading the agent (frozen, or paused in a debugger?)."; return false; }
    if (!code) { error = "LoadLibrary failed inside the target (blocked by the game, or anti-cheat?)."; return false; }
    return true;
}
