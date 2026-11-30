#include "code/cpphook.h"
#include "code/cpphook_embedded.h"

#include <windows.h>

#include <cstdio>
#include <algorithm>
#include <fstream>
#include <mutex>
#include <thread>

using namespace cpphookipc;

namespace
{
// Runs an exe with its output captured, no console window. `env` is a VAR=VAL\0...\0 block (or empty
// to inherit), `cwd` the working directory (or empty). Returns the combined stdout+stderr.
int RunExe(const std::string& exe, const std::string& args, const std::string& cwd,
           const std::string& env, std::string& out)
{
    out.clear();
    SECURITY_ATTRIBUTES sa{ sizeof(sa), nullptr, TRUE };
    HANDLE rd = nullptr, wr = nullptr;
    if (!CreatePipe(&rd, &wr, &sa, 0)) { out = "CreatePipe failed."; return -1; }
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOA si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = wr;
    si.hStdError = wr;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);

    std::string cmd = "\"" + exe + "\" " + args;
    PROCESS_INFORMATION pi{};
    BOOL ok = CreateProcessA(nullptr, cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW,
                             env.empty() ? nullptr : (LPVOID)env.data(),
                             cwd.empty() ? nullptr : cwd.c_str(), &si, &pi);
    CloseHandle(wr);
    if (!ok) { CloseHandle(rd); out = "CreateProcess failed (" + std::to_string(GetLastError()) + ")."; return -1; }

    char buf[4096];
    DWORD n;
    while (ReadFile(rd, buf, sizeof(buf), &n, nullptr) && n) out.append(buf, n);
    CloseHandle(rd);
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess); CloseHandle(pi.hThread);
    return (int)code;
}

std::string EnvVar(const char* name)
{
    char* v = nullptr;
    size_t len = 0;
    if (_dupenv_s(&v, &len, name) == 0 && v) { std::string s(v); free(v); return s; }
    return {};
}

bool WriteFile(const std::string& path, const std::string& text)
{
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    if (!f) return false;
    f.write(text.data(), (std::streamsize)text.size());
    return (bool)f;
}
} // namespace

// Compiler detection runs vswhere, which takes a moment: it happens on a background thread (shared by
// every CppHook), so asking Available() from the UI never stalls a frame.
namespace
{
std::mutex g_compilerMutex;
std::string g_vcvars;                 // found vcvars64.bat
bool g_searching = false;
bool g_searched = false;              // at least one search finished
unsigned long long g_lastSearch = 0;  // when the last failed search finished (re-check after 5 s)

std::string SearchVcvars()
{
    std::string pf = EnvVar("ProgramFiles(x86)");
    if (pf.empty()) pf = EnvVar("ProgramFiles");
    std::string vswhere = pf + "\\Microsoft Visual Studio\\Installer\\vswhere.exe";
    if (GetFileAttributesA(vswhere.c_str()) == INVALID_FILE_ATTRIBUTES) return {};
    std::string install;
    RunExe(vswhere, "-latest -prerelease -products * "
                    "-requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 "
                    "-property installationPath", "", "", install);
    while (!install.empty() && (install.back() == '\r' || install.back() == '\n' || install.back() == ' '))
        install.pop_back();
    if (install.empty()) return {};
    std::string path = install + "\\VC\\Auxiliary\\Build\\vcvars64.bat";
    return GetFileAttributesA(path.c_str()) == INVALID_FILE_ATTRIBUTES ? std::string() : path;
}

void FinishSearch(const std::string& path)
{
    std::lock_guard<std::mutex> lock(g_compilerMutex);
    g_vcvars = path;
    g_searching = false;
    g_searched = true;
    g_lastSearch = GetTickCount64();
}
} // namespace

void CppHook::WarmUp()
{
    std::lock_guard<std::mutex> lock(g_compilerMutex);
    if (!g_vcvars.empty() || g_searching) return;
    if (g_searched && GetTickCount64() - g_lastSearch < 5000) return;
    g_searching = true;
    std::thread([] { FinishSearch(SearchVcvars()); }).detach();
}

bool CppHook::Searching()
{
    std::lock_guard<std::mutex> lock(g_compilerMutex);
    return g_searching && !g_searched;
}

bool CppHook::FindCompiler(std::string& vcvars, bool wait) const
{
    {
        std::lock_guard<std::mutex> lock(g_compilerMutex);
        if (!g_vcvars.empty()) { vcvars = g_vcvars; return true; }
    }
    if (wait)
    {
        // Worker threads only: search now (or wait for the search already running).
        bool running;
        { std::lock_guard<std::mutex> lock(g_compilerMutex); running = g_searching; if (!running) g_searching = true; }
        if (running)
            while ([] { std::lock_guard<std::mutex> l(g_compilerMutex); return g_searching; }()) Sleep(20);
        else FinishSearch(SearchVcvars());
        std::lock_guard<std::mutex> lock(g_compilerMutex);
        vcvars = g_vcvars;
        return !vcvars.empty();
    }
    WarmUp(); // not found (yet): look again in the background
    return false;
}

