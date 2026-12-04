#pragma once
// Shared memory between x90 and overlay_agent.dll, the in-game FPS / stats overlay.
//
// The agent counts the game's frames by hooking how it shows them: IDXGISwapChain::Present and
// Present1 (Direct3D 10 / 11 / 12, through the swap chain vtable) and the OpenGL SwapBuffers /
// wglSwapBuffers imports of every loaded module. It draws the numbers in its own small click-through
// window that follows the game's window, so it works the same whatever the game renders with (but not
// over exclusive fullscreen, which nothing else can draw over).
//
// The same agent also shows the C++ scripts' Script GUI widgets in the game: an interactive menu window
// over the game (drawn with Dear ImGui and its own Direct3D 11 device, so again whatever the game uses),
// shown and hidden with a hotkey. x90 lists which scripts' shared blocks to show (by channel, see
// cpphook_ipc.h); the agent opens those blocks itself and edits the widgets in them directly.
//
// x90 writes the settings any time; the agent reads them each refresh and publishes what it
// measures. Setting `stop` makes the agent undo its hooks, close its windows and unload itself.
#include <cstdint>
#include <cwchar>

namespace overlayipc
{
constexpr uint32_t kMagic = 0x4C564F58; // 'XOVL'
constexpr uint32_t kVersion = 2;

// Block::show bits: which lines the overlay draws.
enum Show : uint32_t
{
    kShowFps = 1u << 0,        // frames per second
    kShowFrameTime = 1u << 1,  // average frame time (ms)
    kShowLows = 1u << 2,       // 1% low FPS
    kShowCpu = 1u << 3,        // the game's CPU use
    kShowGpu = 1u << 4,        // the game's 3D engine use on the GPU
    kShowRam = 1u << 5,        // the game's working set
    kShowGraph = 1u << 6,      // frame time graph
    kShowApi = 1u << 7,        // which API was seen presenting, and the resolution
    kShowClock = 1u << 8,      // the time of day
    kShowDefault = kShowFps | kShowFrameTime | kShowLows | kShowCpu | kShowGpu | kShowRam | kShowGraph,
};

// Block::corner
enum Corner : uint32_t { kTopLeft = 0, kTopRight = 1, kBottomLeft = 2, kBottomRight = 3 };

// One script whose widgets the in-game menu shows.
struct MenuSource
{
    uint32_t channel;  // cpphookipc::MappingName channel (0 = the C++ Hooks window's first tab)
    char name[60];     // section title when there is more than one
};
constexpr uint32_t kMaxMenuSources = 32;

// Block::apis bits: what the agent saw presenting frames.
enum Api : uint32_t { kApiDxgi = 1, kApiOpenGl = 2 };

struct Block
{
    uint32_t magic;
    uint32_t version;
    volatile uint32_t ready;       // agent: 1 once its hooks and window are up
    volatile uint32_t stop;        // host: 1 asks the agent to unhook and unload
    volatile uint32_t gone;        // agent: 1 just before it unloads

    // host -> agent
    volatile uint32_t visible;     // 0 hides the overlay (the counting keeps going)
    volatile uint32_t show;        // Show bits
    volatile uint32_t corner;      // Corner
    volatile float scale;          // text size, 1 = normal
    volatile uint32_t opacity;     // background, 0..255
    volatile uint32_t onlyFocused; // 1: hide while another program is in front

    // agent -> host (refreshed about 4 times a second)
    volatile uint32_t apis;        // Api bits seen presenting
    volatile uint32_t hooked;      // Api bits hooked
    volatile float fps;
    volatile float frameMs;
    volatile float low1;           // 1% low FPS
    volatile float cpu;            // % of the whole machine (all cores = 100)
    volatile float gpu;            // %, < 0 when unavailable
    volatile uint64_t ramBytes;    // working set
    volatile uint32_t width, height; // the game's window client size
    volatile uint64_t frames;      // presents counted since injection
    char status[256];              // agent: what it hooked, or why not

    // In-game script menu
    volatile uint32_t menu;        // host: 1 = the menu is available (the hotkey works)
    volatile uint32_t menuOpen;    // either side: 1 = showing. The hotkey flips it; x90 can too
    volatile uint32_t menuKey;     // host: virtual-key code of the hotkey (VK_INSERT by default)
    volatile uint32_t menuError;   // agent: 1 = the menu couldn't start (no Direct3D 11 device)
    volatile uint32_t sourceCount; // host: entries of `sources` in use
    uint32_t pad_;
    MenuSource sources[kMaxMenuSources];
};

inline void MappingName(uint32_t pid, wchar_t* out, size_t count)
{
    swprintf(out, count, L"Local\\x90_overlay2_%u", pid);
}
} // namespace overlayipc
