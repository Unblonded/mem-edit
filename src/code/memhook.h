// memhook.h - the ABI x90 compiles your C++ against for the "C++ Hooks" window.
//
// You write up to two functions; both are optional:
//
//   void OnCall(int site, Regs* r)  runs every time hook site `site` is reached, INSIDE the target,
//                               on whatever thread got there. r holds the registers at that point
//                               (at a function entry: rcx/rdx/r8/r9 = integer args 1-4, xmm[0..3] =
//                               float/double args 1-4). Edit them and they are written back before
//                               the original code runs. Set r->skipOriginal = 1 to return to the
//                               caller straight away instead (at a function entry, r->rax is then
//                               the return value). A crash in OnCall is caught and reported; the
//                               original code still runs.
//
//   void OnRun(const char* a)   runs each time you press Run (F6), with the params box as `a`.
//
// Helpers: Print(fmt, ...) writes to the window's output live, from any thread; Watch("hp", value)
// shows the latest value of a variable in the window's Watch table (numbers, bools, pointers - cheap
// enough to call on every hit); Read<T>(addr) /
// Write<T>(addr, v) touch the target's memory safely; OriginalAt(site) is the call-original address
// of a site (Original == OriginalAt(0)), called through Fn<>: Fn<int(int, int)>(Original)(2, 3).
//
// This header is generated next to your code; you don't edit it.
#pragma once
#include <windows.h>
#include <cstdint>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <vector>
#include <initializer_list>
#include <type_traits>
#include "cpphook_ipc.h"

namespace memhook
{
union Xmm
{
    uint64_t u;  // raw low 64 bits
    double d;    // as a double argument / return
    float f;     // as a float argument / return
};

struct Regs
{
    uint64_t rax, rcx, rdx, rbx, rbp, rsi, rdi;
    uint64_t r8, r9, r10, r11, r12, r13, r14, r15;
    uint64_t rflags;
    uint64_t skipOriginal; // set non-zero to return to the caller instead of running the original
    uint64_t rsp;          // read-only: rsp at the hook site ([rsp] = return address at an entry)
    Xmm xmm[4];            // xmm0-3 low halves (float/double args 1-4; xmm0 = float return value)
};

inline cpphookipc::Block* g_block = nullptr;
inline uint32_t g_loadGen = 0; // this build's loadGen: once a newer build claims the block, stop writing Watch()
inline uint64_t Original = 0; // site 0's call-original address; cast with Fn<>
inline uint64_t OriginalAt(int site)
{
    return (g_block && site >= 0 && site < (int)cpphookipc::kMaxSites) ? g_block->trampolines[site] : 0;
}

template <class Sig> inline Sig* Fn(uint64_t addr) { return reinterpret_cast<Sig*>(addr); }

// Appends to the window's output. Safe from any thread: a tiny spinlock guards the shared buffer.
inline void Print(const char* fmt, ...)
{
    cpphookipc::Block* b = g_block;
    if (!b) return;
    char line[2048];
    va_list ap; va_start(ap, fmt);
    int n = _vsnprintf_s(line, sizeof(line), _TRUNCATE, fmt, ap);
    va_end(ap);
    if (n < 0) n = (int)strlen(line);
    while (InterlockedCompareExchange(&b->logLock, 1, 0) != 0) YieldProcessor();
    uint32_t off = b->logLen;
    if (off + (uint32_t)n <= cpphookipc::kLogMax)
    {
        memcpy(b->log + off, line, n);
        b->logLen = off + n;
    }
    else b->logDropped += (uint32_t)n;
    InterlockedExchange(&b->logLock, 0);
}

// The Watch slot for `name`, claimed on first use (nullptr once all of them are taken).
inline cpphookipc::Watch* WatchSlot(const char* name)
{
    using namespace cpphookipc;
    Block* b = g_block;
    if (!b || !name || !*name || b->loadGen != g_loadGen) return nullptr;
    auto find = [&]() -> Watch* {
        uint32_t n = b->watchCount;
        if (n > kMaxWatches) n = kMaxWatches;
        for (uint32_t i = 0; i < n; i++)
            if (!strncmp(b->watches[i].name, name, sizeof(b->watches[i].name) - 1)) return &b->watches[i];
        return nullptr;
    };
    if (Watch* w = find()) return w;
    while (InterlockedCompareExchange(&b->logLock, 1, 0) != 0) YieldProcessor();
    Watch* w = find(); // another thread may have claimed it meanwhile
    if (!w && b->watchCount < kMaxWatches)
    {
        w = &b->watches[b->watchCount];
        strncpy_s(w->name, name, _TRUNCATE);
        w->type = 0;
        w->updates = 0;
        MemoryBarrier();
        b->watchCount = b->watchCount + 1;
    }
    InterlockedExchange(&b->logLock, 0);
    return w;
}

// Shows `v` under `name` in the window's Watch table, live.
template <class T> inline void Watch(const char* name, T v)
{
    cpphookipc::Watch* w = WatchSlot(name);
    if (!w) return;
    uint64_t bits = 0;
    uint32_t type;
    if constexpr (std::is_same_v<T, bool>) { type = 4; bits = v ? 1 : 0; }
    else if constexpr (std::is_floating_point_v<T>) { type = 3; double d = (double)v; memcpy(&bits, &d, 8); }
    else if constexpr (std::is_pointer_v<T>) { type = 5; bits = (uint64_t)(uintptr_t)v; }
    else if constexpr (std::is_signed_v<T>) { type = 1; bits = (uint64_t)(int64_t)v; }
    else { type = 2; bits = (uint64_t)v; }
    w->bits = bits;
    w->type = type;
    InterlockedIncrement64((volatile LONG64*)&w->updates);
}

template <class T> inline T Read(uint64_t addr)
{
    T v{};
    __try { v = *reinterpret_cast<T*>(addr); } __except (EXCEPTION_EXECUTE_HANDLER) { v = T{}; }
    return v;
}
template <class T> inline void Write(uint64_t addr, T v)
{
    DWORD old;
    if (VirtualProtect((void*)addr, sizeof(T), PAGE_EXECUTE_READWRITE, &old))
    {
        __try { *reinterpret_cast<T*>(addr) = v; } __except (EXCEPTION_EXECUTE_HANDLER) {}
        VirtualProtect((void*)addr, sizeof(T), old, &old);
    }
}
} // namespace memhook

