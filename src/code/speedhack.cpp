#include "code/speedhack.h"

#include <windows.h>
#include <cstring>
#include <timeapi.h>

#pragma comment(lib, "winmm.lib")

namespace
{
// Our allocation in the target (one page):
constexpr uint32_t kStubSize = 0x80;   // up to 8 stubs at 0x000..0x400, each with its trampoline slot at +0x70
constexpr uint32_t kTrampSlot = 0x70;
constexpr int kMaxStubs = 8;
constexpr uint32_t kPtrSlots = 0x400;  // one pointer per clock
constexpr uint32_t kRing = 0x500;      // parameter records, 32 bytes each (64 of them, to 0xD00)
constexpr int kRingCount = 64;

enum StubKind { kStubQpc, kStub64, kStub32 };

struct Code
{
    std::vector<uint8_t> b;
    uint64_t base; // address the code will live at
    void emit(std::initializer_list<uint8_t> xs) { for (uint8_t x : xs) b.push_back(x); }
    // rip-relative disp32 to `target`, for an instruction whose remaining bytes after the disp are `tail`
    void rel(uint64_t target, size_t tail = 0)
    {
        int64_t d = (int64_t)target - (int64_t)(base + b.size() + 4 + tail);
        int32_t v = (int32_t)d;
        for (int i = 0; i < 4; i++) b.push_back((uint8_t)(v >> (8 * i)));
    }
};

// fake = [p+16] + (real - [p+8]) * [p+0], real in `reg` (rcx = 1 or rax = 0); p loaded into rdx.
void EmitScale(Code& c, uint64_t ptrSlot, bool inRcx)
{
    c.emit({ 0x48, 0x8B, 0x15 }); c.rel(ptrSlot);                    // mov rdx, [ptrSlot]
    c.emit({ 0x48, 0x2B, (uint8_t)(inRcx ? 0x4A : 0x42), 0x08 });    // sub reg, [rdx+8]   (r0)
    c.emit({ 0xF2, 0x48, 0x0F, 0x2A, (uint8_t)(inRcx ? 0xC1 : 0xC0) }); // cvtsi2sd xmm0, reg
    c.emit({ 0xF2, 0x0F, 0x59, 0x02 });                              // mulsd xmm0, [rdx]  (speed)
    c.emit({ 0xF2, 0x48, 0x0F, 0x2C, (uint8_t)(inRcx ? 0xC8 : 0xC0) }); // cvttsd2si reg, xmm0
    c.emit({ 0x48, 0x03, (uint8_t)(inRcx ? 0x4A : 0x42), 0x10 });    // add reg, [rdx+16]  (f0)
}

std::vector<uint8_t> BuildStub(StubKind k, uint64_t at, uint64_t ptrSlot)
{
    Code c{ {}, at };
    const uint64_t tramp = at + kTrampSlot;
    if (k == kStubQpc)
    {
        // BOOL QueryPerformanceCounter(LARGE_INTEGER* out)
        c.emit({ 0x53 });                         // push rbx
        c.emit({ 0x48, 0x83, 0xEC, 0x20 });       // sub rsp, 0x20
        c.emit({ 0x48, 0x89, 0xCB });             // mov rbx, rcx
        c.emit({ 0xFF, 0x15 }); c.rel(tramp);     // call [tramp]
        c.emit({ 0x84, 0xC0 });                   // test al, al
        size_t jz = c.b.size();
        c.emit({ 0x74, 0x00 });                   // jz done
        c.emit({ 0x48, 0x8B, 0x0B });             // mov rcx, [rbx]
        EmitScale(c, ptrSlot, true);
        c.emit({ 0x48, 0x89, 0x0B });             // mov [rbx], rcx
        c.b[jz + 1] = (uint8_t)(c.b.size() - (jz + 2));
        c.emit({ 0x48, 0x83, 0xC4, 0x20 });       // done: add rsp, 0x20
        c.emit({ 0x5B, 0xC3 });                   // pop rbx; ret
    }
    else
    {
        // ULONGLONG GetTickCount64() / DWORD GetTickCount() / DWORD timeGetTime()
        c.emit({ 0x48, 0x83, 0xEC, 0x28 });       // sub rsp, 0x28
        c.emit({ 0xFF, 0x15 }); c.rel(tramp);     // call [tramp]
        if (k == kStub32) c.emit({ 0x89, 0xC0 }); // mov eax, eax (zero-extend the 32-bit result)
        EmitScale(c, ptrSlot, false);
        c.emit({ 0x48, 0x83, 0xC4, 0x28 });       // add rsp, 0x28
        c.emit({ 0xC3 });                         // ret
    }
    c.b.resize(kStubSize, 0xCC);
    return c.b;
}

std::string BaseName(const std::wstring& path)
{
    size_t s = path.find_last_of(L"\\/");
    std::wstring n = s == std::wstring::npos ? path : path.substr(s + 1);
    return WideToUtf8(n.c_str());
}
} // namespace

