#pragma once
// The in-game FPS / stats overlay and Script GUI menu, x90's side: injects overlay_agent.dll (embedded in x90.exe) into
// the target and talks to it through the shared block in overlay_ipc.h.
#include "code/overlay_ipc.h"

#include <cstdint>
#include <string>

class OverlayHost
{
public:
    enum class State { Off, Starting, On, Stopping };

    ~OverlayHost() { Detach(); }

    // Injects the agent into `pid` (64-bit only), or reconnects to one already running there.
    bool Start(uint32_t pid, std::string& error);
    // Is an agent (from this or an earlier x90) running in `pid`?
    static bool Running(uint32_t pid);
    // Asks the agent to unhook and unload itself.
    void Stop();
    // x90 lets go of the game (detach, exit); a running overlay stays up in the game.
    void Detach();

    // Call every frame: follows the agent (ready, gone, timed out) and returns where things are.
    State Poll();
    State GetState() const { return m_state; }
    uint32_t Pid() const { return m_pid; }
    const std::string& Error() const { return m_error; }
    // The last Start found an agent already running (from an earlier x90 session): its block keeps the
    // settings it had, so the caller can read back what was showing.
    bool Reconnected() const { return m_reconnected; }
    // The live block (nullptr when not connected). Settings are written straight into it.
    overlayipc::Block* Block() const { return m_block; }

private:
    void Unmap();

    overlayipc::Block* m_block = nullptr;
    void* m_mapping = nullptr;
    uint32_t m_pid = 0;
    State m_state = State::Off;
    unsigned long long m_since = 0; // when Starting / Stopping began (GetTickCount64)
    std::string m_error;
    bool m_reconnected = false;
};
