// veh_agent.dll - injected into the target by x90's VEH debugger.
//
// Two watchpoint methods, both handled by a vectored exception handler *inside* the target, so no
// Windows debugger is ever attached:
//
//   mode 0  hardware   - arms the CPU debug registers DR0-DR3. Fast and exact, but the DR values
//                        are visible to anti-debug that scans them.
//   mode 1  page-guard - marks the watched value's page PAGE_GUARD and catches the access fault.
//                        Touches no debug registers, so DR-scanning protections can't see it; the
//                        cost is that every access to that page faults.
//
// Either way, hits (faulting instruction pointer + registers) are streamed to the host through the
// shared block.
//
// The code filter is separate from both: the host sends a table of function entry points, the agent
// puts a one-shot int3 on each and, when one fires, restores the byte and marks the function as run.
#include "code/veh_ipc.h"

#include <windows.h>
#include <tlhelp32.h>

using namespace vehipc;

#ifndef STATUS_GUARD_PAGE_VIOLATION
#define STATUS_GUARD_PAGE_VIOLATION ((DWORD)0x80000001L)
#endif

static Block* g_block = nullptr;
static PVOID g_veh = nullptr;
static DWORD g_agentTid = 0;
static DWORD g_mode = 0;
static DWORD g_tls = TLS_OUT_OF_INDEXES; // per-thread "re-arm the guard on the next single step"
static SIZE_T g_pageSize = 0x1000;

static CRITICAL_SECTION g_cs;            // guards the page-guard bookkeeping below
struct GuardPage
{
    uint64_t base = 0;   // page base address in the target
    DWORD orig = 0;      // protection to restore (without PAGE_GUARD)
    bool active = false;
};
static GuardPage g_guards[kSlots * 2];   // each slot can straddle two pages

// ---------------------------------------------------------------------------
// Hardware (DR) mode.

static void ArmThreadDR(HANDLE th)
{
    CONTEXT ctx{};
    ctx.ContextFlags = CONTEXT_DEBUG_REGISTERS;
    if (!GetThreadContext(th, &ctx)) return;

    DWORD64 dr[4] = {};
    DWORD64 dr7 = 0;
    if (g_mode == 0) // only populate DRs in hardware mode; page-guard mode leaves them clear
    {
        for (int i = 0; i < kSlots; i++)
        {
            const Slot& s = g_block->slots[i];
            if (!s.active) continue;
            dr[i] = s.address;
            // 00 = execute (length 0), 01 = write, 11 = read/write
            DWORD64 rw = s.kind == 2 ? 0 : s.kind == 0 ? 1 : 3;
            DWORD64 len = s.kind == 2 || s.size == 1 ? 0 : s.size == 2 ? 1 : s.size == 8 ? 2 : 3;
            dr7 |= 1ull << (i * 2);
            dr7 |= (rw << (16 + i * 4)) | (len << (18 + i * 4));
        }
    }
    ctx.Dr0 = dr[0];
    ctx.Dr1 = dr[1];
    ctx.Dr2 = dr[2];
    ctx.Dr3 = dr[3];
    ctx.Dr6 = 0;
    ctx.Dr7 = dr7;
    ctx.ContextFlags = CONTEXT_DEBUG_REGISTERS;
    SetThreadContext(th, &ctx);
}

// Threads already armed with the current config, so the periodic rescan only touches new ones
// (suspending every thread of a game several times a second makes it stutter).
static DWORD g_armed[4096];
static int g_armedCount = 0;

static bool WasArmed(DWORD tid)
{
    for (int i = 0; i < g_armedCount; i++)
        if (g_armed[i] == tid) return true;
    return false;
}

// newOnly: just threads that appeared since the last full arm (the config is unchanged).
static void ArmAllThreads(bool newOnly = false)
{
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snap == INVALID_HANDLE_VALUE) return;
    if (!newOnly) g_armedCount = 0;
    DWORD pid = GetCurrentProcessId();
    THREADENTRY32 te{ sizeof(te) };
    if (Thread32First(snap, &te))
    {
        do
        {
            if (te.th32OwnerProcessID != pid || te.th32ThreadID == g_agentTid) continue;
            if (newOnly && WasArmed(te.th32ThreadID)) continue;
            if (g_armedCount < (int)(sizeof(g_armed) / sizeof(g_armed[0]))) g_armed[g_armedCount++] = te.th32ThreadID;
            HANDLE th = OpenThread(THREAD_GET_CONTEXT | THREAD_SET_CONTEXT | THREAD_SUSPEND_RESUME, FALSE,
                                   te.th32ThreadID);
            if (!th) continue;
            if (SuspendThread(th) != (DWORD)-1)
            {
                ArmThreadDR(th);
                ResumeThread(th);
            }
            CloseHandle(th);
        } while (Thread32Next(snap, &te));
    }
    CloseHandle(snap);
}