bool CppHook::Available(std::string& whyNot) const
{
    std::string vc;
    if (FindCompiler(vc)) return true;
    whyNot = Searching() ? "Looking for the Visual C++ compiler..."
                         : "No Visual C++ compiler was found. Install the free Visual Studio Build Tools with the "
                           "\"Desktop development with C++\" workload, then try again (no restart of x90 needed).";
    return false;
}

bool CppHook::EnsureEnv(std::string& error) const
{
    if (!m_envBlock.empty() && !m_clPath.empty()) return true;

    std::string vcvars;
    if (!FindCompiler(vcvars, true)) { error = "No Visual C++ compiler (cl.exe) was found."; return false; }

    // Run vcvars once and capture the resulting environment, so later builds skip it entirely.
    char comspec[MAX_PATH]; if (!GetEnvironmentVariableA("ComSpec", comspec, MAX_PATH)) strcpy_s(comspec, "cmd.exe");
    std::string out;
    RunExe(comspec, "/c \"\"" + vcvars + "\" >nul 2>&1 && set\"", "", "", out);

    std::string block;
    std::string path;
    size_t start = 0;
    while (start < out.size())
    {
        size_t nl = out.find('\n', start);
        std::string line = out.substr(start, nl == std::string::npos ? std::string::npos : nl - start);
        while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.pop_back();
        if (line.find('=') != std::string::npos)
        {
            block.append(line);
            block.push_back('\0');
            if (_strnicmp(line.c_str(), "PATH=", 5) == 0) path = line.substr(5);
        }
        if (nl == std::string::npos) break;
        start = nl + 1;
    }
    block.push_back('\0'); // terminating double-null
    if (path.empty()) { error = "vcvars did not produce a PATH (is the C++ workload installed?)."; return false; }

    // Find cl.exe on the toolchain PATH.
    size_t p = 0;
    while (p < path.size())
    {
        size_t semi = path.find(';', p);
        std::string dir = path.substr(p, semi == std::string::npos ? std::string::npos : semi - p);
        if (!dir.empty())
        {
            std::string cand = dir + (dir.back() == '\\' ? "" : "\\") + "cl.exe";
            if (GetFileAttributesA(cand.c_str()) != INVALID_FILE_ATTRIBUTES) { m_clPath = cand; break; }
        }
        if (semi == std::string::npos) break;
        p = semi + 1;
    }
    if (m_clPath.empty()) { error = "cl.exe was not found on the toolchain PATH."; return false; }

    m_envBlock.swap(block);
    return true;
}


bool CppHook::Attach(const Process& proc, std::string& error)
{
    if (m_block && m_pid == proc.Pid()) return true;
    Detach();
    m_pid = proc.Pid();

    m_process = OpenProcess(PROCESS_CREATE_THREAD | PROCESS_QUERY_INFORMATION | PROCESS_VM_OPERATION |
                                PROCESS_VM_WRITE | PROCESS_VM_READ,
                            FALSE, m_pid);
    if (!m_process) { error = "Could not open the target (error " + std::to_string(GetLastError()) + ")."; Detach(); return false; }

    wchar_t name[64];
    MappingName(m_pid, m_channel, name, 64);
    m_mapping = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, name);
    bool created = false;
    if (!m_mapping)
    {
        m_mapping = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE,
                                       (DWORD)(sizeof(Block) >> 32), (DWORD)(sizeof(Block) & 0xFFFFFFFF), name);
        created = (m_mapping != nullptr) && (GetLastError() != ERROR_ALREADY_EXISTS);
    }
    if (!m_mapping) { error = "Could not create the shared block."; Detach(); return false; }

    m_block = (Block*)MapViewOfFile(m_mapping, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(Block));
    if (!m_block) { error = "Could not map the shared block."; Detach(); return false; }
    if (created || m_block->magic != kMagic || m_block->version != kVersion)
    {
        memset(m_block, 0, sizeof(Block));
        m_block->magic = kMagic;
        m_block->version = kVersion;
    }

    char tmp[MAX_PATH];
    GetTempPathA(MAX_PATH, tmp);
    m_buildDir = std::string(tmp) + "memedit_cpphook\\" + std::to_string(m_pid) +
                 (m_channel ? "_" + std::to_string(m_channel) : std::string());
    CreateDirectoryA((std::string(tmp) + "memedit_cpphook").c_str(), nullptr);
    CreateDirectoryA(m_buildDir.c_str(), nullptr);
    return true;
}

