// overlay_agent.dll - injected by x90's FPS overlay window. Counts the game's frames and draws an
// FPS / frame time / CPU / GPU / RAM panel over its window. See src/code/overlay_ipc.h.
//
// Counting: the swap chain vtable entries Present (8) and Present1 (22) are pointed at ours. The
// vtable lives in dxgi.dll and is shared by every swap chain of that class, so a dummy swap chain
// (D3D11, and D3D12 when available, in case its class differs) is enough to find it. OpenGL: the
// SwapBuffers / wglSwapBuffers import slots of every loaded module, rechecked every few seconds for
// modules loaded later.
//
// Drawing: a layered, click-through, no-activate popup that follows the game's window. Everything is
// drawn twice with GDI, once in colour and once white-on-black as a coverage mask, and combined into
// per-pixel alpha, so the text stays solid over a see-through background.
//
// It also hosts the in-game Script GUI menu (overlay_menu.cpp), on a thread of its own.
//
// Unloading: hooks are put back only where they still point at us; if something hooked on top of us
// since, the DLL stays loaded (the hooks then only count) instead of pulling code out from under it.
#define NOMINMAX
#include <windows.h>
#include <d3d11.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <pdh.h>
#include <pdhmsg.h>
#include <psapi.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cwchar>
#include <string>
#include <vector>

#include "code/overlay_ipc.h"
#include "overlay_menu.h"

#pragma comment(lib, "pdh.lib")

using namespace overlayipc;

namespace
{
HMODULE g_self;
Block* g_block;
HANDLE g_mapping;
std::atomic<long> g_inflight{ 0 };
std::atomic<uint32_t> g_apis{ 0 };
LARGE_INTEGER g_freq;

// ------------------------------------------------------------------------------- frame records
constexpr int kRing = 1024;
constexpr int kChains = 8;

struct Chain
{
    std::atomic<void*> key{ nullptr }; // swap chain or GL window
    std::atomic<HWND> hwnd{ nullptr };
    std::atomic<uint64_t> count{ 0 };
    std::atomic<uint32_t> pos{ 0 };
    int64_t last = 0;
    uint32_t api = 0;
    float ms[kRing] = {};
};
Chain g_chains[kChains];

Chain* FindChain(void* key)
{
    for (auto& c : g_chains)
        if (c.key.load(std::memory_order_relaxed) == key) return &c;
    for (auto& c : g_chains)
    {
        void* expected = nullptr;
        if (c.key.compare_exchange_strong(expected, key)) return &c;
        if (expected == key) return &c;
    }
    return nullptr;
}

Chain* OnFrame(void* key, uint32_t api)
{
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    Chain* c = FindChain(key);
    if (!c) return nullptr;
    if (c->last)
    {
        const uint32_t p = c->pos.load(std::memory_order_relaxed);
        c->ms[p % kRing] = (float)((now.QuadPart - c->last) * 1000.0 / g_freq.QuadPart);
        c->pos.store(p + 1, std::memory_order_release);
    }
    c->last = now.QuadPart;
    c->api = api;
    c->count.fetch_add(1, std::memory_order_relaxed);
    g_apis.fetch_or(api, std::memory_order_relaxed);
    return c;
}

struct Inflight
{
    Inflight() { g_inflight.fetch_add(1); }
    ~Inflight() { g_inflight.fetch_sub(1); }
};

// ------------------------------------------------------------------------------- DXGI hooks
using PresentFn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT);
using Present1Fn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain1*, UINT, UINT, const DXGI_PRESENT_PARAMETERS*);

struct VtHook
{
    void** vt = nullptr;
    PresentFn present = nullptr;   // original slot 8
    Present1Fn present1 = nullptr; // original slot 22 (nullptr: not patched)
};
VtHook g_vt[2];
int g_vtCount = 0;

const VtHook* HookFor(void* obj)
{
    void** vt = *(void***)obj;
    for (int i = 0; i < g_vtCount; i++)
        if (g_vt[i].vt == vt) return &g_vt[i];
    return nullptr;
}

void NoteDxgi(IDXGISwapChain* sc, UINT flags)
{
    if (flags & DXGI_PRESENT_TEST) return; // a status check, nothing shown
    if (menu::IsOwnSwapChain(sc)) return;  // the script menu's own frames aren't the game's
    Chain* c = OnFrame(sc, kApiDxgi);
    if (c && !c->hwnd.load(std::memory_order_relaxed))
    {
        DXGI_SWAP_CHAIN_DESC d{};
        if (SUCCEEDED(sc->GetDesc(&d)) && d.OutputWindow) c->hwnd.store(d.OutputWindow);
        else
        {
            IDXGISwapChain1* sc1 = nullptr;
            HWND h = nullptr;
            if (SUCCEEDED(sc->QueryInterface(__uuidof(IDXGISwapChain1), (void**)&sc1)) && sc1)
            {
                sc1->GetHwnd(&h);
                sc1->Release();
            }
            if (h) c->hwnd.store(h);
        }
    }
}

