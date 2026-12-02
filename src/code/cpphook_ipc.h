#pragma once
// Shared memory layout for the C++ hook runner. The host (x90) compiles the user's C++ into a
// DLL, injects it, and both sides talk through one named file mapping (keyed by the target pid).
//
// Before injecting, the host installs a detour for every HOOK("expr") in the source and publishes,
// per site, the expression text and where its stolen code lives. The injected DLL, from a worker
// thread it starts in DllMain:
//   - matches each site's `expr` to the HOOK with the same text, builds a thunk for it into `thunks`,
//     bumps `loadGen`, sets `ready`,
//   - polls `runGen`; when the host bumps it, runs OnRun(args) and echoes `runGen` into `runAck`.
// Print() (from a hook on any target thread, or OnRun) appends to `log` under `logLock`; the host
// drains it every frame, so output shows up live. Watch(name, value) keeps the latest value of each
// name in `watches`, which the host shows as a live table.
//
// Both sides include this header, so keep it a plain C-compatible POD with a fixed layout.
#include <cstdint>
#include <cwchar>

namespace cpphookipc
{
constexpr uint32_t kMagic = 0x4b48504a;   // 'JPHK'
constexpr uint32_t kVersion = 5;
constexpr uint32_t kArgsMax = 4096;
constexpr uint32_t kLogMax = 1u << 16;
constexpr uint32_t kMaxSites = 16;         // HOOK()s per script
constexpr uint32_t kExprMax = 128;         // longest HOOK("...") expression
constexpr uint32_t kMaxWatches = 32;

// One Watch() name and its latest value.
struct Watch
{
    char name[32];                 // set once when the slot is claimed (under logLock)
    volatile uint32_t type;        // 1 int, 2 unsigned, 3 floating, 4 bool, 5 pointer
    uint32_t _pad;
    volatile uint64_t bits;        // the value (a double's bits for type 3)
    volatile uint64_t updates;     // times it was set
};

// One hooked address, as published by the host.
struct Site
{
    char expr[kExprMax];           // the HOOK("...") text, exactly as written in the source
    uint64_t address;              // the hooked instruction
    uint64_t trampoline;           // runs the hooked instruction (and the rest of the stolen code), then continues
    uint64_t skipTo;               // runs the stolen code AFTER the hooked instruction, then continues
};

struct Block
{
    uint32_t magic;
    uint32_t version;
    volatile uint32_t loadGen;     // DLL bumps this each time a fresh build publishes itself
    volatile uint32_t ready;       // DLL sets 1 once its worker is live
    volatile uint32_t siteCount;   // host: entries of `sites` in use
    volatile uint32_t stop;        // host sets 1 to make the worker exit
    Site sites[kMaxSites];         // host -> DLL
    volatile uint64_t thunks[kMaxSites];      // DLL: where site i's detour should jump (0 = no matching HOOK)
    volatile int64_t hits[kMaxSites];         // DLL: times each site fired since the last build
    volatile uint32_t runGen;      // host bumps to request a manual OnRun
    volatile uint32_t runAck;      // DLL copies runGen here when that run has finished
    volatile long logLock;         // spinlock over logLen/log (0 free, 1 held)
    volatile uint32_t logLen;      // bytes of `log` not yet drained by the host
    volatile uint32_t logDropped;  // bytes dropped because the host had not drained in time
    volatile uint32_t watchCount;  // DLL: slots of `watches` in use (claimed under logLock)
    Watch watches[kMaxWatches];
    char args[kArgsMax];           // host -> DLL: the params typed in the window
    char log[kLogMax];             // DLL -> host: Print() output
};

// "Local\\x90_cpphook5_<pid>" for the C++ Hooks window (channel 0), "..._<pid>_<channel>" for each
// cheat-table script, so every script has its own block and DLL. Both sides derive the same name.
// The layout version is in the name, so a target still holding an older block never gets mixed up.
inline void MappingName(uint32_t pid, uint32_t channel, wchar_t* out, size_t count)
{
    if (channel) swprintf(out, count, L"Local\\x90_cpphook5_%u_%u", pid, channel);
    else swprintf(out, count, L"Local\\x90_cpphook5_%u", pid);
}
} // namespace cpphookipc