int64_t SpeedHack::ReadReal(Clock c)
{
    switch (c)
    {
    case kQpc: { LARGE_INTEGER v; QueryPerformanceCounter(&v); return v.QuadPart; }
    case kTick64: return (int64_t)GetTickCount64();
    case kTick32: return (int64_t)(uint32_t)GetTickCount();
    case kMm: return (int64_t)(uint32_t)timeGetTime();
    default: return 0;
    }
}

void SpeedHack::Reset()
{
    m_mem = 0;
    m_speed = 1.0;
    m_ringNext = 0;
    m_hooks.clear();
}

bool SpeedHack::Install(Process& proc, DetourManager& det, std::string& error)
{
    if (m_mem) return true;
    if (!proc.Is64()) { error = "The speedhack needs a 64-bit target."; return false; }

    void* mem = VirtualAllocEx(proc.Handle(), nullptr, 0x1000, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!mem) { error = "Could not allocate memory in the target."; return false; }
    const uint64_t base = (uint64_t)mem;

    // Records start at speed 1 with no offset: fake == real until the first change.
    m_ringBase = base + kRing;
    std::vector<uint8_t> page(0x1000, 0xCC);
    for (int c = 0; c < kClocks; c++)
    {
        m_cur[c] = Params{ 1.0, 0, 0, 0 };
        memcpy(&page[kRing + c * sizeof(Params)], &m_cur[c], sizeof(Params));
        m_ptrSlot[c] = base + kPtrSlots + c * 8;
        uint64_t rec = m_ringBase + c * sizeof(Params);
        memcpy(&page[kPtrSlots + c * 8], &rec, 8);
    }
    m_ringNext = kClocks;

    struct Target { const char* dll; const char* fn; const char* label; StubKind kind; Clock clock; };
    // kernel32 and kernelbase can each carry their own GetTickCount* (or one forwards to the other:
    // then both resolve to the same entry and the second is skipped).
    const Target targets[] = {
        { "ntdll.dll", "RtlQueryPerformanceCounter", "QueryPerformanceCounter", kStubQpc, kQpc },
        { "kernel32.dll", "GetTickCount64", "GetTickCount64 (kernel32)", kStub64, kTick64 },
        { "kernelbase.dll", "GetTickCount64", "GetTickCount64 (kernelbase)", kStub64, kTick64 },
        { "kernel32.dll", "GetTickCount", "GetTickCount (kernel32)", kStub32, kTick32 },
        { "kernelbase.dll", "GetTickCount", "GetTickCount (kernelbase)", kStub32, kTick32 },
        { "winmm.dll", "timeGetTime", "timeGetTime", kStub32, kMm },
    };
    const int nTargets = (int)(sizeof(targets) / sizeof(targets[0]));
    static_assert(sizeof(targets) / sizeof(targets[0]) <= kMaxStubs);
    for (int i = 0; i < nTargets; i++)
    {
        std::vector<uint8_t> stub = BuildStub(targets[i].kind, base + i * kStubSize, m_ptrSlot[targets[i].clock]);
        memcpy(&page[i * kStubSize], stub.data(), kStubSize);
    }
    if (!proc.Write(base, page.data(), page.size()))
    {
        VirtualFreeEx(proc.Handle(), mem, 0, MEM_RELEASE);
        error = "Could not write the speedhack stubs.";
        return false;
    }
    m_mem = base;

    // Hook each clock. System DLLs are the same files in both processes, so the function's offset in
    // our copy of the module is its offset in the target's.
    proc.RefreshModules();
    m_hooks.clear();
    int hooked = 0;
    for (int i = 0; i < nTargets; i++)
    {
        const Target& t = targets[i];
        Hooked h;
        h.name = t.label;
        HMODULE mine = LoadLibraryA(t.dll);
        FARPROC fp = mine ? GetProcAddress(mine, t.fn) : nullptr;
        HMODULE owner = nullptr;
        wchar_t ownerPath[MAX_PATH] = {};
        if (fp && GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                     (LPCWSTR)fp, &owner))
            GetModuleFileNameW(owner, ownerPath, MAX_PATH);
        ModuleInfo m;
        if (!fp || !owner) h.note = "not found";
        else if (!proc.FindModule(BaseName(ownerPath), m)) h.note = BaseName(ownerPath) + " is not loaded in the target";
        else
        {
            uint64_t entry = m.base + ((uint64_t)fp - (uint64_t)owner);
            uint8_t a[16], b[16];
            std::string err;
            uint64_t tramp = 0;
            if (det.Find(entry)) h.note = "same function as above";
            else if (!proc.ReadExact(entry, a, sizeof(a)) || memcmp(a, (void*)fp, sizeof(b)) != 0)
                h.note = "the target's copy differs (already hooked by something else?)";
            else if (!det.InstallHook(proc, entry, 0, tramp, err, "Speedhack")) h.note = err;
            else
            {
                const uint64_t stubAt = base + i * kStubSize;
                proc.Write(stubAt + kTrampSlot, &tramp, 8);
                det.SetHookTarget(proc, entry, stubAt);
                h.entry = entry;
                hooked++;
            }
        }
        m_hooks.push_back(h);
    }
    if (!hooked)
    {
        // Nothing points at the page: free it, so Installed() stays false and the next Install()
        // tries again instead of "succeeding" with no hook in place. m_hooks keeps the reasons.
        VirtualFreeEx(proc.Handle(), mem, 0, MEM_RELEASE);
        m_mem = 0;
        error = "None of the clock functions could be hooked.";
        return false;
    }
    m_speed = 1.0;
    return true;
}

bool SpeedHack::SetSpeed(const Process& proc, double speed, std::string& error)
{
    if (!m_mem) { error = "Not installed."; return false; }
    if (!(speed > 0.0) || speed > 1000.0) { error = "Speed must be between 0 and 1000."; return false; }
    for (int c = 0; c < kClocks; c++)
    {
        // Continue from where the fake clock is now, at the new rate.
        const int64_t now = ReadReal((Clock)c);
        const Params& o = m_cur[c];
        int64_t fakeNow = o.f0 + (int64_t)((double)(now - o.r0) * o.speed);
        Params n{ speed, now, fakeNow, 0 };
        uint64_t rec = m_ringBase + (uint64_t)(m_ringNext % kRingCount) * sizeof(Params);
        m_ringNext++;
        if (!proc.Write(rec, &n, sizeof(n)) || !proc.Write(m_ptrSlot[c], &rec, 8))
        {
            error = "Could not update the target.";
            return false;
        }
        m_cur[c] = n;
    }
    m_speed = speed;
    return true;
}
