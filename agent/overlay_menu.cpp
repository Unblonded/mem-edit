// In-game Script GUI menu - see overlay_menu.h.
//
// The window is a borderless, resizable popup that sits over the game's client area (it remembers where
// you put it relative to the game and follows it). It never takes the focus on a click, so the game keeps
// the keyboard, except while you type into a text field: then it takes the focus and hands it back after.
// The hotkey (polled, only while the game is in front) shows and hides it.
#define NOMINMAX
#include <windows.h>
#include <windowsx.h>
#include <d3d11.h>
#include <dwmapi.h>
#include <shellscalingapi.h>

#include <atomic>
#include <cstdio>
#include <vector>

#include "imgui.h"
#include "imgui_impl_dx11.h"
#include "imgui_impl_win32.h"

#include "code/overlay_ipc.h"
#include "code/scriptgui_draw.h"
#include "overlay_menu.h"

#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "shcore.lib")

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

namespace menu
{
namespace
{
overlayipc::Block* g_block;
HMODULE g_self;
HWND (*g_gameWindow)();
HANDLE g_thread;
std::atomic<bool> g_quit{ false };
std::atomic<const void*> g_ownSwap{ nullptr };

HWND g_wnd;
ID3D11Device* g_dev;
ID3D11DeviceContext* g_ctx;
IDXGISwapChain* g_sc;
ID3D11RenderTargetView* g_rtv;
bool g_imgui = false;
UINT g_fontDpi = 0;          // the DPI the font atlas was built for
POINT g_offset{ 0, 0 };      // window's top-left relative to the game's client origin (physical pixels)
bool g_placed = false;       // g_offset holds a position (the user's or the default)
HWND g_returnFocus;          // where the keyboard goes back to after typing in the menu
constexpr wchar_t kClass[] = L"x90_menu";

// ------------------------------------------------------------------ the scripts' shared blocks
struct Mapped
{
    uint32_t channel;
    HANDLE mapping;
    cpphookipc::Block* blk;
};
std::vector<Mapped> g_maps;

cpphookipc::Block* OpenScript(uint32_t channel)
{
    for (const Mapped& m : g_maps)
        if (m.channel == channel) return m.blk;
    wchar_t name[64];
    cpphookipc::MappingName(GetCurrentProcessId(), channel, name, 64);
    HANDLE h = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, name);
    if (!h) return nullptr; // not built yet: tried again next frame
    auto* b = (cpphookipc::Block*)MapViewOfFile(h, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(cpphookipc::Block));
    if (!b)
    {
        CloseHandle(h);
        return nullptr;
    }
    g_maps.push_back({ channel, h, b });
    return b;
}

void CloseScripts()
{
    for (const Mapped& m : g_maps)
    {
        UnmapViewOfFile(m.blk);
        CloseHandle(m.mapping);
    }
    g_maps.clear();
}

// ------------------------------------------------------------------ Direct3D 11
void CreateTarget()
{
    ID3D11Texture2D* back = nullptr;
    if (SUCCEEDED(g_sc->GetBuffer(0, IID_PPV_ARGS(&back))) && back)
    {
        g_dev->CreateRenderTargetView(back, nullptr, &g_rtv);
        back->Release();
    }
}

void FreeTarget()
{
    if (g_rtv) g_rtv->Release();
    g_rtv = nullptr;
}

bool CreateDevice()
{
    HMODULE d3d11 = LoadLibraryW(L"d3d11.dll");
    auto create = d3d11 ? (PFN_D3D11_CREATE_DEVICE_AND_SWAP_CHAIN)GetProcAddress(d3d11, "D3D11CreateDeviceAndSwapChain")
                        : nullptr;
    if (!create) return false;
    DXGI_SWAP_CHAIN_DESC d{};
    d.BufferCount = 2;
    d.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    d.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    d.OutputWindow = g_wnd;
    d.SampleDesc.Count = 1;
    d.Windowed = TRUE;
    d.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    const D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0 };
    HRESULT hr = create(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, levels, 2, D3D11_SDK_VERSION, &d, &g_sc, &g_dev,
                        nullptr, &g_ctx);
    if (FAILED(hr))
        hr = create(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, levels, 2, D3D11_SDK_VERSION, &d, &g_sc, &g_dev, nullptr, &g_ctx);
    if (FAILED(hr)) return false;
    g_ownSwap.store(g_sc); // before the first Present, so the frame counter never sees ours
    CreateTarget();
    return true;
}