HRESULT STDMETHODCALLTYPE HkPresent(IDXGISwapChain* sc, UINT sync, UINT flags)
{
    Inflight in;
    const VtHook* h = HookFor(sc);
    NoteDxgi(sc, flags);
    // A swap chain whose vtable we don't know can't reach here, but stay safe: g_vt[0] is the first.
    return (h ? h->present : g_vt[0].present)(sc, sync, flags);
}

HRESULT STDMETHODCALLTYPE HkPresent1(IDXGISwapChain1* sc, UINT sync, UINT flags, const DXGI_PRESENT_PARAMETERS* p)
{
    Inflight in;
    const VtHook* h = HookFor(sc);
    NoteDxgi(sc, flags);
    return (h && h->present1 ? h->present1 : g_vt[0].present1)(sc, sync, flags, p);
}

bool WriteSlot(void** slot, void* value)
{
    DWORD old;
    if (!VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &old)) return false;
    InterlockedExchangePointer(slot, value);
    VirtualProtect(slot, sizeof(void*), old, &old);
    return true;
}

void HookVtableOf(IDXGISwapChain* sc)
{
    void** vt = *(void***)sc;
    for (int i = 0; i < g_vtCount; i++)
        if (g_vt[i].vt == vt) return;
    if (g_vtCount >= 2) return;
    VtHook h;
    h.vt = vt;
    h.present = (PresentFn)vt[8];
    IDXGISwapChain1* sc1 = nullptr;
    if (SUCCEEDED(sc->QueryInterface(__uuidof(IDXGISwapChain1), (void**)&sc1)) && sc1)
    {
        if (*(void***)sc1 == vt) h.present1 = (Present1Fn)vt[22]; // same object, same vtable
        sc1->Release();
    }
    g_vt[g_vtCount] = h; // published before the slot points at us, so HookFor finds it
    MemoryBarrier();
    g_vtCount++;
    WriteSlot(&vt[8], (void*)&HkPresent);
    if (h.present1) WriteSlot(&vt[22], (void*)&HkPresent1);
}

HWND MakeDummyWindow()
{
    WNDCLASSEXW wc{ sizeof(wc) };
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = g_self;
    wc.lpszClassName = L"x90_overlay_dummy";
    RegisterClassExW(&wc);
    return CreateWindowExW(0, wc.lpszClassName, L"", WS_OVERLAPPED, 0, 0, 64, 64, nullptr, nullptr, g_self, nullptr);
}

std::string HookDxgi()
{
    std::string note;
    HWND w = MakeDummyWindow();
    if (!w) return "DirectX: no dummy window";

    // Direct3D 11 (also what D3D10 swap chains are).
    if (HMODULE d3d11 = LoadLibraryW(L"d3d11.dll"))
    {
        auto create = (PFN_D3D11_CREATE_DEVICE_AND_SWAP_CHAIN)GetProcAddress(d3d11, "D3D11CreateDeviceAndSwapChain");
        DXGI_SWAP_CHAIN_DESC d{};
        d.BufferCount = 1;
        d.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        d.BufferDesc.Width = d.BufferDesc.Height = 64;
        d.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        d.OutputWindow = w;
        d.SampleDesc.Count = 1;
        d.Windowed = TRUE;
        d.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
        IDXGISwapChain* sc = nullptr;
        ID3D11Device* dev = nullptr;
        ID3D11DeviceContext* ctx = nullptr;
        HRESULT hr = E_FAIL;
        for (D3D_DRIVER_TYPE t : { D3D_DRIVER_TYPE_HARDWARE, D3D_DRIVER_TYPE_WARP })
            if (create && FAILED(hr))
                hr = create(nullptr, t, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &d, &sc, &dev, nullptr, &ctx);
        if (SUCCEEDED(hr) && sc)
        {
            HookVtableOf(sc);
            note += "Direct3D 10/11";
        }
        if (sc) sc->Release();
        if (ctx) ctx->Release();
        if (dev) dev->Release();
    }

    // Direct3D 12: its swap chains may be another class; hook that vtable too if so.
    if (HMODULE d3d12 = LoadLibraryW(L"d3d12.dll"))
    {
        auto createDev = (PFN_D3D12_CREATE_DEVICE)GetProcAddress(d3d12, "D3D12CreateDevice");
        HMODULE dxgi = LoadLibraryW(L"dxgi.dll");
        using CreateFactory1 = HRESULT(WINAPI*)(REFIID, void**);
        auto createFactory = dxgi ? (CreateFactory1)GetProcAddress(dxgi, "CreateDXGIFactory1") : nullptr;
        ID3D12Device* dev = nullptr;
        ID3D12CommandQueue* q = nullptr;
        IDXGIFactory2* f = nullptr;
        IDXGISwapChain1* sc = nullptr;
        if (createDev && createFactory && SUCCEEDED(createDev(nullptr, D3D_FEATURE_LEVEL_11_0, __uuidof(ID3D12Device), (void**)&dev)))
        {
            D3D12_COMMAND_QUEUE_DESC qd{};
            qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
            if (SUCCEEDED(dev->CreateCommandQueue(&qd, __uuidof(ID3D12CommandQueue), (void**)&q)) &&
                SUCCEEDED(createFactory(__uuidof(IDXGIFactory2), (void**)&f)))
            {
                DXGI_SWAP_CHAIN_DESC1 d{};
                d.Width = d.Height = 64;
                d.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
                d.SampleDesc.Count = 1;
                d.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
                d.BufferCount = 2;
                d.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
                if (SUCCEEDED(f->CreateSwapChainForHwnd(q, w, &d, nullptr, nullptr, &sc)) && sc)
                {
                    HookVtableOf(sc);
                    note += note.empty() ? "Direct3D 12" : ", 12";
                }
            }
        }
        if (sc) sc->Release();
        if (f) f->Release();
        if (q) q->Release();
        if (dev) dev->Release();
    }
    DestroyWindow(w);
    UnregisterClassW(L"x90_overlay_dummy", g_self);
    return note.empty() ? "DirectX: couldn't make a swap chain to hook" : note;
}