void CppHook::Detach()
{
    if (m_thread.joinable()) m_thread.join();
    m_busy = false;
    {
        std::lock_guard<std::mutex> lock(m_resultMutex);
        m_haveResult = false;
    }
    if (m_block) { m_block->stop = 1; UnmapViewOfFile(m_block); m_block = nullptr; }
    if (m_mapping) { CloseHandle(m_mapping); m_mapping = nullptr; }
    if (m_process) { CloseHandle(m_process); m_process = nullptr; }
    m_pid = 0;
}

namespace
{
// cl output -> something readable: drop the echoed file name and linker chatter, and turn
// "user_7.cpp(12): error C2065: ..." into "line 12: error C2065: ...".
std::string TidyLog(const std::string& raw)
{
    std::string out;
    size_t start = 0;
    while (start < raw.size())
    {
        size_t nl = raw.find('\n', start);
        std::string line = raw.substr(start, nl == std::string::npos ? std::string::npos : nl - start);
        start = nl == std::string::npos ? raw.size() : nl + 1;
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        if (line.empty()) continue;
        if (line.rfind("user_", 0) == 0 && line.find(".cpp") != std::string::npos && line.find('(') == std::string::npos)
            continue; // cl echoes the source file name
        if (line.find("Creating library") != std::string::npos) continue;
        if (line.rfind("user_", 0) == 0)
        {
            size_t open = line.find(".cpp(");
            size_t close = open == std::string::npos ? std::string::npos : line.find("):", open);
            if (close != std::string::npos)
            {
                std::string pos = line.substr(open + 5, close - open - 5); // "12" or "12,5"
                size_t comma = pos.find(',');
                line = "line " + pos.substr(0, comma) + ":" + line.substr(close + 2);
            }
        }
        out += line + "\n";
    }
    return out;
}
} // namespace

int CppHook::FirstErrorLine(const std::string& log)
{
    size_t p = 0;
    while ((p = log.find("line ", p)) != std::string::npos)
    {
        if (p == 0 || log[p - 1] == '\n')
        {
            int n = atoi(log.c_str() + p + 5);
            size_t eol = log.find('\n', p);
            std::string l = log.substr(p, eol == std::string::npos ? std::string::npos : eol - p);
            if (n > 0 && l.find("error") != std::string::npos) return n;
        }
        p += 5;
    }
    return 0;
}

bool CppHook::Compile(const std::string& source, std::string& dllPath, std::string& log)
{
    if (!EnsureEnv(log)) return false;

    // Fresh headers + source for this build, so the build folder always matches the running tool.
    WriteFile(m_buildDir + "\\cpphook_ipc.h", cpphookembed::kCppHookIpcH);
    WriteFile(m_buildDir + "\\memhook.h", cpphookembed::kMemHookH);

    int n = ++m_build;
    std::string stem = m_buildDir + "\\user_" + std::to_string(n);
    std::string cpp = "user_" + std::to_string(n) + ".cpp";
    std::string dll = "user_" + std::to_string(n) + ".dll";
    if (!WriteFile(m_buildDir + "\\" + cpp, source)) { log = "Could not write the source file."; return false; }

    // cl.exe directly with the cached toolchain environment: no cmd, no window, no vcvars re-run.
    // /MT links the CRT statically, so the DLL loads in any target without the VC++ runtime DLLs.
    std::string args = "/nologo /LD /std:c++20 /EHsc /O1 /MT /W3 /I. /DMEMHOOK_CHANNEL=" + std::to_string(m_channel) +
                       " \"" + cpp + "\" "
                       "/Fe:\"" + dll + "\" /Fo:\"user_" + std::to_string(n) + ".obj\" "
                       "/link /INCREMENTAL:NO";
    std::string raw;
    RunExe(m_clPath, args, m_buildDir, m_envBlock, raw);
    log = TidyLog(raw);

    for (const char* ext : { ".obj", ".exp", ".lib" }) DeleteFileA((stem + ext).c_str());
    dllPath = m_buildDir + "\\" + dll;
    if (GetFileAttributesA(dllPath.c_str()) == INVALID_FILE_ATTRIBUTES)
    {
        if (log.empty()) log = "The compiler produced no DLL.";
        return false;
    }
    return true;
}

