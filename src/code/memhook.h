// memhook.h - what your code in the "C++ Hooks" window (and in C++ cheat-table scripts) can use.
//
//   HOOK("game.exe+1A2B30") { ... }
//       Runs every time the game reaches that instruction, just BEFORE it runs, on the game's thread.
//       The address is any x90 address expression (game.exe+1A2B30, [[game.exe+5F00]+10]+8, ...).
//       Inside, `ctx` holds the registers at that point; change them and the game sees the change:
//         Mem<int>(ctx.rax) -= 20;   // game memory as a variable (int, float, double, uint8_t, ...)
//         ctx.rcx = 5;               // a register (rax..r15; rsp is read-only)
//         ctx.xmm[1].f = 2.0f;       // float registers xmm0-15 (.f float, .d double)
//         ctx.Skip();                // don't run the hooked instruction; everything after it still runs
//         ctx.Return(1);             // only on a function's FIRST instruction: return 1 without running it
//         ctx.Arg<int>(0)            // only on a function's first instruction: its first argument
//
//   void OnRun(const char* args)  runs when you press Run (F6), with the params box as `args`.
//   void OnEnable() / OnDisable() cheat-table scripts: run when the script is switched on / off.
//
// Helpers, usable anywhere:
//   Print("hp=%d\n", hp)          text in the output pane, from any thread
//   Watch("hp", hp)               the latest value in the Watch table (cheap enough for every hit)
//   Mem<T>(addr)                  game memory as a variable: read it, assign it, +=, -=, ++, ...
//   Read<T>(addr), Write<T>(addr, v)   the same as functions; a bad address never crashes
//   Ptr(base, 0x10, 0x138)        follows a pointer chain: [[base]+10]+138 (0 if a link is null)
//   Module("game.exe")            a module's base address (0 if it isn't loaded)
//   Fn<int(int, int)>(addr)(2, 3) calls a function in the game
//   Original("game.exe+55A0")     a HOOKed function without your hook, for Fn<>
//   Keep<int>("kills")            a variable that keeps its value when you rebuild (F5 again):
//                                   static int& kills = Keep<int>("kills");  kills++;
//
// A crash inside a HOOK is caught: your changes are undone, the game runs its own code, and the
// output says so (once per build).
//
// This header is generated next to your code; you don't edit it.
#pragma once
#include <windows.h>
#include <cstddef>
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
// ------------------------------------------------------------------------------------- memory