// ---------------------------------------------------------------------------
// Page-guard mode.

static void ClearGuards()
{
    for (auto& g : g_guards)
    {
        if (!g.active) continue;
        DWORD old = 0;
        VirtualProtect((LPVOID)g.base, g_pageSize, g.orig, &old);
        g.active = false;
    }
}

static void AddGuardPage(uint64_t pageBase)
{
    for (auto& g : g_guards) // already tracked?
        if (g.active && g.base == pageBase) return;
    for (auto& g : g_guards)
    {
        if (g.active) continue;
        MEMORY_BASIC_INFORMATION mbi{};
        if (!VirtualQuery((LPCVOID)pageBase, &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT) return;
        DWORD orig = mbi.Protect & ~PAGE_GUARD;
        DWORD old = 0;
        if (!VirtualProtect((LPVOID)pageBase, g_pageSize, orig | PAGE_GUARD, &old)) return;
        g.base = pageBase;
        g.orig = orig;
        g.active = true;
        return;
    }
}

static void SetupGuards()
{
    ClearGuards();
    for (int i = 0; i < kSlots; i++)
    {
        const Slot& s = g_block->slots[i];
        if (!s.active) continue;
        uint64_t first = s.address & ~(uint64_t)(g_pageSize - 1);
        uint64_t last = (s.address + (s.size ? s.size - 1 : 0)) & ~(uint64_t)(g_pageSize - 1);
        AddGuardPage(first);
        if (last != first) AddGuardPage(last);
    }
}

static void RearmGuards()
{
    for (auto& g : g_guards)
    {
        if (!g.active) continue;
        DWORD old = 0;
        VirtualProtect((LPVOID)g.base, g_pageSize, g.orig | PAGE_GUARD, &old);
    }
}

static bool IsGuardedPage(uint64_t pageBase)
{
    for (auto& g : g_guards)
        if (g.active && g.base == pageBase) return true;
    return false;
}

// ---------------------------------------------------------------------------
// Code filter.

static CRITICAL_SECTION g_cfcs;          // guards the table and every code byte it patches
static HANDLE g_cfMap = nullptr;
static FilterEntry* g_cf = nullptr;      // sorted by address
static uint32_t g_cfCount = 0;

// arm: put an int3 on every entry; otherwise put back the byte of every entry still armed. Each
// page's protection changes once, not once per function.
static void PatchTable(FilterEntry* t, uint32_t n, bool arm)
{
    uint64_t page = 0;
    DWORD prot = 0;
    bool open = false;
    for (uint32_t i = 0; i < n; i++)
    {
        FilterEntry& e = t[i];
        if (!arm && !e.armed) continue;
        const uint64_t p = e.address & ~(uint64_t)(g_pageSize - 1);
        if (!open || p != page)
        {
            DWORD tmp = 0;
            if (open) VirtualProtect((LPVOID)page, g_pageSize, prot, &tmp);
            page = p;
            open = VirtualProtect((LPVOID)page, g_pageSize, PAGE_EXECUTE_READWRITE, &prot) != 0;
        }
        if (!open) continue;
        volatile uint8_t* code = (volatile uint8_t*)e.address;
        if (arm)
        {
            e.hit = 0;
            if (*code == 0xCC) continue; // already a breakpoint (padding, or someone else's)
            e.orig = *code;
            *code = 0xCC;
            e.armed = 1;
        }
        else
        {
            if (*code == 0xCC) *code = e.orig;
            e.armed = 0;
        }
    }
    DWORD tmp = 0;
    if (open) VirtualProtect((LPVOID)page, g_pageSize, prot, &tmp);
    FlushInstructionCache(GetCurrentProcess(), nullptr, 0);
}

static FilterEntry* FindFilterEntry(uint64_t address)
{
    uint32_t lo = 0, hi = g_cfCount;
    while (lo < hi)
    {
        const uint32_t mid = (lo + hi) / 2;
        if (g_cf[mid].address < address) lo = mid + 1;
        else hi = mid;
    }
    return lo < g_cfCount && g_cf[lo].address == address ? &g_cf[lo] : nullptr;
}

// Swap to the table the host just published (or to none): disarm the old one, arm the new one.
static void ApplyFilter(Block* b)
{
    const uint32_t gen = b->filterGen, count = b->filterCount;
    HANDLE map = nullptr;
    FilterEntry* t = nullptr;
    if (count)
    {
        wchar_t name[64];
        FilterName(GetCurrentProcessId(), gen, name, 64);
        map = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, name);
        if (map) t = (FilterEntry*)MapViewOfFile(map, FILE_MAP_ALL_ACCESS, 0, 0, (SIZE_T)count * sizeof(FilterEntry));
        if (!t && map) { CloseHandle(map); map = nullptr; }
    }
    EnterCriticalSection(&g_cfcs);
    if (g_cf)
    {
        PatchTable(g_cf, g_cfCount, false);
        UnmapViewOfFile(g_cf);
        CloseHandle(g_cfMap);
    }
    g_cf = t;
    g_cfMap = map;
    g_cfCount = t ? count : 0;
    if (g_cf) PatchTable(g_cf, g_cfCount, true);
    LeaveCriticalSection(&g_cfcs);
    b->filterAck = gen;
}

