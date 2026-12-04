#pragma once
#include "core/target.h"
#include "code/cpphook_ipc.h"

#include <windows.h>
#include <atomic>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

// Compiles the C++ you type in the "C++ Hooks" window into a DLL, injects it into the target, and
// bridges to it through a shared-memory block (cpphook_ipc.h). Each HOOK("address") { ... } in the
// source runs on every hit of that address; OnRun runs when you press Run. Recompiling hot-swaps them.
//
// Building and injecting run on a background thread, so the UI never waits on the compiler.
class CppHook
{
public:
    // A HOOK("expr") found in a source file.
    struct HookDecl { std::string expr; int line = 0; };
    // Every HOOK("...") in `source`, in order, skipping comments and other string literals. False
    // (with "line N: ...") when one is malformed or two name the same text.
    static bool ParseHooks(const std::string& source, std::vector<HookDecl>& out, std::string& error);

    // A hooked address handed to a build: the detour's code-cave entry points for that HOOK.
    struct Site
    {
        std::string expr;
        uint64_t address = 0, trampoline = 0, skipTo = 0;
        uint32_t flags = 0;
        uint64_t cave = 0;             // the detour's cave, and the bytes its jump replaced: published in the
        std::vector<uint8_t> original; // shared block so a later x90 can take the hook over
    };

    // Channel 0 is the C++ Hooks window; each cheat-table script uses its own (see MappingName).
    explicit CppHook(uint32_t channel = 0) : m_channel(channel) {}
    // x90 closing: let go of the game but leave the script running in it (see Release).
    ~CppHook() { Release(); }
    uint32_t Channel() const { return m_channel; }

    bool Available(std::string& whyNot) const; // is a C++ compiler (cl.exe via vswhere) reachable? Never blocks.
    static void WarmUp();    // start looking for the compiler in the background (x90 calls it at startup)
    static bool Searching(); // the first search hasn't finished yet
    // The compiler's own header folders (MSVC, then the Windows SDK's ucrt / um / shared / winrt),
    // ';'-separated, for the editor's completion. "" until the compiler has been found. Never blocks.
    static std::string SystemIncludeDirs();
    // Where to get it: the free Build Tools installer (pick "Desktop development with C++").
    static constexpr const char* kBuildToolsUrl = "https://visualstudio.microsoft.com/visual-cpp-build-tools/";

    // Opens the target and creates the shared block. Safe to call repeatedly for the same pid.
    bool Attach(const Process& proc, std::string& error);
    void Detach();  // stops the script's command loop (its HOOKs are removed by the caller) and lets go
    void Release(); // lets go but leaves the script running in the game, for a later x90 to pick up
    // Is a script from an earlier x90 still loaded in `pid` on this channel (block ready, a build loaded)?
    static bool LiveInGame(DWORD pid, uint32_t channel);
    bool Attached() const { return m_block != nullptr; }
    DWORD Pid() const { return m_pid; }

    // Starts compile + inject in the background, with one site per HOOK (already detoured, in the
    // order ParseHooks returned them). Poll with FinishApply each frame.
    bool StartApply(const Process& proc, const std::vector<Site>& sites, const std::string& source,
                    std::string& error);
    // Compile only, to check the code: nothing is injected and no process is needed. Finishes through
    // FinishApply like a build; CheckOnly() tells the two apart.
    bool StartCompile(const std::string& source, std::string& error);
    bool CheckOnly() const { return m_checkOnly; }
    bool Busy() const { return m_busy.load(); }
    const char* Stage() const { return m_stage.load(); } // what the background build is doing
    // Once a build finishes: returns true (once) with its result. thunks[i] is where site i's detour
    // should now jump (0 = leave it on its trampoline). `log` is tidy compiler output on failure.
    bool FinishApply(bool& ok, std::string& log, std::vector<uint64_t>& thunks);

    // Asks the loaded build to run OnRun(args). Output arrives through DrainOutput.
    bool StartRun(const std::string& args, std::string& error);
    bool Running() const { return m_block && m_block->runAck != m_block->runGen; }

    // Appends new Print() output from the target (non-blocking; skips a frame if the target holds the lock).
    void DrainOutput(std::string& out);
    // The loaded build's Watch() values, in the order first set.
    struct WatchValue { std::string name, text; uint32_t type = 0; uint64_t bits = 0, updates = 0; };
    std::vector<WatchValue> Watches() const;
    int64_t Hits(int slot) const { return m_block && slot >= 0 && slot < (int)cpphookipc::kMaxSites ? m_block->hits[slot] : 0; }
    uint32_t LoadGen() const { return m_block ? m_block->loadGen : 0; }
    bool Loaded() const { return m_block && m_block->ready; }
    const std::string& BuildDir() const { return m_buildDir; }
    cpphookipc::Block* SharedBlock() const { return m_block; }

    // First "line N:" in a tidied compiler log, or 0.
    static int FirstErrorLine(const std::string& log);

    // Extra folders and libraries for every build, ';'-separated (Settings > C++ Hooks). The common
    // Windows libraries (user32, gdi32, ...) are always linked, and %APPDATA%\x90\include and \lib are
    // always searched.
    struct BuildOptions { std::string includeDirs, libDirs, libs; bool warnings = true; }; // warnings off: /W0
    static void SetBuildOptions(const BuildOptions& o);
    static BuildOptions GetBuildOptions();

private:
    void ApplyWorker(std::vector<Site> sites, std::string source);
    bool Compile(const std::string& source, std::string& dllPath, std::string& log);
    bool FindCompiler(std::string& vcvars, bool wait = false) const; // wait: worker threads only
    bool EnsureEnv(std::string& error) const; // cache the toolchain env + cl.exe path (once)

    uint32_t m_channel = 0;
    DWORD m_pid = 0;
    HANDLE m_process = nullptr;
    HANDLE m_mapping = nullptr;
    cpphookipc::Block* m_block = nullptr;
    std::string m_buildDir;
    int m_build = 0;
    mutable std::string m_envBlock; // VAR=VAL\0...\0 from vcvars, reused for every build
    mutable std::string m_clPath;   // full path to cl.exe

    std::thread m_thread;
    std::atomic<bool> m_busy{ false };
    std::atomic<const char*> m_stage{ "" };
    std::mutex m_resultMutex;
    bool m_haveResult = false;
    bool m_checkOnly = false; // the running / last finished job was StartCompile
    bool m_resultOk = false;
    std::string m_resultLog;
    std::vector<uint64_t> m_resultThunks;
};