void UnhookDxgi(bool& clean)
{
    for (int i = 0; i < g_vtCount; i++)
    {
        VtHook& h = g_vt[i];
        if (h.vt[8] == (void*)&HkPresent) WriteSlot(&h.vt[8], (void*)h.present);
        else clean = false;
        if (h.present1)
        {
            if (h.vt[22] == (void*)&HkPresent1) WriteSlot(&h.vt[22], (void*)h.present1);
            else clean = false;
        }
    }
}

// ------------------------------------------------------------------------------- OpenGL hooks
using SwapBuffersFn = BOOL(WINAPI*)(HDC);
SwapBuffersFn g_realSwap = nullptr, g_realWglSwap = nullptr;
thread_local int t_inSwap = 0; // SwapBuffers calls wglSwapBuffers: count the frame once

void NoteGl(HDC dc)
{
    HWND w = WindowFromDC(dc);
    Chain* c = OnFrame(w ? (void*)w : (void*)dc, kApiOpenGl);
    if (c && w && !c->hwnd.load(std::memory_order_relaxed)) c->hwnd.store(w);
}

BOOL WINAPI HkSwapBuffers(HDC dc)
{
    Inflight in;
    if (!t_inSwap) NoteGl(dc);
    t_inSwap++;
    const BOOL r = g_realSwap(dc);
    t_inSwap--;
    return r;
}

BOOL WINAPI HkWglSwapBuffers(HDC dc)
{
    Inflight in;
    if (!t_inSwap) NoteGl(dc);
    t_inSwap++;
    const BOOL r = g_realWglSwap(dc);
    t_inSwap--;
    return r;
}

struct IatPatch
{
    void** slot;
    void* original;
    void* ours;
};
std::vector<IatPatch> g_iat;

bool Patched(void** slot)
{
    for (const auto& p : g_iat)
        if (p.slot == slot) return true;
    return false;
}

// One module's import table: every slot holding a real swap function now points at ours.
void PatchModuleImports(HMODULE m)
{
    if (m == g_self) return;
    __try
    {
        auto* base = (uint8_t*)m;
        auto* dos = (IMAGE_DOS_HEADER*)base;
        if (dos->e_magic != IMAGE_DOS_SIGNATURE) return;
        auto* nt = (IMAGE_NT_HEADERS*)(base + dos->e_lfanew);
        const auto& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
        if (!dir.VirtualAddress || !dir.Size) return;
        for (auto* imp = (IMAGE_IMPORT_DESCRIPTOR*)(base + dir.VirtualAddress); imp->Name; imp++)
        {
            auto** slot = (void**)(base + imp->FirstThunk);
            for (; *slot; slot++)
            {
                void* ours = nullptr;
                if (g_realSwap && *slot == (void*)g_realSwap) ours = (void*)&HkSwapBuffers;
                else if (g_realWglSwap && *slot == (void*)g_realWglSwap) ours = (void*)&HkWglSwapBuffers;
                if (!ours || Patched(slot)) continue;
                void* original = *slot;
                if (WriteSlot(slot, ours)) g_iat.push_back({ slot, original, ours });
            }
        }
    }
    __except (EXCEPTION_EXECUTE_HANDLER) {}
}

void PatchAllImports()
{
    if (!g_realSwap)
        if (HMODULE g = GetModuleHandleW(L"gdi32.dll")) g_realSwap = (SwapBuffersFn)GetProcAddress(g, "SwapBuffers");
    if (!g_realWglSwap)
        if (HMODULE g = GetModuleHandleW(L"opengl32.dll")) g_realWglSwap = (SwapBuffersFn)GetProcAddress(g, "wglSwapBuffers");
    if (!g_realSwap && !g_realWglSwap) return;
    HMODULE mods[1024];
    DWORD need = 0;
    if (!K32EnumProcessModules(GetCurrentProcess(), mods, sizeof(mods), &need)) return;
    const DWORD n = std::min<DWORD>(need / sizeof(HMODULE), 1024);
    for (DWORD i = 0; i < n; i++) PatchModuleImports(mods[i]);
}

