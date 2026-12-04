#include "code/overlay.h"
#include "code/embedded.h"

#include <windows.h>

#include <cstring>

using namespace overlayipc;

namespace
{
constexpr unsigned long long kStartTimeoutMs = 15000; // the agent makes dummy D3D devices: give it time
constexpr unsigned long long kStopTimeoutMs = 5000;
} // namespace

void OverlayHost::Unmap()
{
    if (m_block) UnmapViewOfFile(m_block);
    if (m_mapping) CloseHandle((HANDLE)m_mapping);
    m_block = nullptr;
    m_mapping = nullptr;
}

void OverlayHost::Detach()
{
    Unmap();
    m_pid = 0;
    m_state = State::Off;
}

bool OverlayHost::Start(uint32_t pid, std::string& error)
{
    if (m_block && m_pid == pid && (m_state == State::On || m_state == State::Starting)) return true;
    Detach();
    m_error.clear();
    m_reconnected = false;

    HANDLE proc = (HANDLE)OpenForInjection(pid, error);
    if (!proc) return false;
    BOOL wow = FALSE;
    IsWow64Process(proc, &wow);
    if (wow)
    {
        CloseHandle(proc);
        error = "The overlay supports 64-bit programs only.";
        return false;
    }

    wchar_t name[64];
    MappingName(pid, name, 64);
    bool created = false;
    auto* b = (overlayipc::Block*)MapSharedBlock(name, sizeof(overlayipc::Block), m_mapping, created, error);
    if (!b)
    {
        CloseHandle(proc);
        return false;
    }
    m_block = b;
    m_pid = pid;

    // An agent from an earlier session of x90 is still running in there: just reconnect.
    if (!created && b->magic == kMagic && b->version == kVersion && b->ready && !b->gone && !b->stop)
    {
        CloseHandle(proc);
        m_state = State::On;
        m_reconnected = true;
        return true;
    }

    // Fresh block, or the last agent has unloaded: lay it out and load a new one. Settings keep
    // whatever the caller writes next frame; these are the defaults until then.
    memset(b, 0, sizeof(overlayipc::Block));
    b->magic = kMagic;
    b->version = kVersion;
    b->visible = 0; // x90 turns on what it wants right after
    b->show = kShowDefault;
    b->corner = kTopLeft;
    b->scale = 1.0f;
    b->opacity = 170;
    b->onlyFocused = 1;
    b->gpu = -1;
    b->menuKey = 0x2D; // VK_INSERT

    std::wstring dll;
    const bool ok = EmbeddedDllPath(106 /*res/app.rc*/, L"overlay_agent.dll", L"overlay_agent", dll, error) &&
                    InjectDll(proc, dll, 10000, error);
    CloseHandle(proc);
    if (!ok)
    {
        Detach();
        return false;
    }
    m_state = State::Starting;
    m_since = GetTickCount64();
    return true;
}

bool OverlayHost::Running(uint32_t pid)
{
    wchar_t name[64];
    MappingName(pid, name, 64);
    HANDLE h = OpenFileMappingW(FILE_MAP_READ, FALSE, name);
    if (!h) return false;
    bool running = false;
    if (auto* b = (const overlayipc::Block*)MapViewOfFile(h, FILE_MAP_READ, 0, 0, sizeof(overlayipc::Block)))
    {
        running = b->magic == kMagic && b->version == kVersion && b->ready && !b->gone && !b->stop;
        UnmapViewOfFile(b);
    }
    CloseHandle(h);
    return running;
}

void OverlayHost::Stop()
{
    if (!m_block || m_state == State::Off) return;
    m_block->stop = 1;
    m_state = State::Stopping;
    m_since = GetTickCount64();
}

OverlayHost::State OverlayHost::Poll()
{
    if (!m_block) return m_state = State::Off;
    const unsigned long long now = GetTickCount64();
    switch (m_state)
    {
    case State::Starting:
        if (m_block->ready) m_state = State::On;
        else if (now - m_since > kStartTimeoutMs)
        {
            // Most likely an earlier overlay that couldn't unload cleanly (something hooked on top of
            // it) is still in the game: loading the same DLL again doesn't start it a second time.
            m_error = "The overlay didn't start in the game. If it was removed before in this run of the "
                      "game, restart the game and try again.";
            Detach();
        }
        break;
    case State::On:
        if (m_block->gone) Detach(); // unloaded by someone else (another x90)
        break;
    case State::Stopping:
        if (m_block->gone || now - m_since > kStopTimeoutMs) Detach();
        break;
    case State::Off:
        break;
    }
    return m_state;
}