void FreeDevice()
{
    FreeTarget();
    if (g_sc) g_sc->Release();
    if (g_ctx) g_ctx->Release();
    if (g_dev) g_dev->Release();
    g_sc = nullptr;
    g_ctx = nullptr;
    g_dev = nullptr;
    g_ownSwap.store(nullptr);
}

// ------------------------------------------------------------------ look (x90's own theme, trimmed)
void ApplyTheme(float scale)
{
    ImGuiStyle& s = ImGui::GetStyle();
    s = ImGuiStyle();
    ImGui::StyleColorsDark();
    s.WindowRounding = 0.f; // the window fills the menu; DWM rounds the corners
    s.ChildRounding = 6.f;
    s.FrameRounding = 5.f;
    s.PopupRounding = 7.f;
    s.ScrollbarRounding = 6.f;
    s.GrabRounding = 4.f;
    s.WindowPadding = ImVec2(14, 12);
    s.FramePadding = ImVec2(9, 3);
    s.ItemSpacing = ImVec2(9, 6);
    s.ItemInnerSpacing = ImVec2(7, 5);
    s.ScrollbarSize = 11.f;
    s.GrabMinSize = 11.f;
    s.WindowBorderSize = 0.f;
    s.FrameBorderSize = 1.f;
    s.PopupBorderSize = 1.f;
    s.SeparatorTextBorderSize = 1.f;
    s.WindowTitleAlign = ImVec2(0.0f, 0.5f);
    s.WindowMenuButtonPosition = ImGuiDir_None;

    auto rgb = [](int r, int g, int b, float a = 1.f) { return ImVec4(r / 255.f, g / 255.f, b / 255.f, a); };
    auto white = [](float a) { return ImVec4(1, 1, 1, a); };
    const ImVec4 accent(0.86f, 0.86f, 0.87f, 1.0f), accentHi(0.97f, 0.97f, 0.97f, 1.0f);
    ImVec4* c = s.Colors;
    c[ImGuiCol_Text] = rgb(232, 232, 232);
    c[ImGuiCol_TextDisabled] = rgb(128, 128, 132);
    c[ImGuiCol_WindowBg] = rgb(17, 17, 18);
    c[ImGuiCol_PopupBg] = rgb(22, 22, 23, 0.98f);
    c[ImGuiCol_Border] = white(0.08f);
    c[ImGuiCol_BorderShadow] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_FrameBg] = white(0.045f);
    c[ImGuiCol_FrameBgHovered] = white(0.075f);
    c[ImGuiCol_FrameBgActive] = white(0.10f);
    c[ImGuiCol_TitleBg] = rgb(24, 24, 26);
    c[ImGuiCol_TitleBgActive] = rgb(24, 24, 26);
    c[ImGuiCol_TitleBgCollapsed] = rgb(24, 24, 26);
    c[ImGuiCol_ScrollbarBg] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_ScrollbarGrab] = white(0.12f);
    c[ImGuiCol_ScrollbarGrabHovered] = white(0.22f);
    c[ImGuiCol_ScrollbarGrabActive] = white(0.40f);
    c[ImGuiCol_CheckMark] = accentHi;
    c[ImGuiCol_SliderGrab] = accent;
    c[ImGuiCol_SliderGrabActive] = accentHi;
    c[ImGuiCol_Button] = white(0.07f);
    c[ImGuiCol_ButtonHovered] = white(0.13f);
    c[ImGuiCol_ButtonActive] = white(0.18f);
    c[ImGuiCol_Header] = white(0.10f);
    c[ImGuiCol_HeaderHovered] = white(0.14f);
    c[ImGuiCol_HeaderActive] = white(0.18f);
    c[ImGuiCol_Separator] = white(0.09f);
    s.ScaleAllSizes(scale);
}