void UnpatchImports(bool& clean)
{
    for (const auto& p : g_iat)
    {
        __try
        {
            if (*p.slot == p.ours) WriteSlot(p.slot, p.original);
            else clean = false;
        }
        __except (EXCEPTION_EXECUTE_HANDLER) {} // its module was unloaded: nothing to put back
    }
    g_iat.clear();
}

// ------------------------------------------------------------------------------- measurements
struct Stats
{
    float fps = 0, frameMs = 0, low1 = 0, cpu = 0, gpu = -1;
    uint64_t ram = 0;
    uint32_t api = 0;
    HWND game = nullptr;
    float graph[160] = {};
    int graphN = 0;
} g_stats;

struct Sample
{
    ULONGLONG at;
    uint64_t count[kChains];
};
std::vector<Sample> g_samples; // the last ~1.5 s of tick samples

ULONGLONG g_cpuAt = 0, g_cpuLast = 0;
PDH_HQUERY g_pdh = nullptr;
PDH_HCOUNTER g_gpuCounter = nullptr;
ULONGLONG g_slowAt = 0;
DWORD g_cores = 1;

void UpdateFrames()
{
    const ULONGLONG now = GetTickCount64();
    Sample s{ now };
    for (int i = 0; i < kChains; i++) s.count[i] = g_chains[i].count.load(std::memory_order_relaxed);
    g_samples.push_back(s);
    while (g_samples.size() > 2 && now - g_samples[1].at >= 1000) g_samples.erase(g_samples.begin());

    // The busiest chain over the window is the game's.
    const Sample& old = g_samples.front();
    const double dt = (now - old.at) / 1000.0;
    int best = -1;
    uint64_t bestN = 0;
    for (int i = 0; i < kChains; i++)
    {
        const uint64_t n = s.count[i] - old.count[i];
        if (n > bestN) { bestN = n; best = i; }
    }
    if (best < 0 || dt <= 0.05)
    {
        g_stats.fps = 0;
        g_stats.frameMs = 0;
        g_stats.low1 = 0;
        g_stats.graphN = 0;
        g_stats.api = 0;
        return;
    }
    Chain& c = g_chains[best];
    g_stats.fps = (float)(bestN / dt);
    g_stats.api = c.api;
    if (HWND h = c.hwnd.load()) g_stats.game = h;

    // Frame times: the newest up to kRing.
    const uint32_t pos = c.pos.load(std::memory_order_acquire);
    const uint32_t have = std::min<uint32_t>(pos, kRing);
    std::vector<float> ms;
    ms.reserve(have);
    for (uint32_t k = 0; k < have; k++) ms.push_back(c.ms[(pos - 1 - k) % kRing]);
    double sum = 0;
    int inSecond = 0;
    for (float v : ms)
    {
        if (sum > 1000.0) break;
        sum += v;
        inSecond++;
    }
    g_stats.frameMs = inSecond ? (float)(sum / inSecond) : 0;
    g_stats.graphN = (int)std::min<size_t>(ms.size(), 160);
    for (int k = 0; k < g_stats.graphN; k++) g_stats.graph[g_stats.graphN - 1 - k] = ms[k]; // oldest first
    if (ms.size() >= 20)
    {
        std::vector<float> sorted = ms;
        const size_t at = (size_t)(sorted.size() * 0.99);
        std::nth_element(sorted.begin(), sorted.begin() + std::min(at, sorted.size() - 1), sorted.end());
        const float worst = sorted[std::min(at, sorted.size() - 1)];
        g_stats.low1 = worst > 0 ? 1000.0f / worst : 0;
    }
    else g_stats.low1 = g_stats.fps;
}

void StartGpuCounter()
{
    if (PdhOpenQueryW(nullptr, 0, &g_pdh) != ERROR_SUCCESS) { g_pdh = nullptr; return; }
    if (PdhAddEnglishCounterW(g_pdh, L"\\GPU Engine(*)\\Utilization Percentage", 0, &g_gpuCounter) != ERROR_SUCCESS)
    {
        PdhCloseQuery(g_pdh);
        g_pdh = nullptr;
        return;
    }
    PdhCollectQueryData(g_pdh); // rates need two samples
}

