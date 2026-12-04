#pragma once
#include "core/target.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

// The offsets a path must end with, LAST FIRST: [0] is the offset added at the very end (the 0x48 of the
// instruction [rcx+0x48] that writes the value), [1] the one before it, and so on. An empty entry
// accepts any offset at that level. A path needs at least size() offsets to match.
using EndOffsets = std::vector<std::optional<int64_t>>;

// As the user types it, in path order (the same order as the path shows): "8, 18" = ...+8]+18,
// "-20, ?, 2C" = ...-20]+any]+2C. Hex, optional sign and 0x; "?" or "*" for any offset.
bool ParseEndOffsets(const std::string& text, EndOffsets& out, std::string& error);
std::string FormatEndOffsets(const EndOffsets& ends);

// A multi-level pointer path that resolves to a target:
//     [[[base]+off0]+off1]...+offLast
// The base is a slot whose address is stable across restarts: inside a module image ("game.exe"+1F08,
// the module may load elsewhere but the offset into it stays), or near the top of a thread's stack
// (THREADSTACK0-1A8, the n-th thread's stack top minus a fixed amount). Absolute bases only come from
// old files and are only meaningful in the run of the game that produced them.
struct PointerChain
{
    enum class Base : uint8_t { Module, ThreadStack, Absolute };
    Base kind = Base::Module;
    std::string module;            // Base::Module: module name ("game.exe")
    int thread = 0;                // Base::ThreadStack: index into the thread list (creation order)
    int64_t baseOffset = 0;        // from the module base (>= 0) or from the stack top (< 0)
    uint64_t base = 0;             // absolute address of the base slot, at the scan / last rescan
    std::vector<int64_t> offsets;  // forward order: [base]+off0, then +off1, ... the last one is added, not read
    uint64_t resolved = 0;         // where the path led at the scan / last rescan (0 = not checked yet)

    bool Static() const { return kind != Base::Absolute; }
    // True when the offsets end with `ends` (see EndOffsets); always true for an empty `ends`.
    bool EndsWith(const EndOffsets& ends) const;
    // "game.exe+1F08", "THREADSTACK0-1A8" or "7FF6A0001000"
    std::string BaseText() const;
    // An expression EvaluateAddress understands, for the address list / cheat table:
    //   [["game.exe"+1F08]+10]+48     [THREADSTACK0-1A8]+20
    std::string Expression() const;
};

struct PointerScanOptions
{
    uint64_t target = 0;
    int maxDepth = 5;                // pointer reads per path; depth 1 = [base]+off
    uint64_t maxOffset = 0x1000;     // largest offset added at each level
    bool allowNegative = false;      // also offsets down to -maxOffset (pointers into the middle of an object)
    // Paths must end with these offsets (last first; e.g. the last one known from the instruction that
    // writes the value, the 0x48 in [rcx+0x48]). Each given level is searched with that one offset
    // instead of the whole window, so the search is pruned from the target up: much faster, far fewer
    // junk paths. Static slots closer to the target than ends.size() reads are walked through, not
    // treated as bases (a path that short can't end with every given offset).
    EndOffsets endOffsets;
    size_t maxResults = 100000;      // paths kept (shortest first); the total is still counted

    // Bases
    bool threadStacks = false;       // also accept slots near the top of a thread's stack as bases
    int stackThreads = 4;            // ... of the first N threads (main thread first)
    uint64_t stackSize = 0x1000;     // ... within this many bytes of the stack top
    // A path is not continued through a static slot: [["game.exe"+A]+8]+10 where "game.exe"+A points into
    // the module is just a longer spelling of a shorter static path. Off = every path, many more of them.
    bool stopAtStatic = true;

    // Memory
    bool skipCode = true;            // read-only code pages neither hold nor are pointed to by chain links
    bool includeMapped = false;      // also look for pointers in mapped (file / shared) memory
    bool pauseTarget = false;        // suspend the game while its memory is read: one consistent snapshot
    uint64_t maxNodes = 60000000;    // safety cap on the search tree (16 bytes each); deeper levels stop there
};

// What the last scan found, for the UI.
struct PointerScanStats
{
    uint64_t mapSize = 0;            // pointers in the snapshot
    uint64_t bytesRead = 0;
    std::vector<uint64_t> levelNodes;// slots that reach the target in exactly k reads (index k-1)
    int depthReached = 0;            // < maxDepth when the node cap stopped the search
    double totalPaths = 0;           // every path within the limits (can exceed maxResults by far)
    uint64_t kept = 0;               // paths collected (<= maxResults)
    uint64_t droppedLive = 0;        // collected but no longer resolving when checked against the live game
    bool truncatedResults = false;   // more paths than maxResults
    bool truncatedNodes = false;     // node cap hit
    bool paused = false;             // the snapshot was taken with the game suspended
    int threadStacks = 0;            // stacks used as bases
};