void BuildFonts(UINT dpi)
{
    const float scale = dpi / 96.0f;
    ImGuiIO& io = ImGui::GetIO();
    io.Fonts->Clear();
    ImFont* f = nullptr;
    if (GetFileAttributesW(L"C:\\Windows\\Fonts\\segoeui.ttf") != INVALID_FILE_ATTRIBUTES)
    {
        ImFontConfig cfg;
        cfg.OversampleH = 3;
        cfg.OversampleV = 2;
        cfg.RasterizerMultiply = 1.08f;
        f = io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\segoeui.ttf", 16.f * scale, &cfg);
    }
    if (!f)
    {
        ImFontConfig cfg;
        cfg.SizePixels = 13.f * scale;
        io.Fonts->AddFontDefault(&cfg);
    }
    ImGui_ImplDX11_InvalidateDeviceObjects(); // the next NewFrame rebuilds the atlas texture
    ApplyTheme(scale);
    g_fontDpi = dpi;
}

// ------------------------------------------------------------------ window
UINT MonitorDpi(HWND w)
{
    UINT x = 96, y = 96;
    if (FAILED(GetDpiForMonitor(MonitorFromWindow(w, MONITOR_DEFAULTTONEAREST), MDT_EFFECTIVE_DPI, &x, &y))) return 96;
    return x;
}

POINT GameOrigin(HWND game)
{
    POINT p{ 0, 0 };
    ClientToScreen(game, &p);
    return p;
}

void RememberPlacement()
{
    HWND game = g_gameWindow ? g_gameWindow() : nullptr;
    if (!game) return;
    RECT r;
    GetWindowRect(g_wnd, &r);
    const POINT o = GameOrigin(game);
    g_offset = { r.left - o.x, r.top - o.y };
    g_placed = true;
}

LRESULT CALLBACK WndProc(HWND w, UINT m, WPARAM wp, LPARAM lp)
{
    if (g_imgui && ImGui_ImplWin32_WndProcHandler(w, m, wp, lp)) return 1;
    switch (m)
    {
    case WM_NCCALCSIZE:
        if (wp) return 0; // no frame: the client area is the whole window
        break;
    case WM_NCHITTEST:
    {
        POINT p{ GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        ScreenToClient(w, &p);
        RECT r;
        GetClientRect(w, &r);
        const int edge = MulDiv(6, GetDpiForWindow(w), 96);
        const bool L = p.x < edge, R = p.x >= r.right - edge, T = p.y < edge, B = p.y >= r.bottom - edge;
        if (T && L) return HTTOPLEFT;
        if (T && R) return HTTOPRIGHT;
        if (B && L) return HTBOTTOMLEFT;
        if (B && R) return HTBOTTOMRIGHT;
        if (L) return HTLEFT;
        if (R) return HTRIGHT;
        if (T) return HTTOP;
        if (B) return HTBOTTOM;
        float title = 28.f * GetDpiForWindow(w) / 96.f;
        if (g_imgui && ImGui::GetCurrentContext() && ImGui::GetFontSize() > 0)
            title = ImGui::GetFontSize() + ImGui::GetStyle().FramePadding.y * 2;
        if (p.y < title) return HTCAPTION; // drag by the title bar
        return HTCLIENT;
    }
    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE; // a click doesn't take the keyboard from the game
    case WM_SIZE:
        if (g_sc && wp != SIZE_MINIMIZED)
        {
            FreeTarget();
            g_sc->ResizeBuffers(0, LOWORD(lp), HIWORD(lp), DXGI_FORMAT_UNKNOWN, 0);
            CreateTarget();
        }
        return 0;
    case WM_EXITSIZEMOVE:
        RememberPlacement();
        return 0;
    case WM_DPICHANGED:
    {
        const RECT* s = (const RECT*)lp;
        SetWindowPos(w, nullptr, s->left, s->top, s->right - s->left, s->bottom - s->top, SWP_NOZORDER | SWP_NOACTIVATE);
        return 0;
    }
    case WM_GETMINMAXINFO:
    {
        const int dpi = GetDpiForWindow(w);
        ((MINMAXINFO*)lp)->ptMinTrackSize = { MulDiv(220, dpi, 96), MulDiv(140, dpi, 96) };
        return 0;
    }
    case WM_CLOSE:
        return 0; // only the hotkey or x90 closes it
    }
    return DefWindowProcW(w, m, wp, lp);
}

bool CreateMenuWindow()
{
    WNDCLASSEXW wc{ sizeof(wc) };
    wc.lpfnWndProc = WndProc;
    wc.hInstance = g_self;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.lpszClassName = kClass;
    RegisterClassExW(&wc);
    g_wnd = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, kClass, L"x90 scripts",
                            WS_POPUP | WS_THICKFRAME, 0, 0, 360, 460, nullptr, nullptr, g_self, nullptr);
    if (!g_wnd) return false;
    const DWORD round = 2; // DWMWCP_ROUND
    DwmSetWindowAttribute(g_wnd, 33 /*DWMWA_WINDOW_CORNER_PREFERENCE*/, &round, sizeof(round));
    const BOOL dark = TRUE;
    DwmSetWindowAttribute(g_wnd, 20 /*DWMWA_USE_IMMERSIVE_DARK_MODE*/, &dark, sizeof(dark));
    return true;
}