float ReadGpu()
{
    if (!g_pdh || PdhCollectQueryData(g_pdh) != ERROR_SUCCESS) return -1;
    DWORD bytes = 0, count = 0;
    if (PdhGetFormattedCounterArrayW(g_gpuCounter, PDH_FMT_DOUBLE | PDH_FMT_NOCAP100, &bytes, &count, nullptr) != PDH_MORE_DATA)
        return -1;
    std::vector<uint8_t> buf(bytes);
    auto* items = (PDH_FMT_COUNTERVALUE_ITEM_W*)buf.data();
    if (PdhGetFormattedCounterArrayW(g_gpuCounter, PDH_FMT_DOUBLE | PDH_FMT_NOCAP100, &bytes, &count, items) != ERROR_SUCCESS)
        return -1;
    wchar_t prefix[32];
    swprintf(prefix, 32, L"pid_%lu_", GetCurrentProcessId());
    const size_t plen = wcslen(prefix);
    // Instances look like "pid_1234_luid_0x..._phys_0_eng_0_engtype_3D". The 3D engines of this
    // process, summed per adapter; the busiest adapter is the answer.
    double best = 0;
    std::vector<std::pair<std::wstring, double>> perAdapter;
    for (DWORD i = 0; i < count; i++)
    {
        const wchar_t* n = items[i].szName;
        if (wcsncmp(n, prefix, plen) != 0 || !wcsstr(n, L"engtype_3D")) continue;
        if (items[i].FmtValue.CStatus != PDH_CSTATUS_VALID_DATA && items[i].FmtValue.CStatus != PDH_CSTATUS_NEW_DATA) continue;
        const wchar_t* luid = wcsstr(n, L"luid_");
        const wchar_t* phys = wcsstr(n, L"_phys_");
        std::wstring key = luid && phys && phys > luid ? std::wstring(luid, phys) : L"";
        bool found = false;
        for (auto& a : perAdapter)
            if (a.first == key) { a.second += items[i].FmtValue.doubleValue; found = true; }
        if (!found) perAdapter.push_back({ key, items[i].FmtValue.doubleValue });
    }
    for (auto& a : perAdapter) best = std::max(best, a.second);
    return (float)std::min(best, 100.0);
}

void UpdateSlow()
{
    const ULONGLONG now = GetTickCount64();
    if (now - g_slowAt < 1000) return;
    g_slowAt = now;

    FILETIME c, e, k, u;
    if (GetProcessTimes(GetCurrentProcess(), &c, &e, &k, &u))
    {
        const ULONGLONG busy = (((ULONGLONG)k.dwHighDateTime << 32) | k.dwLowDateTime) +
                               (((ULONGLONG)u.dwHighDateTime << 32) | u.dwLowDateTime);
        LARGE_INTEGER q;
        QueryPerformanceCounter(&q);
        const ULONGLONG wall = (ULONGLONG)(q.QuadPart * 10000000.0 / g_freq.QuadPart); // 100 ns units
        if (g_cpuAt && wall > g_cpuAt)
            g_stats.cpu = (float)std::min(100.0, (busy - g_cpuLast) * 100.0 / ((wall - g_cpuAt) * (double)g_cores));
        g_cpuAt = wall;
        g_cpuLast = busy;
    }
    PROCESS_MEMORY_COUNTERS pmc{ sizeof(pmc) };
    if (K32GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof(pmc))) g_stats.ram = pmc.WorkingSetSize;
    g_stats.gpu = ReadGpu();
}

// ------------------------------------------------------------------------------- the window
HWND g_wnd;
HFONT g_font, g_bigFont;
int g_fontPx = 0;
UINT g_dpi = 96;

struct EnumCtx
{
    DWORD pid;
    HWND best;
    LONG area;
};

BOOL CALLBACK PickWindow(HWND w, LPARAM lp)
{
    auto* e = (EnumCtx*)lp;
    DWORD pid = 0;
    GetWindowThreadProcessId(w, &pid);
    if (pid != e->pid || w == g_wnd || !IsWindowVisible(w) || (GetWindowLongW(w, GWL_EXSTYLE) & WS_EX_TOOLWINDOW)) return TRUE;
    RECT r;
    GetClientRect(w, &r);
    const LONG area = (r.right - r.left) * (r.bottom - r.top);
    if (area > e->area) { e->area = area; e->best = w; }
    return TRUE;
}

HWND GameWindow()
{
    if (g_stats.game && IsWindow(g_stats.game)) return g_stats.game;
    EnumCtx e{ GetCurrentProcessId(), nullptr, 0 };
    EnumWindows(PickWindow, (LPARAM)&e);
    return e.best;
}

COLORREF FpsColor(float fps)
{
    if (fps >= 55) return RGB(110, 230, 140);
    if (fps >= 30) return RGB(240, 200, 90);
    return RGB(240, 100, 90);
}

void MakeFonts(int px)
{
    if (px == g_fontPx) return;
    if (g_font) DeleteObject(g_font);
    if (g_bigFont) DeleteObject(g_bigFont);
    g_fontPx = px;
    g_font = CreateFontW(-px, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS,
                         ANTIALIASED_QUALITY, FIXED_PITCH | FF_MODERN, L"Consolas");
    g_bigFont = CreateFontW(-px * 2, 0, 0, 0, FW_BOLD, 0, 0, 0, DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS,
                            ANTIALIASED_QUALITY, FIXED_PITCH | FF_MODERN, L"Consolas");
}