// User entry points. /alternatename makes each optional: if you don't define it, it falls back to an
// empty default, and x90 only arms the per-call hook when you actually wrote OnCall.
extern "C" void OnCall(int site, memhook::Regs* r);
extern "C" void OnRun(const char* args);
extern "C" void memhook_DefaultOnCall(int, memhook::Regs*) {}
extern "C" void memhook_DefaultOnRun(const char*) {}
#pragma comment(linker, "/alternatename:OnCall=memhook_DefaultOnCall")
#pragma comment(linker, "/alternatename:OnRun=memhook_DefaultOnRun")
// Cheat-table C++ scripts: OnEnable() / OnDisable() run when the script is switched on / off.
extern "C" void OnEnable();
extern "C" void OnDisable();
extern "C" void memhook_DefaultOnToggle() {}
#pragma comment(linker, "/alternatename:OnEnable=memhook_DefaultOnToggle")
#pragma comment(linker, "/alternatename:OnDisable=memhook_DefaultOnToggle")
#ifndef MEMHOOK_CHANNEL
#define MEMHOOK_CHANNEL 0 // x90 passes /DMEMHOOK_CHANNEL=<n> for cheat-table scripts
#endif

namespace memhook
{
inline volatile long g_crashed[cpphookipc::kMaxSites];

static int CrashFilter(unsigned code, int site)
{
    if (InterlockedExchange(&g_crashed[site], 1) == 0)
        Print("[site %d: exception 0x%08X in OnCall - your code was skipped, the original still ran. "
              "Reported once per build.]\n", site, code);
    return EXCEPTION_EXECUTE_HANDLER;
}

// What every thunk calls: counts the hit and runs OnCall behind an exception guard.
extern "C" inline void memhook_Dispatch(int site, Regs* r)
{
    if (g_block) InterlockedIncrement64(&g_block->hits[site]);
    const Regs before = *r; // a crash undoes any edits made before it
    __try { OnCall(site, r); }
    __except (CrashFilter(GetExceptionCode(), site)) { *r = before; }
}

// Builds the executable thunk a hook site jumps to (MSVC x64 has no naked functions, so it is machine
// code). It: keeps a frame in rbp and aligns rsp to 16 (sites can be mid-function); saves the GP
// registers, flags and xmm0-5 (OnCall may clobber the volatile ones); calls Dispatch(site, &regs);
// writes back the edited registers; then either tail-jumps to `trampoline` (stolen code + jump back)
// or, with skipOriginal, returns to the caller. Flags are restored last so nothing clobbers them.
inline void* BuildThunk(int site, uint64_t trampoline)
{
    if ((void*)&OnCall == (void*)&memhook_DefaultOnCall || !trampoline) return nullptr;

    std::vector<uint8_t> b;
    auto emit = [&](std::initializer_list<uint8_t> xs) { for (uint8_t x : xs) b.push_back(x); };
    auto imm32 = [&](uint32_t v) { for (int i = 0; i < 4; i++) b.push_back((uint8_t)(v >> (8 * i))); };
    auto imm64 = [&](uint64_t v) { for (int i = 0; i < 8; i++) b.push_back((uint8_t)(v >> (8 * i))); };
    // [rsp+disp32] operand with `reg` in the modrm reg field
    auto rspMem = [&](int reg, int disp) { b.push_back((uint8_t)(0x84 | ((reg & 7) << 3))); b.push_back(0x24); imm32((uint32_t)disp); };
    auto store = [&](int reg, int disp) { b.push_back((uint8_t)(0x48 | (reg >= 8 ? 4 : 0))); b.push_back(0x89); rspMem(reg, disp); };
    auto load = [&](int reg, int disp) { b.push_back((uint8_t)(0x48 | (reg >= 8 ? 4 : 0))); b.push_back(0x8B); rspMem(reg, disp); };
    auto xmmSave = [&](int x, int disp) { emit({ 0x0F, 0x11 }); rspMem(x, disp); };        // movups [rsp+d], xmmX
    auto xmmLoad = [&](int x, int disp) { emit({ 0x0F, 0x10 }); rspMem(x, disp); };        // movups xmmX, [rsp+d]
    auto xmmLow = [&](int x, int disp) { emit({ 0x66, 0x0F, 0xD6 }); rspMem(x, disp); };   // movq [rsp+d], xmmX

    enum { rax = 0, rcx = 1, rdx = 2, rbx = 3, rbp = 5, rsi = 6, rdi = 7,
           r8 = 8, r9 = 9, r10 = 10, r11 = 11, r12 = 12, r13 = 13, r14 = 14, r15 = 15 };
    // Frame: [0,0x20) shadow space | Regs at R (0xB0 bytes) | xmm0-5 save area at X | total 0x130.
    const int R = 0x20, X = R + 0xB0, frame = 0x130;
    auto reg = [&](int i) { return R + i * 8; }; // Regs slot i (struct order)
    const int O_flags = reg(15), O_skip = reg(16), O_rsp = reg(17), O_xmm = reg(18);
    const int gpr[] = { rax, rcx, rdx, rbx, rbp, rsi, rdi, r8, r9, r10, r11, r12, r13, r14, r15 };

    emit({ 0x55 });                                    // push rbp
    emit({ 0x48, 0x89, 0xE5 });                        // mov rbp, rsp
    emit({ 0x48, 0x83, 0xE4, 0xF0 });                  // and rsp, -16
    emit({ 0x48, 0x81, 0xEC }); imm32(frame);          // sub rsp, frame
    for (int i = 0; i < 15; i++) if (gpr[i] != rbp) store(gpr[i], reg(i));
    emit({ 0x48, 0x8B, 0x45, 0x00 }); store(rax, reg(4));   // regs.rbp = saved rbp ([rbp])
    emit({ 0x48, 0x8D, 0x45, 0x08 }); store(rax, O_rsp);    // regs.rsp = rbp + 8 (rsp at the site)
    emit({ 0x9C, 0x58 }); store(rax, O_flags);         // pushfq; pop rax
    emit({ 0x48, 0xC7 }); rspMem(0, O_skip); imm32(0); // skipOriginal = 0
    for (int x = 0; x < 6; x++) xmmSave(x, X + x * 16);
    for (int x = 0; x < 4; x++) xmmLow(x, O_xmm + x * 8);

    emit({ 0xB9 }); imm32((uint32_t)site);             // mov ecx, site
    emit({ 0x48, 0x8D, 0x54, 0x24, (uint8_t)R });      // lea rdx, [rsp+R]
    emit({ 0x48, 0xB8 }); imm64((uint64_t)&memhook_Dispatch);
    emit({ 0xFF, 0xD0 });                              // call rax

    // xmm0-3 low halves may have been edited: merge them into the save area, then reload xmm0-5.
    for (int x = 0; x < 4; x++) { load(rax, O_xmm + x * 8); store(rax, X + x * 16); }
    for (int x = 0; x < 6; x++) xmmLoad(x, X + x * 16);
    load(rax, reg(4)); emit({ 0x48, 0x89, 0x45, 0x00 }); // [rbp] = regs.rbp (popped back below)
    for (int i = 1; i < 15; i++) if (gpr[i] != rbp) load(gpr[i], reg(i));

    // Decide before touching flags: cmp changes them, mov/push/pop/jmp/ret do not.
    emit({ 0x48, 0x83, 0xBC, 0x24 }); imm32(O_skip); emit({ 0x00 }); // cmp qword [rsp+skip], 0
    emit({ 0x0F, 0x85 }); size_t jSkip = b.size(); imm32(0);         // jne skip
    auto tail = [&]() {
        load(rax, O_flags); emit({ 0x50, 0x9D });      // mov rax,[flags]; push rax; popfq
        load(rax, reg(0));                             // mov rax, regs.rax
        emit({ 0x48, 0x89, 0xEC, 0x5D });              // mov rsp, rbp; pop rbp
    };
    tail();
    emit({ 0xFF, 0x25 }); imm32(0); imm64(trampoline); // jmp [rip+0] -> original
    uint32_t rel = (uint32_t)(b.size() - (jSkip + 4));
    memcpy(&b[jSkip], &rel, 4);
    tail();
    emit({ 0xC3 });                                    // ret (skipOriginal)

    void* mem = VirtualAlloc(nullptr, b.size(), MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!mem) return nullptr;
    memcpy(mem, b.data(), b.size());
    DWORD old;
    VirtualProtect(mem, b.size(), PAGE_EXECUTE_READ, &old);
    FlushInstructionCache(GetCurrentProcess(), mem, b.size());
    return mem;
}

inline DWORD WINAPI Worker(LPVOID)
{
    using namespace cpphookipc;
    wchar_t name[64];
    MappingName(GetCurrentProcessId(), MEMHOOK_CHANNEL, name, 64);
    // The host creates the mapping before injecting us; open it (retry briefly in case we beat it).
    HANDLE map = nullptr;
    for (int i = 0; i < 200 && !map; i++) { map = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, name); if (!map) Sleep(10); }
    if (!map) return 0;
    Block* blk = (Block*)MapViewOfFile(map, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(Block));
    if (!blk) { CloseHandle(map); return 0; }
    g_block = blk;
    Original = blk->trampolines[0];