// An int3 fired. Ours: note the function ran, put the byte back and re-run it.
static bool HandleFilterBreakpoint(EXCEPTION_POINTERS* ep)
{
    const uint64_t at = (uint64_t)ep->ExceptionRecord->ExceptionAddress;
    bool ours = false;
    EnterCriticalSection(&g_cfcs);
    if (FilterEntry* e = FindFilterEntry(at))
    {
        e->hit = 1;
        if (e->armed)
        {
            DWORD prot = 0, tmp = 0;
            if (VirtualProtect((LPVOID)at, 1, PAGE_EXECUTE_READWRITE, &prot))
            {
                *(volatile uint8_t*)at = e->orig;
                VirtualProtect((LPVOID)at, 1, prot, &tmp);
                FlushInstructionCache(GetCurrentProcess(), (LPCVOID)at, 1);
            }
            e->armed = 0;
        }
    }
    // Also ours when the int3 is already gone: another thread restored it, or the table was swapped
    // between the trap and this handler. A real int3 in the program is still there.
    ours = *(volatile uint8_t*)at != 0xCC;
    LeaveCriticalSection(&g_cfcs);
    if (!ours) return false;
    ep->ContextRecord->Rip = at;
    return true;
}

// ---------------------------------------------------------------------------

static void RecordHit(int slot, CONTEXT* c)
{
    uint32_t seq = (uint32_t)InterlockedIncrement((volatile LONG*)&g_block->hitSeq);
    Hit& h = g_block->hits[(seq - 1) % kMaxHits];
    h.ip = c->Rip;
    const DWORD64 gp[16] = { c->Rax, c->Rcx, c->Rdx, c->Rbx, c->Rsp, c->Rbp, c->Rsi, c->Rdi,
                             c->R8,  c->R9,  c->R10, c->R11, c->R12, c->R13, c->R14, c->R15 };
    for (int g = 0; g < 16; g++) h.gp[g] = gp[g];
    h.flags = c->EFlags;
    h.slot = (uint32_t)slot;
    // Publish: the host takes an entry only once its seq matches, so it never copies a half-written
    // hit (or a stale one from the previous lap of the ring).
    InterlockedExchange((volatile LONG*)&h.seq, (LONG)seq);
}