namespace detail
{
inline bool Copy(void* dst, const void* src, size_t n)
{
    __try { memcpy(dst, src, n); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
} // namespace detail

template <class T> inline T Read(uint64_t addr)
{
    static_assert(std::is_trivially_copyable_v<T>, "Read<T>: T must be a plain value type");
    T v{};
    if (!detail::Copy(&v, (const void*)(uintptr_t)addr, sizeof(T))) v = T{};
    return v;
}

// Writes straight away when the page is writable; otherwise unprotects it for the write (code, say).
template <class T> inline bool Write(uint64_t addr, T v)
{
    static_assert(std::is_trivially_copyable_v<T>, "Write<T>: T must be a plain value type");
    void* p = (void*)(uintptr_t)addr;
    if (detail::Copy(p, &v, sizeof(T))) return true;
    DWORD old;
    if (!VirtualProtect(p, sizeof(T), PAGE_EXECUTE_READWRITE, &old)) return false;
    const bool ok = detail::Copy(p, &v, sizeof(T));
    VirtualProtect(p, sizeof(T), old, &old);
    FlushInstructionCache(GetCurrentProcess(), p, sizeof(T));
    return ok;
}

// Game memory used like a variable: `Mem<int>(a) -= 20`, `float hp = Mem<float>(a)`.
template <class T> struct Ref
{
    uint64_t addr;
    explicit Ref(uint64_t a) : addr(a) {}
    Ref(const Ref&) = default;
    operator T() const { return Read<T>(addr); }
    T Get() const { return Read<T>(addr); }
    Ref& operator=(T v) { Write<T>(addr, v); return *this; }
    Ref& operator=(const Ref& o) { return *this = o.Get(); }
    Ref& operator+=(T v) { return *this = (T)(Get() + v); }
    Ref& operator-=(T v) { return *this = (T)(Get() - v); }
    Ref& operator*=(T v) { return *this = (T)(Get() * v); }
    Ref& operator/=(T v) { return *this = (T)(Get() / v); }
    Ref& operator|=(T v) { return *this = (T)(Get() | v); }
    Ref& operator&=(T v) { return *this = (T)(Get() & v); }
    Ref& operator^=(T v) { return *this = (T)(Get() ^ v); }
    Ref& operator++() { return *this += (T)1; }
    Ref& operator--() { return *this -= (T)1; }
    T operator++(int) { T v = Get(); *this = (T)(v + 1); return v; }
    T operator--(int) { T v = Get(); *this = (T)(v - 1); return v; }
};
template <class T> inline Ref<T> Mem(uint64_t addr) { return Ref<T>(addr); }
template <class T, class P> inline Ref<T> Mem(P* p) { return Ref<T>((uint64_t)(uintptr_t)p); }

inline uint64_t Ptr(uint64_t addr) { return addr; }
template <class... Rest> inline uint64_t Ptr(uint64_t base, int64_t offset, Rest... rest)
{
    const uint64_t p = Read<uint64_t>(base);
    return p ? Ptr(p + (uint64_t)offset, rest...) : 0;
}

inline uint64_t Module(const char* name = nullptr) { return (uint64_t)(uintptr_t)GetModuleHandleA(name); }

template <class Sig> inline Sig* Fn(uint64_t addr) { return reinterpret_cast<Sig*>((uintptr_t)addr); }

// ------------------------------------------------------------------------------------- registers

union Xmm
{
    float f;          // as a float
    double d;         // as a double
    uint64_t u;       // raw low 64 bits
    float fs[4];
    double ds[2];
    uint8_t bytes[16];
};

// The registers at a HOOK. The thunk below fills and reloads this by offset: keep the layout.
struct Context
{
    uint64_t rax, rcx, rdx, rbx;
    uint64_t rsp;           // read-only: rsp at the hook ([rsp] = return address on a function's first instruction)
    uint64_t rbp, rsi, rdi;
    uint64_t r8, r9, r10, r11, r12, r13, r14, r15;
    uint64_t rflags;
    uint64_t action;        // what happens after your code: 0 run the instruction, 1 Skip(), 2 Return()
    Xmm xmm[16];

    // Don't run the hooked instruction. The code after it runs as usual.
    void Skip() { action = 1; }

    // Return from the function straight away, without running it. Only on a function's first
    // instruction (anywhere else the original runs instead, and the output says why).
    void Return() { action = 2; }
    template <class T> void Return(T v)
    {
        if constexpr (std::is_same_v<T, float>) xmm[0].f = v;
        else if constexpr (std::is_floating_point_v<T>) xmm[0].d = (double)v;
        else if constexpr (std::is_pointer_v<T>) rax = (uint64_t)(uintptr_t)v;
        else rax = (uint64_t)v;
        action = 2;
    }

    // Argument i (0-based) on a function's first instruction, Windows x64 calling convention.
    template <class T> T Arg(int i) const
    {
        if (i < 4)
        {
            if constexpr (std::is_same_v<T, float>) return xmm[i].f;
            else if constexpr (std::is_floating_point_v<T>) return (T)xmm[i].d;
            else
            {
                const uint64_t r = i == 0 ? rcx : i == 1 ? rdx : i == 2 ? r8 : r9;
                if constexpr (std::is_pointer_v<T>) return (T)(uintptr_t)r;
                else return (T)r;
            }
        }
        return Read<T>(rsp + 8 + 8 * (uint64_t)i); // past the return address and the 4 home slots
    }
};
static_assert(offsetof(Context, rsp) == 0x20 && offsetof(Context, r8) == 0x40, "Context layout");
static_assert(offsetof(Context, rflags) == 0x80 && offsetof(Context, action) == 0x88, "Context layout");
static_assert(offsetof(Context, xmm) == 0x90 && sizeof(Context) == 0x190, "Context layout");

// ------------------------------------------------------------------------------------- output

inline cpphookipc::Block* g_block = nullptr;
inline uint32_t g_loadGen = 0; // this build's loadGen: once a newer build claims the block, stop writing Watch()

// Appends to the window's output. Safe from any thread: a tiny spinlock guards the shared buffer.
inline void PrintText(const char* fmt, ...)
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

// printf-style. A Mem<T>(...) argument is passed as its value, so Print("%d", Mem<int>(a)) works.
template <class T> inline T PrintArg(T v) { return v; }
template <class T> inline T PrintArg(Ref<T> r) { return r.Get(); }
template <class... A> inline void Print(const char* fmt, A... args) { PrintText(fmt, PrintArg(args)...); }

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
template <class T> inline void Watch(const char* name, Ref<T> v) { Watch(name, v.Get()); }

// The trampoline of the HOOK written with exactly this text: calling it runs the original code.
inline uint64_t Original(const char* hookExpr)
{
    cpphookipc::Block* b = g_block;
    if (!b || !hookExpr) return 0;
    for (uint32_t i = 0; i < b->siteCount && i < cpphookipc::kMaxSites; i++)
        if (!strncmp(b->sites[i].expr, hookExpr, cpphookipc::kExprMax)) return b->sites[i].trampoline;
    return 0;
}

// ------------------------------------------------------------------------------------- HOOK()

using HookFn = void (*)(Context&);
struct HookDef { const char* expr; HookFn fn; int line; };
constexpr int kMaxHooks = 64;
inline HookDef g_hooks[kMaxHooks];
inline int g_hookCount = 0;
struct Registrar
{
    Registrar(const char* expr, HookFn fn, int line)
    {
        if (g_hookCount < kMaxHooks) g_hooks[g_hookCount++] = { expr, fn, line };
    }
};
} // namespace memhook

#define MEMHOOK_CAT2(a, b) a##b
#define MEMHOOK_CAT(a, b) MEMHOOK_CAT2(a, b)
#define MEMHOOK_DEFINE(expr, fn)                                                   \
    static void fn(memhook::Context& ctx);                                         \
    static memhook::Registrar MEMHOOK_CAT(fn, _reg)(expr, fn, __LINE__);           \
    static void fn(memhook::Context& ctx)
#define HOOK(expr) MEMHOOK_DEFINE(expr, MEMHOOK_CAT(memhook_hook_, __COUNTER__))

// Entry points. /alternatename makes each optional: leave one out and it falls back to an empty default.
extern "C" void OnRun(const char* args);
extern "C" void memhook_DefaultOnRun(const char*) {}
#pragma comment(linker, "/alternatename:OnRun=memhook_DefaultOnRun")
extern "C" void OnEnable();
extern "C" void OnDisable();
extern "C" void memhook_DefaultOnToggle() {}
#pragma comment(linker, "/alternatename:OnEnable=memhook_DefaultOnToggle")
#pragma comment(linker, "/alternatename:OnDisable=memhook_DefaultOnToggle")
#ifndef MEMHOOK_CHANNEL
#define MEMHOOK_CHANNEL 0 // x90 passes /DMEMHOOK_CHANNEL=<n> for cheat-table scripts
#endif

// ------------------------------------------------------------------------------------- Keep()
namespace memhook
{
namespace keep
{
// A small shared-memory store in the game, one per tab / script, that outlives each build's DLL: the
// first build opens it and never closes that handle, so it lasts until the game exits; later builds
// find it by name.
struct Entry { char name[48]; uint32_t size, offset; };
constexpr uint32_t kMagic = 0x5045454B; // "KEEP"
constexpr uint32_t kEntries = 256;
constexpr uint32_t kBytes = 256 * 1024;
struct Store { volatile LONG magic, lock; uint32_t count, used; Entry entries[kEntries]; };
constexpr uint32_t kDataStart = (sizeof(Store) + 63) & ~63u;
inline Store* volatile g_store = nullptr;

inline Store* Get()
{
    if (Store* s = g_store) return s;
    wchar_t name[80];
    swprintf_s(name, L"Local\\x90_keep_%lu_%u", GetCurrentProcessId(), (unsigned)MEMHOOK_CHANNEL);
    bool created = false;
    HANDLE h = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, name);
    if (!h)
    {
        h = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, kBytes, name);
        created = h && GetLastError() != ERROR_ALREADY_EXISTS;
    }
    if (!h) return nullptr;
    Store* s = (Store*)MapViewOfFile(h, FILE_MAP_ALL_ACCESS, 0, 0, kBytes);
    if (!created) CloseHandle(h); // the build that created it holds it open (and never closes it)
    if (!s) return nullptr;
    InterlockedCompareExchange(&s->magic, (LONG)kMagic, 0); // new pages are zero: mark it once
    // Two threads racing here map it twice; both views see the same memory, so either is fine.
    g_store = s;
    return s;
}
} // namespace keep

