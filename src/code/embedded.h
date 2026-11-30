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

// Opens the target with what injecting and talking to an agent needs (thread creation, memory,
// SYNCHRONIZE). nullptr with `error` set on failure.
void* OpenForInjection(unsigned long pid, std::string& error);

// Opens the named shared block an agent and x90 talk through, creating it when it doesn't exist yet
// (`created`: a new block, zero-filled). Returns the mapped view, or nullptr with `error` set.
void* MapSharedBlock(const wchar_t* name, size_t size, void*& mapping, bool& created, std::string& error);

// Text embedded in x90.exe as an RCDATA resource (res/app.rc), "" if missing.
std::string ResourceText(int resourceId);