bool Init()
{
    if (!CreateMenuWindow()) return false;
    if (!CreateDevice()) return false;
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.LogFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    ImGui_ImplWin32_Init(g_wnd);
    ImGui_ImplDX11_Init(g_dev, g_ctx);
    g_imgui = true;
    BuildFonts(GetDpiForWindow(g_wnd));
    return true;
}

void Shutdown()
{
    if (g_imgui)
    {
        ImGui_ImplDX11_Shutdown();
        ImGui_ImplWin32_Shutdown();
        ImGui::DestroyContext();
        g_imgui = false;
    }
    FreeDevice();
    if (g_wnd) DestroyWindow(g_wnd);
    g_wnd = nullptr;
    UnregisterClassW(kClass, g_self);
    CloseScripts();
}

bool GameInFront()
{
    DWORD pid = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &pid);
    return pid == GetCurrentProcessId(); // the game, or this menu
}

void KeyName(uint32_t vk, char* out, int size)
{
    UINT sc = MapVirtualKeyW(vk, MAPVK_VK_TO_VSC);
    LONG lp = (LONG)(sc << 16);
    if ((vk >= VK_PRIOR && vk <= VK_DOWN) || vk == VK_INSERT || vk == VK_DELETE) lp |= 1 << 24; // extended keys
    if (!GetKeyNameTextA(lp, out, size)) _snprintf_s(out, size, _TRUNCATE, "key %u", vk);
}

// Puts the window where it belongs over the game (the default spot the first time).
void Place(HWND game)
{
    const POINT o = GameOrigin(game);
    RECT cur;
    GetWindowRect(g_wnd, &cur);
    if (!g_placed)
    {
        const UINT dpi = MonitorDpi(game);
        g_offset = { MulDiv(24, dpi, 96), MulDiv(24, dpi, 96) };
        g_placed = true;
        SetWindowPos(g_wnd, HWND_TOPMOST, o.x + g_offset.x, o.y + g_offset.y, MulDiv(360, dpi, 96), MulDiv(460, dpi, 96),
                     SWP_NOACTIVATE);
        return;
    }
    if (cur.left != o.x + g_offset.x || cur.top != o.y + g_offset.y)
        SetWindowPos(g_wnd, HWND_TOPMOST, o.x + g_offset.x, o.y + g_offset.y, 0, 0, SWP_NOACTIVATE | SWP_NOSIZE);
}