// A variable that survives rebuilds: the first call creates `name` with `initial`, every later call
// (this build or any later one, until the game exits) gets the same memory back. Keep the reference
// in a static so the lookup runs once per build:
//     static int& kills = Keep<int>("kills");
//     static float& best = Keep<float>("best", 100.0f);
// T must be plain data (numbers, structs of them, game addresses as uint64_t): pointers into your own
// code or std::string don't survive the old build being unloaded. A name is matched with its size, so
// changing a struct's layout starts it fresh.
template <class T> inline T& Keep(const char* name, const T& initial = T{})
{
    static_assert(std::is_trivially_copyable_v<T>, "Keep<T>: T must be plain data (no std::string, vector, ...)");
    static_assert(sizeof(T) <= keep::kBytes / 4, "Keep<T>: T is too big");
    using namespace keep;
    Store* s = Get();
    char* data = s ? (char*)s + kDataStart : nullptr;
    T* found = nullptr;
    if (s && name && *name)
    {
        while (InterlockedCompareExchange(&s->lock, 1, 0) != 0) YieldProcessor();
        const uint32_t n = s->count < kEntries ? s->count : kEntries;
        for (uint32_t i = 0; i < n && !found; i++)
            if (s->entries[i].size == sizeof(T) && !strncmp(s->entries[i].name, name, sizeof(Entry::name) - 1))
                found = (T*)(data + s->entries[i].offset);
        if (!found && n < kEntries)
        {
            const uint32_t align = alignof(T) > 16 ? (uint32_t)alignof(T) : 16;
            const uint32_t off = (s->used + align - 1) & ~(align - 1);
            if (off + sizeof(T) <= kBytes - kDataStart)
            {
                Entry& e = s->entries[n];
                strncpy_s(e.name, name, _TRUNCATE);
                e.size = (uint32_t)sizeof(T);
                e.offset = off;
                found = (T*)(data + off);
                memcpy((void*)found, &initial, sizeof(T));
                s->used = off + (uint32_t)sizeof(T);
                MemoryBarrier();
                s->count = n + 1;
            }
        }
        InterlockedExchange(&s->lock, 0);
    }
    if (found) return *found;
    // No room (or no name): a plain variable for this build only, and a note in the output.
    static T fallback = initial;
    static volatile LONG warned = 0;
    if (InterlockedExchange(&warned, 1) == 0) PrintText("[Keep(\"%s\"): no room left, it resets on rebuild]\n", name ? name : "");
    return fallback;
}
} // namespace memhook