static LONG CALLBACK VehHandler(EXCEPTION_POINTERS* ep)
{
    if (!g_block) return EXCEPTION_CONTINUE_SEARCH;
    CONTEXT* c = ep->ContextRecord;
    DWORD code = ep->ExceptionRecord->ExceptionCode;
    if (code == EXCEPTION_BREAKPOINT)
        return HandleFilterBreakpoint(ep) ? EXCEPTION_CONTINUE_EXECUTION : EXCEPTION_CONTINUE_SEARCH;

    if (g_mode == 0) // hardware: our data breakpoints raise a single-step with DR6 bits set
    {
        if (code != EXCEPTION_SINGLE_STEP) return EXCEPTION_CONTINUE_SEARCH;
        DWORD64 bits = c->Dr6 & 0xF;
        if (!bits) return EXCEPTION_CONTINUE_SEARCH;
        for (int i = 0; i < kSlots; i++)
            if (bits & (1ull << i)) RecordHit(i, c);
        c->Dr6 = 0;
        c->EFlags |= 0x10000; // RF
        return EXCEPTION_CONTINUE_EXECUTION;
    }

    // page-guard mode -------------------------------------------------------
    if (code == STATUS_GUARD_PAGE_VIOLATION)
    {
        uint64_t accessAddr = ep->ExceptionRecord->ExceptionInformation[1];
        ULONG_PTR accessType = ep->ExceptionRecord->ExceptionInformation[0]; // 0 read, 1 write, 8 exec
        uint64_t pageBase = accessAddr & ~(uint64_t)(g_pageSize - 1);

        EnterCriticalSection(&g_cs);
        bool ours = IsGuardedPage(pageBase);
        if (ours)
        {
            for (int i = 0; i < kSlots; i++)
            {
                const Slot& s = g_block->slots[i];
                if (!s.active) continue;
                if (accessAddr < s.address || accessAddr >= s.address + s.size) continue; // other data on the page
                bool wantWrite = (s.kind == 0);
                if (wantWrite && accessType != 1) continue;     // writes-only, this was a read
                if (accessType == 8) continue;                  // ignore instruction fetches
                RecordHit(i, c);
            }
        }
        LeaveCriticalSection(&g_cs);

        if (!ours) return EXCEPTION_CONTINUE_SEARCH; // e.g. the OS's own stack-growth guard page

        // The fault auto-cleared PAGE_GUARD on the page. Let the instruction re-run, then re-arm the
        // guard on the following single step.
        c->EFlags |= 0x100; // TF
        if (g_tls != TLS_OUT_OF_INDEXES) TlsSetValue(g_tls, (LPVOID)1);
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    if (code == EXCEPTION_SINGLE_STEP)
    {
        if (g_tls != TLS_OUT_OF_INDEXES && TlsGetValue(g_tls))
        {
            TlsSetValue(g_tls, (LPVOID)0);
            EnterCriticalSection(&g_cs);
            RearmGuards();
            LeaveCriticalSection(&g_cs);
            return EXCEPTION_CONTINUE_EXECUTION;
        }
        return EXCEPTION_CONTINUE_SEARCH; // the target's own single step
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

// Apply the current config: pick the mode, clear the other method, arm the chosen one.
static void ApplyConfig()
{
    DWORD newMode = g_block->mode;
    bool clearDr = false;
    EnterCriticalSection(&g_cs);
    if (newMode != g_mode)
    {
        // Switching methods: tear down the old one first.
        if (g_mode == 1) ClearGuards();
        else clearDr = true; // leaving hardware mode: the threads still hold its debug registers
        g_mode = newMode;
        if (g_mode == 0) { LeaveCriticalSection(&g_cs); ArmAllThreads(); return; }
    }
    if (g_mode == 1) SetupGuards();
    LeaveCriticalSection(&g_cs);
    // Hardware mode also needs new threads armed; in page-guard mode the same pass clears the DRs.
    if (g_mode == 0 || clearDr) ArmAllThreads();
}

static DWORD WINAPI AgentMain(LPVOID)
{
    g_agentTid = GetCurrentThreadId();
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    g_pageSize = si.dwPageSize ? si.dwPageSize : 0x1000;
    g_tls = TlsAlloc();
    InitializeCriticalSection(&g_cs);
    InitializeCriticalSection(&g_cfcs);

    wchar_t name[64];
    MappingName(GetCurrentProcessId(), name, 64);

    HANDLE map = nullptr;
    for (int tries = 0; tries < 200 && !map; tries++)
    {
        map = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, name);
        if (!map) Sleep(10);
    }
    if (!map) return 0;

    Block* b = (Block*)MapViewOfFile(map, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(Block));
    if (!b || b->magic != kMagic) { if (b) UnmapViewOfFile(b); CloseHandle(map); return 0; }
    g_block = b;
    g_mode = b->mode;

    g_veh = AddVectoredExceptionHandler(1, VehHandler);
    if (!g_veh) { UnmapViewOfFile(b); CloseHandle(map); g_block = nullptr; return 0; }

    ApplyConfig();
    b->appliedGen = b->configGen;
    if (b->filterGen != b->filterAck) ApplyFilter(b);
    b->agentReady = 1;

    int sinceRescan = 0;
    while (!b->stop)
    {
        if (b->configGen != b->appliedGen)
        {
            ApplyConfig();
            b->appliedGen = b->configGen;
        }
        else if (b->filterGen != b->filterAck)
            ApplyFilter(b);
        else if (g_mode == 0 && ++sinceRescan >= 12) // ~250ms: catch new threads (hardware mode only)
        {
            // New threads every time; everything every ~5 s, in case a thread id was reused.
            static int rescans = 0;
            ArmAllThreads(++rescans % 20 != 0);
            sinceRescan = 0;
        }
        Sleep(20);
    }

    b->filterCount = 0;
    ApplyFilter(b); // put every function's first byte back
    EnterCriticalSection(&g_cs);
    ClearGuards();
    for (int i = 0; i < kSlots; i++) b->slots[i].active = 0;
    g_mode = 0;
    LeaveCriticalSection(&g_cs);
    ArmAllThreads(); // clear debug registers
    RemoveVectoredExceptionHandler(g_veh);
    g_veh = nullptr;
    g_block = nullptr;
    UnmapViewOfFile(b);
    CloseHandle(map);
    return 0;
}

BOOL APIENTRY DllMain(HMODULE mod, DWORD reason, LPVOID)
{
    if (reason == DLL_PROCESS_ATTACH)
    {
        DisableThreadLibraryCalls(mod);
        HANDLE t = CreateThread(nullptr, 0, AgentMain, nullptr, 0, nullptr);
        if (t) CloseHandle(t);
    }
    return TRUE;
}