void DrawFrame()
{
    if (GetDpiForWindow(g_wnd) != g_fontDpi) BuildFonts(GetDpiForWindow(g_wnd));
    ImGui_ImplDX11_NewFrame();
    ImGui_ImplWin32_NewFrame();
    ImGui::NewFrame();

    const ImGuiIO& io = ImGui::GetIO();
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(io.DisplaySize);
    ImGui::Begin("x90 scripts###menu", nullptr,
                 ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoCollapse |
                     ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus);
    const overlayipc::Block& b = *g_block;
    const uint32_t n = b.sourceCount < overlayipc::kMaxMenuSources ? b.sourceCount : overlayipc::kMaxMenuSources;
    struct Shown { cpphookipc::Block* blk; uint32_t index; };
    std::vector<Shown> shown;
    for (uint32_t i = 0; i < n; i++)
        if (cpphookipc::Block* blk = OpenScript(b.sources[i].channel))
            if (scriptgui::WidgetCount(blk)) shown.push_back({ blk, i });
    for (size_t k = 0; k < shown.size(); k++)
    {
        if (shown.size() > 1)
        {
            if (k) ImGui::Spacing();
            char name[sizeof(b.sources[0].name) + 1];
            memcpy(name, (const void*)b.sources[shown[k].index].name, sizeof(b.sources[0].name));
            name[sizeof(b.sources[0].name)] = 0;
            ImGui::SeparatorText(name);
        }
        scriptgui::DrawWidgets(shown[k].blk, (int)(shown[k].index * cpphookipc::kMaxGui));
    }
    if (shown.empty())
    {
        ImGui::TextDisabled("No script has any controls yet.");
        ImGui::TextWrapped("Checkbox(), SliderInt(), Button() and the rest in a C++ script add them here.");
    }
    char key[64];
    KeyName(b.menuKey, key, sizeof(key));
    ImGui::Spacing();
    ImGui::TextDisabled("%s hides this menu", key);
    ImGui::End();
    ImGui::Render();

    const float clear[4] = { 17 / 255.f, 17 / 255.f, 18 / 255.f, 1 };
    g_ctx->OMSetRenderTargets(1, &g_rtv, nullptr);
    g_ctx->ClearRenderTargetView(g_rtv, clear);
    ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
    g_sc->Present(1, 0);

    // Typing into a field needs the keyboard; give it back as soon as that's done.
    HWND fg = GetForegroundWindow();
    if (io.WantTextInput && fg != g_wnd)
    {
        g_returnFocus = fg;
        SetForegroundWindow(g_wnd);
    }
    else if (!io.WantTextInput && fg == g_wnd)
    {
        HWND back = g_returnFocus && IsWindow(g_returnFocus) ? g_returnFocus : g_gameWindow();
        if (back) SetForegroundWindow(back);
    }
}

DWORD WINAPI Thread(LPVOID)
{
    SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    bool started = false, failed = false, keyWas = false, visible = false;
    while (!g_quit.load())
    {
        overlayipc::Block& b = *g_block;

        // The hotkey, only while the game (or this menu) is in front.
        const bool front = GameInFront();
        const bool down = b.menuKey && (GetAsyncKeyState((int)b.menuKey) & 0x8000) != 0;
        if (down && !keyWas && front && b.menu) b.menuOpen = b.menuOpen ? 0 : 1;
        keyWas = down;

        if (b.menu && !started && !failed)
        {
            started = Init();
            if (!started)
            {
                failed = true;
                b.menuError = 1;
                Shutdown();
            }
        }

        if (g_wnd)
        {
            MSG msg;
            while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE))
            {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
        }

        HWND game = g_gameWindow ? g_gameWindow() : nullptr;
        const bool want = started && b.menu && b.menuOpen && game && IsWindowVisible(game) && !IsIconic(game) && front;
        if (!want)
        {
            if (visible) ShowWindow(g_wnd, SW_HIDE);
            visible = false;
            Sleep(30);
            continue;
        }
        Place(game);
        if (!visible)
        {
            ShowWindow(g_wnd, SW_SHOWNOACTIVATE);
            SetWindowPos(g_wnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
            visible = true;
        }
        DrawFrame(); // Present(1) paces this to the monitor
    }
    Shutdown();
    return 0;
}
} // namespace

void Start(overlayipc::Block* block, HMODULE self, HWND (*gameWindow)())
{
    g_block = block;
    g_self = self;
    g_gameWindow = gameWindow;
    g_quit = false;
    g_thread = CreateThread(nullptr, 0, Thread, nullptr, 0, nullptr);
}

bool Stop()
{
    if (!g_thread) return true;
    g_quit = true;
    const bool done = WaitForSingleObject(g_thread, 3000) == WAIT_OBJECT_0;
    CloseHandle(g_thread);
    g_thread = nullptr;
    return done;
}

bool IsOwnSwapChain(const void* swapChain)
{
    return swapChain && swapChain == g_ownSwap.load(std::memory_order_relaxed);
}
} // namespace menu