    // One thunk per used slot, each passing its own `site` index and jumping to its trampoline.
    uint32_t sites = blk->siteCount;
    if (sites > kMaxSites) sites = kMaxSites;
    for (uint32_t i = 0; i < kMaxSites; i++)
    {
        blk->hits[i] = 0;
        blk->onCallThunks[i] = (i < sites) ? (uint64_t)BuildThunk((int)i, blk->trampolines[i]) : 0;
    }
    // Claim this load. A newer build bumps loadGen again, which retires us so only one worker runs.
    uint32_t myGen = (uint32_t)InterlockedIncrement((volatile LONG*)&blk->loadGen);
    g_loadGen = myGen;
    blk->watchCount = 0; // a fresh build starts with an empty Watch table (the old one stops writing it)
    blk->ready = 1;

    uint32_t seen = blk->runGen;
    while (!blk->stop && blk->loadGen == myGen)
    {
        uint32_t g = blk->runGen;
        if (g != seen)
        {
            seen = g;
            Original = blk->trampolines[0];
            // Cheat-table scripts are switched with two reserved commands; anything else is OnRun.
            __try
            {
                if (!strcmp(blk->args, "@x90:enable")) OnEnable();
                else if (!strcmp(blk->args, "@x90:disable")) OnDisable();
                else OnRun(blk->args);
            }
            __except (EXCEPTION_EXECUTE_HANDLER) { Print("[OnRun crashed: exception 0x%08X]\n", GetExceptionCode()); }
            blk->runAck = g;
        }
        Sleep(5);
    }
    return 0;
}
} // namespace memhook

BOOL WINAPI DllMain(HINSTANCE h, DWORD reason, LPVOID)
{
    if (reason == DLL_PROCESS_ATTACH)
    {
        DisableThreadLibraryCalls(h);
        CreateThread(nullptr, 0, memhook::Worker, nullptr, 0, nullptr);
    }
    return TRUE;
}