namespace memhook
{
inline HookFn g_siteFn[cpphookipc::kMaxSites];
inline int g_siteKind[cpphookipc::kMaxSites];   // 1 a function's first instruction, 2 inside a function, 0 unknown
inline volatile long g_crashed[cpphookipc::kMaxSites];
inline volatile long g_badReturn[cpphookipc::kMaxSites];

inline const char* SiteExpr(int site) { return g_block ? g_block->sites[site].expr : "?"; }

static int CrashFilter(unsigned code, int site)
{
    if (InterlockedExchange(&g_crashed[site], 1) == 0)
        Print("[HOOK(\"%s\"): exception 0x%08X in your code - its changes were undone and the game's own "
              "code ran. Reported once per build.]\n", SiteExpr(site), code);
    return EXCEPTION_EXECUTE_HANDLER;
}

// Does `r` look like somewhere a call returns to (executable, just after a call instruction)?
inline bool LooksLikeReturnAddress(uint64_t r)
{
    MEMORY_BASIC_INFORMATION mbi;
    if (r < 8 || !VirtualQuery((void*)(uintptr_t)r, &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT) return false;
    if (!(mbi.Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY))) return false;
    uint8_t b[8]; // b[7] = the byte just before r
    if (!detail::Copy(b, (const void*)(uintptr_t)(r - 8), 8)) return false;
    if (b[3] == 0xE8) return true; // call rel32
    for (int len = 2; len <= 7; len++)
        if (b[8 - len] == 0xFF && ((b[9 - len] >> 3) & 7) == 2) return true; // call r/m64
    return false;
}

// Return() pops [rsp] as the return address, which is only one on a function's first instruction.
inline bool ReturnIsSafe(int site, const Context& c)
{
    if (g_siteKind[site] == 1) return true;
    if (g_siteKind[site] == 0 && LooksLikeReturnAddress(Read<uint64_t>(c.rsp))) return true;
    if (InterlockedExchange(&g_badReturn[site], 1) == 0)
        Print("[HOOK(\"%s\"): ctx.Return() only works on a function's first instruction, and this is inside "
              "a function, so the game's own code ran instead. Use ctx.Skip() to skip just this "
              "instruction.]\n", SiteExpr(site));
    return false;
}

// What every thunk calls: counts the hit and runs the site's HOOK behind an exception guard.
extern "C" inline void memhook_Dispatch(int site, Context* c)
{
    if (g_block) InterlockedIncrement64(&g_block->hits[site]);
    const HookFn fn = g_siteFn[site];
    if (!fn) return;
    const Context before = *c; // a crash undoes any edits made before it
    __try { fn(*c); }
    __except (CrashFilter(GetExceptionCode(), site)) { *c = before; }
    c->rsp = before.rsp; // read-only: the thunk restores it from its frame
    if (c->action > 2) c->action = 0;
    if (c->action == 2 && !ReturnIsSafe(site, *c)) *c = before; // its return value is in rax: undo it all

}

// Builds the executable thunk a hook site's detour jumps to (MSVC x64 has no naked functions, so it
// is machine code). It keeps a frame in rbp and aligns rsp to 16 (sites can be mid-function); saves
// every GP register, the flags and all of xmm0-15 into a Context; calls Dispatch(site, &ctx); loads
// the (possibly edited) registers back; then, by ctx.action, jumps to `trampoline` (the hooked
// instruction and the rest of the stolen code, then back), jumps to `skipTo` (the stolen code after
// the hooked instruction, then back), or returns to the caller. Flags are restored last.
inline void* BuildThunk(int site, uint64_t trampoline, uint64_t skipTo)
{
    if (!trampoline) return nullptr;
    if (!skipTo) skipTo = trampoline;

    std::vector<uint8_t> b;
    auto emit = [&](std::initializer_list<uint8_t> xs) { for (uint8_t x : xs) b.push_back(x); };
    auto imm32 = [&](uint32_t v) { for (int i = 0; i < 4; i++) b.push_back((uint8_t)(v >> (8 * i))); };
    auto imm64 = [&](uint64_t v) { for (int i = 0; i < 8; i++) b.push_back((uint8_t)(v >> (8 * i))); };
    // [rsp+disp32] operand with `reg` in the modrm reg field
    auto rspMem = [&](int reg, int disp) { b.push_back((uint8_t)(0x84 | ((reg & 7) << 3))); b.push_back(0x24); imm32((uint32_t)disp); };
    auto store = [&](int reg, int disp) { b.push_back((uint8_t)(0x48 | (reg >= 8 ? 4 : 0))); b.push_back(0x89); rspMem(reg, disp); };
    auto load = [&](int reg, int disp) { b.push_back((uint8_t)(0x48 | (reg >= 8 ? 4 : 0))); b.push_back(0x8B); rspMem(reg, disp); };
    auto xmmSave = [&](int x, int disp) { if (x >= 8) b.push_back(0x44); emit({ 0x0F, 0x11 }); rspMem(x, disp); }; // movups [rsp+d], xmmX
    auto xmmLoad = [&](int x, int disp) { if (x >= 8) b.push_back(0x44); emit({ 0x0F, 0x10 }); rspMem(x, disp); }; // movups xmmX, [rsp+d]
    auto jcc = [&](uint8_t cc) { emit({ 0x0F, cc }); size_t at = b.size(); imm32(0); return at; };
    auto land = [&](size_t at) { uint32_t rel = (uint32_t)(b.size() - (at + 4)); memcpy(&b[at], &rel, 4); };

    enum { rax = 0, rsp = 4, rbp = 5 };
    // Frame: [0,0x20) the callee's shadow space | Context at C. 16-aligned, so xmm slots are too.
    const int C = 0x20;
    const int frame = (C + (int)sizeof(Context) + 15) & ~15;
    auto reg = [&](int i) { return C + i * 8; }; // Context's GP slots are in register-number order
    const int O_flags = C + (int)offsetof(Context, rflags);
    const int O_action = C + (int)offsetof(Context, action);
    const int O_xmm = C + (int)offsetof(Context, xmm);

    emit({ 0x55 });                                    // push rbp
    emit({ 0x48, 0x89, 0xE5 });                        // mov rbp, rsp
    emit({ 0x9C });                                    // pushfq -> [rbp-8], before and/sub change the flags
    emit({ 0x48, 0x83, 0xE4, 0xF0 });                  // and rsp, -16
    emit({ 0x48, 0x81, 0xEC }); imm32(frame);          // sub rsp, frame
    for (int i = 0; i < 16; i++) if (i != rsp && i != rbp) store(i, reg(i));
    emit({ 0x48, 0x8B, 0x45, 0x00 }); store(rax, reg(rbp)); // ctx.rbp = the caller's rbp ([rbp])
    emit({ 0x48, 0x8D, 0x45, 0x08 }); store(rax, reg(rsp)); // ctx.rsp = rbp + 8 (rsp at the site)
    emit({ 0x48, 0x8B, 0x45, 0xF8 }); store(rax, O_flags); // ctx.rflags = the flags at the site ([rbp-8])
    emit({ 0x48, 0xC7 }); rspMem(0, O_action); imm32(0); // ctx.action = 0
    for (int x = 0; x < 16; x++) xmmSave(x, O_xmm + x * 16);

    emit({ 0xB9 }); imm32((uint32_t)site);             // mov ecx, site
    emit({ 0x48, 0x8D, 0x54, 0x24, (uint8_t)C });      // lea rdx, [rsp+C]
    emit({ 0x48, 0xB8 }); imm64((uint64_t)&memhook_Dispatch);
    emit({ 0xFF, 0xD0 });                              // call rax

    for (int x = 0; x < 16; x++) xmmLoad(x, O_xmm + x * 16);
    load(rax, reg(rbp)); emit({ 0x48, 0x89, 0x45, 0x00 }); // [rbp] = ctx.rbp (popped back below)
    for (int i = 1; i < 16; i++) if (i != rsp && i != rbp) load(i, reg(i));

    // Decide before touching flags: cmp changes them, mov/push/pop/jmp/ret do not.
    emit({ 0x48, 0x83, 0xBC, 0x24 }); imm32(O_action); emit({ 0x01 }); // cmp qword [rsp+action], 1
    const size_t jSkip = jcc(0x84);                    // je  -> skip
    const size_t jRet = jcc(0x87);                     // ja  -> return
    auto tail = [&]() {
        load(rax, O_flags); emit({ 0x50, 0x9D });      // mov rax, [flags]; push rax; popfq
        load(rax, reg(rax));                           // mov rax, ctx.rax
        emit({ 0x48, 0x89, 0xEC, 0x5D });              // mov rsp, rbp; pop rbp
    };
    tail();
    emit({ 0xFF, 0x25 }); imm32(0); imm64(trampoline); // jmp [rip+0] -> the hooked instruction and on
    land(jSkip);
    tail();
    emit({ 0xFF, 0x25 }); imm32(0); imm64(skipTo);     // jmp [rip+0] -> the code after it
    land(jRet);
    tail();
    emit({ 0xC3 });                                    // ret

    void* mem = VirtualAlloc(nullptr, b.size(), MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!mem) return nullptr;
    memcpy(mem, b.data(), b.size());
    DWORD old;
    VirtualProtect(mem, b.size(), PAGE_EXECUTE_READ, &old);
    FlushInstructionCache(GetCurrentProcess(), mem, b.size());
    return mem;
}

// 1 if `address` is the first instruction of a function, 2 if it is inside one, 0 if unknown (no unwind info).
inline int SiteKind(uint64_t address)
{
    DWORD64 base = 0;
    PRUNTIME_FUNCTION rf = RtlLookupFunctionEntry(address, &base, nullptr);
    if (!rf) return 0;
    return base + rf->BeginAddress == address ? 1 : 2;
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

    // Each published site runs the HOOK written with the same address text.
    bool used[kMaxHooks] = {};
    uint32_t sites = blk->siteCount;
    if (sites > kMaxSites) sites = kMaxSites;
    for (uint32_t i = 0; i < kMaxSites; i++)
    {
        blk->hits[i] = 0;
        g_siteFn[i] = nullptr;
        uint64_t thunk = 0;
        if (i < sites)
        {
            const Site& s = blk->sites[i];
            for (int h = 0; h < g_hookCount; h++)
                if (!used[h] && !strncmp(g_hooks[h].expr, s.expr, kExprMax)) { g_siteFn[i] = g_hooks[h].fn; used[h] = true; break; }
            if (g_siteFn[i])
            {
                g_siteKind[i] = SiteKind(s.address);
                thunk = (uint64_t)BuildThunk((int)i, s.trampoline, s.skipTo);
            }
        }
        blk->thunks[i] = thunk;
    }
    // Claim this load. A newer build bumps loadGen again, which retires us so only one worker runs.
    uint32_t myGen = (uint32_t)InterlockedIncrement((volatile LONG*)&blk->loadGen);
    g_loadGen = myGen;
    blk->watchCount = 0; // a fresh build starts with an empty Watch table (the old one stops writing it)
    for (int h = 0; h < g_hookCount; h++)
        if (!used[h])
            Print("[HOOK(\"%s\") on line %d is not hooked: write its address as a plain string literal.]\n",
                  g_hooks[h].expr, g_hooks[h].line);
    blk->ready = 1;

    uint32_t seen = blk->runGen;
    while (!blk->stop && blk->loadGen == myGen)
    {
        uint32_t g = blk->runGen;
        if (g != seen)
        {
            seen = g;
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