struct Line
{
    std::wstring label, value;
    COLORREF color;
    bool big;
};

// Draws the panel on black. mask: every mark in white (its coverage, for per-pixel alpha), otherwise
// in colour. Antialiased marks on black come out as colour * coverage, which is what Combine wants.
void Paint(HDC dc, int w, int h, const std::vector<Line>& lines, bool graph, int pad, int lineH, int bigH, int graphH,
           bool mask)
{
    const COLORREF markWhite = RGB(255, 255, 255);
    RECT all{ 0, 0, w, h };
    FillRect(dc, &all, (HBRUSH)GetStockObject(BLACK_BRUSH));
    SetBkMode(dc, TRANSPARENT);
    int y = pad;
    for (const auto& l : lines)
    {
        SelectObject(dc, l.big ? g_bigFont : g_font);
        const int lh = l.big ? bigH : lineH;
        RECT lr{ pad, y, w - pad, y + lh };
        SetTextColor(dc, mask ? markWhite : RGB(170, 175, 185));
        DrawTextW(dc, l.label.c_str(), -1, &lr, DT_LEFT | DT_BOTTOM | DT_SINGLELINE | DT_NOPREFIX);
        SetTextColor(dc, mask ? markWhite : l.color);
        DrawTextW(dc, l.value.c_str(), -1, &lr, DT_RIGHT | DT_BOTTOM | DT_SINGLELINE | DT_NOPREFIX);
        y += lh;
    }
    if (!graph || g_stats.graphN < 2) return;
    y += pad / 2;
    const int gx = pad, gw = w - 2 * pad;
    float top = 1000.0f / 30.0f; // at least 33 ms tall, so a steady 60 sits low
    for (int i = 0; i < g_stats.graphN; i++) top = std::max(top, g_stats.graph[i]);
    // 60 and 30 FPS reference lines, half-covered so they stay faint.
    HPEN grid = CreatePen(PS_SOLID, 1, mask ? RGB(110, 110, 110) : RGB(150, 155, 165));
    HGDIOBJ oldPen = SelectObject(dc, grid);
    for (float ref : { 1000.0f / 60.0f, 1000.0f / 30.0f })
    {
        const int gy = y + graphH - (int)(graphH * ref / top);
        MoveToEx(dc, gx, gy, nullptr);
        LineTo(dc, gx + gw, gy);
    }
    HPEN line = CreatePen(PS_SOLID, std::max(1, (int)(g_dpi / 96)), mask ? markWhite : FpsColor(g_stats.fps));
    SelectObject(dc, line);
    const int n = g_stats.graphN;
    for (int i = 0; i < n; i++)
    {
        const int px = gx + (int)((double)i * gw / (n - 1));
        const int py = y + graphH - (int)(graphH * std::min(g_stats.graph[i], top) / top);
        if (i == 0) MoveToEx(dc, px, py, nullptr);
        else LineTo(dc, px, py);
    }
    SelectObject(dc, oldPen);
    DeleteObject(grid);
    DeleteObject(line);
}

std::wstring Fmt(const wchar_t* f, double v)
{
    wchar_t b[64];
    swprintf(b, 64, f, v);
    return b;
}