bool CppHook::Inject(const std::string& dll, std::string& error)
{
    std::wstring wdll(dll.begin(), dll.end());
    SIZE_T bytes = (wdll.size() + 1) * sizeof(wchar_t);
    void* remote = VirtualAllocEx(m_process, nullptr, bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!remote) { error = "VirtualAllocEx failed in the target."; return false; }
    if (!WriteProcessMemory(m_process, remote, wdll.c_str(), bytes, nullptr))
    {
        error = "WriteProcessMemory failed in the target.";
        VirtualFreeEx(m_process, remote, 0, MEM_RELEASE);
        return false;
    }
    auto loadLib = (LPTHREAD_START_ROUTINE)GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "LoadLibraryW");
    HANDLE th = CreateRemoteThread(m_process, nullptr, 0, loadLib, remote, 0, nullptr);
    if (!th)
    {
        error = "CreateRemoteThread failed (error " + std::to_string(GetLastError()) + ").";
        VirtualFreeEx(m_process, remote, 0, MEM_RELEASE);
        return false;
    }
    bool finished = WaitForSingleObject(th, 10000) == WAIT_OBJECT_0;
    DWORD code = 0;
    GetExitCodeThread(th, &code);
    CloseHandle(th);
    if (finished) VirtualFreeEx(m_process, remote, 0, MEM_RELEASE); // else the loader may still read it
    if (!finished) { error = "The target did not finish loading the DLL (is it frozen or paused in a debugger?)."; return false; }
    if (!code) { error = "LoadLibrary failed inside the target (blocked by the game, or a missing dependency)."; return false; }
    return true;
}

bool CppHook::StartApply(const Process& proc, const std::vector<uint64_t>& trampolines, const std::string& source,
                         std::string& error)
{
    if (m_busy) { error = "A build is already running."; return false; }
    if (!Attach(proc, error)) return false;
    if (m_thread.joinable()) m_thread.join();
    {
        std::lock_guard<std::mutex> lock(m_resultMutex);
        m_haveResult = false;
    }
    m_busy = true;
    m_stage = "Compiling";
    m_thread = std::thread(&CppHook::ApplyWorker, this, trampolines, source);
    return true;
}

void CppHook::ApplyWorker(std::vector<uint64_t> trampolines, std::string source)
{
    std::string log;
    std::vector<uint64_t> thunks;
    bool ok = false;
    auto finish = [&]() {
        std::lock_guard<std::mutex> lock(m_resultMutex);
        m_resultOk = ok;
        m_resultLog = log;
        m_resultThunks = thunks;
        m_haveResult = true;
        m_busy = false;
        m_stage = "";
    };

    std::string dll;
    if (!Compile(source, dll, log)) { finish(); return; }

    // Publish each slot's trampoline (and the count) before the DLL arms itself.
    uint32_t n = (uint32_t)std::min<size_t>(trampolines.size(), cpphookipc::kMaxSites);
    while (n && !trampolines[n - 1]) n--;
    for (uint32_t i = 0; i < cpphookipc::kMaxSites; i++) m_block->trampolines[i] = i < n ? trampolines[i] : 0;
    m_block->siteCount = n;

    m_stage = "Injecting";
    uint32_t oldGen = m_block->loadGen;
    m_block->ready = 0;
    m_block->stop = 0;
    std::string err;
    if (!Inject(dll, err)) { log += err; finish(); return; }

    for (int i = 0; i < 400 && m_block->loadGen == oldGen; i++) Sleep(10);
    if (m_block->loadGen == oldGen)
    {
        log += "The injected DLL did not start inside the target.";
        finish();
        return;
    }
    for (int i = 0; i < 200 && !m_block->ready; i++) Sleep(10);
    thunks.assign(n, 0);
    for (uint32_t i = 0; i < n; i++) thunks[i] = m_block->onCallThunks[i];
    ok = true;
    finish();
}

bool CppHook::FinishApply(bool& ok, std::string& log, std::vector<uint64_t>& thunks)
{
    std::lock_guard<std::mutex> lock(m_resultMutex);
    if (!m_haveResult) return false;
    m_haveResult = false;
    ok = m_resultOk;
    log.swap(m_resultLog);
    thunks.swap(m_resultThunks);
    return true;
}

bool CppHook::StartRun(const std::string& args, std::string& error)
{
    if (!m_block || !m_block->ready) { error = "No build is loaded yet: Compile & Apply first (F5)."; return false; }
    if (Running()) { error = "OnRun is still running from last time."; return false; }
    strncpy_s(m_block->args, args.c_str(), _TRUNCATE);
    m_block->runGen = m_block->runGen + 1;
    return true;
}

void CppHook::DrainOutput(std::string& out)
{
    if (!m_block || !m_block->logLen) return;
    if (InterlockedCompareExchange(&m_block->logLock, 1, 0) != 0) return; // busy: next frame
    uint32_t n = m_block->logLen;
    if (n > cpphookipc::kLogMax) n = cpphookipc::kLogMax;
    out.append(m_block->log, m_block->log + n);
    m_block->logLen = 0;
    uint32_t dropped = m_block->logDropped;
    m_block->logDropped = 0;
    InterlockedExchange(&m_block->logLock, 0);
    if (dropped) out += "[" + std::to_string(dropped) + " bytes of output dropped: printing faster than the window reads]\n";
}