// Finds pointer paths to an address: snapshot every pointer in the target, then walk backwards one
// level at a time ("which slots point near an address that reaches the target in k-1 reads?") up to the
// static slots, and collect the paths shortest first. Every path is re-checked against the live game.
class PointerScanner
{
public:
    ~PointerScanner();

    // Scans the process `proc` is attached to. The scan opens its own handle, so the caller may detach
    // while it runs (it is better to Cancel first).
    bool Start(const Process& proc, const PointerScanOptions& opts, std::string& error);
    // Background rescan: re-resolves every path in the live process (modules and thread stacks
    // re-anchored to where they are now) and keeps those whose end address passes `keep`. `keep` runs on
    // worker threads, so it must only capture by value and use the Process it is given.
    // A non-empty `ends` also drops every path that doesn't end with those offsets (checked first, so
    // those paths aren't even read).
    using Keep = std::function<bool(const Process& proc, uint64_t resolved)>;
    bool StartRescan(const Process& proc, Keep keep, std::string& error, uint64_t newTarget = 0,
                     const EndOffsets& ends = {});
    // Convenience: keep the paths that now lead exactly to newTarget.
    bool StartRescanAddress(const Process& proc, uint64_t newTarget, std::string& error, const EndOffsets& ends = {});

    void Cancel();
    // Call once per frame. Returns true on the frame a job (scan or rescan) finished and its results
    // were committed; Busy() turns false on that same frame.
    bool Update();
    void Reset();                    // cancel, wait, and forget every result

    bool Busy() const { return m_busy; }
    bool LastWasRescan() const { return m_lastWasRescan; }
    float Progress() const;
    std::string Phase() const;
    double LastDurationMs() const { return m_lastMs; }
    const std::string& LastError() const { return m_lastError; }

    const std::vector<PointerChain>& Results() const { return m_results; }
    // Bumped every time Results() changes (scan, rescan, load, reset), so views can re-sync.
    uint64_t Generation() const { return m_generation; }
    const PointerScanStats& Stats() const { return m_stats; }
    uint64_t PointerMapSize() const { return m_stats.mapSize; }
    uint64_t LastTarget() const { return m_lastTarget; }
    size_t RescanBefore() const { return m_rescanBefore; }
    // The ending every current path is known to have: the scan's, narrowed by rescans, or from a file.
    const EndOffsets& Ends() const { return m_ends; }

    // Synchronous rescans on the calling thread (small lists, tests).
    size_t Filter(const Process& proc, uint64_t newTarget, const EndOffsets& ends = {});
    size_t FilterWhere(const Process& proc, const Keep& keep, const EndOffsets& ends = {});

    // The paths as a text file, to check them again after the game or x90 restarted.
    bool Save(const std::wstring& path, std::string& error) const;
    bool Load(const std::wstring& path, std::string& error);

    // Re-resolve one path in `proc` (re-anchoring its base). False when a read fails or a module /
    // thread is gone. `base` receives the base slot's current address.
    static bool Resolve(const Process& proc, const PointerChain& ch, uint64_t& resolved, uint64_t* base = nullptr,
                        const std::vector<uint64_t>* stackTops = nullptr);

private:
    void Run(DWORD pid, PointerScanOptions opts);
    void RunRescan(DWORD pid, std::vector<PointerChain> chains, Keep keep, EndOffsets ends);
    void SetPhase(const std::string& p);
    void Finish(std::unique_ptr<std::vector<PointerChain>> res, const PointerScanStats* stats, double ms,
                const std::string& error, uint64_t target);

    std::vector<PointerChain> m_results;
    PointerScanStats m_stats;
    EndOffsets m_ends;
    uint64_t m_lastTarget = 0;
    uint64_t m_generation = 0;
    size_t m_rescanBefore = 0;
    bool m_lastWasRescan = false;

    std::atomic<bool> m_busy{ false };
    std::atomic<bool> m_cancel{ false };
    std::atomic<uint64_t> m_done{ 0 };
    std::atomic<uint64_t> m_total{ 1 };

    std::thread m_thread;
    double m_lastMs = 0;
    std::string m_lastError;

    mutable std::mutex m_mutex;      // guards everything below
    std::string m_phase;
    bool m_jobRescan = false;
    bool m_pendingReady = false;
    std::unique_ptr<std::vector<PointerChain>> m_pending;
    PointerScanStats m_pendingStats;
    bool m_pendingHasStats = false;
    std::string m_pendingError;
    double m_pendingMs = 0;
    uint64_t m_pendingTarget = 0;
    EndOffsets m_pendingEnds;        // the job's ending (scan options or rescan filter)
    bool m_pendingHasEnds = false;   // a scan always sets it; a rescan only when it filtered by an ending
};