void Redraw()
{
    const Block& b = *g_block;
    HWND game = GameWindow();
    bool show = b.visible && game && IsWindowVisible(game) && !IsIconic(game);
    if (show && b.onlyFocused)
    {
        DWORD fgPid = 0;
        GetWindowThreadProcessId(GetForegroundWindow(), &fgPid);
        show = fgPid == GetCurrentProcessId();
    }
    if (!show)
    {
        ShowWindow(g_wnd, SW_HIDE);
        return;
    }

    g_dpi = GetDpiForWindow(game);
    if (!g_dpi) g_dpi = 96;
    const float scale = std::clamp((float)b.scale, 0.5f, 4.0f);
    MakeFonts(std::max(8, (int)std::lround(13.0 * scale * g_dpi / 96.0)));
    const uint32_t s = b.show;

    std::vector<Line> lines;
    const COLORREF white = RGB(235, 238, 242);
    const bool frames = g_stats.fps > 0;
    if (s & kShowFps) lines.push_back({ L"FPS", frames ? Fmt(L"%.0f", g_stats.fps) : L"-", frames ? FpsColor(g_stats.fps) : white, true });
    if (s & kShowFrameTime) lines.push_back({ L"Frame", frames ? Fmt(L"%.1f ms", g_stats.frameMs) : L"-", white, false });
    if (s & kShowLows) lines.push_back({ L"1% low", frames ? Fmt(L"%.0f", g_stats.low1) : L"-", frames ? FpsColor(g_stats.low1) : white, false });
    if (s & kShowCpu) lines.push_back({ L"CPU", Fmt(L"%.0f %%", g_stats.cpu), white, false });
    if (s & kShowGpu) lines.push_back({ L"GPU", g_stats.gpu >= 0 ? Fmt(L"%.0f %%", g_stats.gpu) : L"n/a", white, false });
    if (s & kShowRam)
        lines.push_back({ L"RAM", g_stats.ram >= (1ull << 30) ? Fmt(L"%.2f GB", g_stats.ram / 1073741824.0)
                                                              : Fmt(L"%.0f MB", g_stats.ram / 1048576.0), white, false });
    RECT cr{};
    GetClientRect(game, &cr);
    if (s & kShowApi)
    {
        const wchar_t* api = g_stats.api == kApiDxgi ? L"DirectX" : g_stats.api == kApiOpenGl ? L"OpenGL" : L"?";
        wchar_t v[64];
        swprintf(v, 64, L"%ls %ldx%ld", api, cr.right - cr.left, cr.bottom - cr.top);
        lines.push_back({ L"API", v, white, false });
    }
    if (s & kShowClock)
    {
        SYSTEMTIME t;
        GetLocalTime(&t);
        wchar_t v[16];
        swprintf(v, 16, L"%02u:%02u:%02u", t.wHour, t.wMinute, t.wSecond);
        lines.push_back({ L"Time", v, white, false });
    }
    const bool graph = (s & kShowGraph) && frames;
    if (lines.empty() && !graph)
    {
        ShowWindow(g_wnd, SW_HIDE);
        return;
    }

    const int pad = g_fontPx / 2 + 2;
    const int lineH = g_fontPx + g_fontPx / 4;
    const int bigH = g_fontPx * 2 + g_fontPx / 8;
    const int graphH = g_fontPx * 3;
    const int w = g_fontPx * 12;
    int h = pad * 2;
    for (const auto& l : lines) h += l.big ? bigH : lineH;
    if (graph) h += pad / 2 + graphH;

    // Where: a corner of the game's client area.
    POINT tl{ 0, 0 };
    ClientToScreen(game, &tl);
    const int cw = cr.right - cr.left, ch = cr.bottom - cr.top;
    const int margin = (int)(10 * g_dpi / 96);
    int x = tl.x + margin, y = tl.y + margin;
    if (b.corner == kTopRight || b.corner == kBottomRight) x = tl.x + cw - w - margin;
    if (b.corner == kBottomLeft || b.corner == kBottomRight) y = tl.y + ch - h - margin;

    // Colour pass and mask pass into two 32-bit DIBs, then combine into premultiplied BGRA.
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    HDC screen = GetDC(nullptr);
    HDC dcC = CreateCompatibleDC(screen), dcM = CreateCompatibleDC(screen);
    void *bitsC = nullptr, *bitsM = nullptr;
    HBITMAP bmC = CreateDIBSection(screen, &bi, DIB_RGB_COLORS, &bitsC, nullptr, 0);
    HBITMAP bmM = CreateDIBSection(screen, &bi, DIB_RGB_COLORS, &bitsM, nullptr, 0);
    if (bmC && bmM)
    {
        HGDIOBJ oC = SelectObject(dcC, bmC), oM = SelectObject(dcM, bmM);
        Paint(dcC, w, h, lines, graph, pad, lineH, bigH, graphH, false);
        Paint(dcM, w, h, lines, graph, pad, lineH, bigH, graphH, true);
        GdiFlush();
        // Marks over a dark background of `opacity`, as premultiplied BGRA. The colour pass holds
        // colour * coverage already, so: out = mark + background * (1 - coverage).
        const uint32_t bgA = std::min<uint32_t>((uint32_t)b.opacity, 255u);
        const uint32_t bgR = 16, bgG = 18, bgB = 22;
        auto* pc = (uint8_t*)bitsC;
        auto* pm = (const uint8_t*)bitsM;
        for (int i = 0; i < w * h; i++, pc += 4, pm += 4)
        {
            const uint32_t cov = std::max({ pm[0], pm[1], pm[2] });
            const uint32_t back = bgA * (255 - cov) / 255; // the background's share of alpha
            pc[0] = (uint8_t)std::min<uint32_t>(255, pc[0] + bgB * back / 255);
            pc[1] = (uint8_t)std::min<uint32_t>(255, pc[1] + bgG * back / 255);
            pc[2] = (uint8_t)std::min<uint32_t>(255, pc[2] + bgR * back / 255);
            pc[3] = (uint8_t)(cov + back);
        }
        POINT src{ 0, 0 }, dst{ x, y };
        SIZE size{ w, h };
        BLENDFUNCTION bf{ AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
        UpdateLayeredWindow(g_wnd, screen, &dst, &size, dcC, &src, 0, &bf, ULW_ALPHA);
        SelectObject(dcC, oC);
        SelectObject(dcM, oM);
        SetWindowPos(g_wnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
    }
    if (bmC) DeleteObject(bmC);
    if (bmM) DeleteObject(bmM);
    DeleteDC(dcC);
    DeleteDC(dcM);
    ReleaseDC(nullptr, screen);
}

void Publish()
{
    Block& b = *g_block;
    b.fps = g_stats.fps;
    b.frameMs = g_stats.frameMs;
    b.low1 = g_stats.low1;
    b.cpu = g_stats.cpu;
    b.gpu = g_stats.gpu;
    b.ramBytes = g_stats.ram;
    b.apis = g_apis.load();
    uint64_t total = 0;
    for (auto& c : g_chains) total += c.count.load(std::memory_order_relaxed);
    b.frames = total;
    if (HWND game = GameWindow())
    {
        RECT r{};
        GetClientRect(game, &r);
        b.width = r.right - r.left;
        b.height = r.bottom - r.top;
    }
}

LRESULT CALLBACK WndProc(HWND w, UINT m, WPARAM wp, LPARAM lp)
{
    if (m == WM_NCHITTEST) return HTTRANSPARENT;
    if (m == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
    return DefWindowProcW(w, m, wp, lp);
}

void SetStatus(const std::string& s)
{
    strncpy_s(g_block->status, s.c_str(), _TRUNCATE);
}

DWORD WINAPI Main(LPVOID)
{
    QueryPerformanceFrequency(&g_freq);
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    g_cores = std::max<DWORD>(1, si.dwNumberOfProcessors);

    wchar_t name[64];
    MappingName(GetCurrentProcessId(), name, 64);
    g_mapping = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, name);
    if (g_mapping) g_block = (Block*)MapViewOfFile(g_mapping, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(Block));
    if (!g_block || g_block->magic != kMagic || g_block->version != kVersion)
    {
        if (g_block) UnmapViewOfFile(g_block);
        if (g_mapping) CloseHandle(g_mapping);
        FreeLibraryAndExitThread(g_self, 0);
    }

    std::string status = HookDxgi();
    PatchAllImports();
    uint32_t hooked = g_vtCount ? kApiDxgi : 0;
    if (!g_iat.empty()) { hooked |= kApiOpenGl; status += ", OpenGL"; }
    g_block->hooked = hooked;
    SetStatus("Hooked " + status);
    StartGpuCounter();

    WNDCLASSEXW wc{ sizeof(wc) };
    wc.lpfnWndProc = WndProc;
    wc.hInstance = g_self;
    wc.lpszClassName = L"x90_overlay";
    RegisterClassExW(&wc);
    g_wnd = CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
                            wc.lpszClassName, L"x90 overlay", WS_POPUP, 0, 0, 1, 1, nullptr, nullptr, g_self, nullptr);
    SetTimer(g_wnd, 1, 250, nullptr);
    menu::Start(g_block, g_self, GameWindow);
    g_block->ready = 1;

    ULONGLONG lastImports = GetTickCount64();
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0)
    {
        if (msg.message == WM_TIMER && msg.hwnd == g_wnd)
        {
            if (g_block->stop) break;
            UpdateFrames();
            UpdateSlow();
            if (GetTickCount64() - lastImports > 3000)
            {
                lastImports = GetTickCount64();
                PatchAllImports(); // modules loaded since (an engine DLL, opengl32 itself)
                if (!g_iat.empty() && !(g_block->hooked & kApiOpenGl))
                {
                    g_block->hooked |= kApiOpenGl;
                    SetStatus(std::string(g_block->status) + ", OpenGL");
                }
            }
            Redraw();
            Publish();
            continue;
        }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    // Unload: close the menu, put things back, let calls already inside our hooks finish, then go.
    if (!menu::Stop())
    {
        // The menu thread is stuck (in a driver call?) and still uses the block and our code: leave
        // everything as it is rather than pull it out from under it.
        g_block->gone = 1;
        return 0;
    }
    bool clean = true;
    UnhookDxgi(clean);
    UnpatchImports(clean);
    KillTimer(g_wnd, 1);
    DestroyWindow(g_wnd);
    UnregisterClassW(L"x90_overlay", g_self);
    if (g_pdh) PdhCloseQuery(g_pdh);
    if (g_font) DeleteObject(g_font);
    if (g_bigFont) DeleteObject(g_bigFont);
    for (int i = 0; i < 200 && g_inflight.load() != 0; i++) Sleep(5);
    Sleep(100); // the instructions after a hook's last count
    g_block->gone = 1;
    UnmapViewOfFile(g_block);
    CloseHandle(g_mapping);
    if (!clean || g_inflight.load() != 0) return 0; // something hooks on top of us: stay loaded, only counting
    FreeLibraryAndExitThread(g_self, 0);
}
} // namespace

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID)
{
    if (reason == DLL_PROCESS_ATTACH)
    {
        g_self = module;
        DisableThreadLibraryCalls(module);
        if (HANDLE t = CreateThread(nullptr, 0, Main, nullptr, 0, nullptr)) CloseHandle(t);
    }
    return TRUE;
}
