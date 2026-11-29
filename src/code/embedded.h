#pragma once
#include <string>

// Agent DLLs ship inside x90.exe as RCDATA resources (res/app.rc). This returns a path to load:
// `besideExe` next to x90.exe if present (a dev build), otherwise the embedded copy, written once to
// %TEMP%\x90\<stem>_<hash>.dll. Named by content hash, so a copy still loaded in some target is never
// overwritten by a newer x90.
bool EmbeddedDllPath(int resourceId, const wchar_t* besideExe, const wchar_t* stem, std::wstring& path,
                     std::string& error);

// Loads `dll` into the target with CreateRemoteThread(LoadLibraryW). Waits up to `waitMs`.
bool InjectDll(void* process, const std::wstring& dll, unsigned waitMs, std::string& error);
