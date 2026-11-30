#pragma once
#include "code/tracer.h"
#include "code/veh_ipc.h"

#include <windows.h>

#include <atomic>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

// Opens the target and connects to its veh_agent.dll, injecting it first if this process has none.
// Shared by the VEH debugger and the code filter. Returns the shared block (nullptr + error).
vehipc::Block* ConnectVehAgent(DWORD pid, HANDLE& process, HANDLE& mapping, std::string& error);

// The VEH ("vectored exception handler") debugger. Instead of attaching the Windows debugger, it
// injects veh_agent.dll into the target; the agent installs the breakpoints and a VEH *inside* the
// process and streams hits back through shared memory. No debug port is opened, so simple anti-debug
// checks (IsDebuggerPresent, the debug object) don't see it. 64-bit targets only for now.
class VehTracer : public SlotTracer
{
public:
    ~VehTracer() override { Shutdown(); }

    int Add(DWORD pid, bool is64, uint64_t address, int size, TraceKind kind, std::string& error) override;
    void Remove(int slot) override;
    bool Attached() const override { return m_running; }
    void Shutdown() override;

    // 0 = hardware (DR), 1 = page-guard (software, DR-free). Takes effect on the next arm; if a
    // session is already live it's pushed to the agent immediately.
    void SetMethod(int method);
    int Method() const { return m_method; }

private:
    bool EnsureAgent(std::string& error);  // ConnectVehAgent + our method
    void PushConfig();                     // copy slots into the shared block and bump the generation
    void PollLoop();                       // drain the hit ring and disassemble

    DWORD m_pid = 0;
    int m_method = 0; // 0 = hardware (DR), 1 = page-guard
    HANDLE m_process = nullptr;
    HANDLE m_mapping = nullptr;
    vehipc::Block* m_block = nullptr;
    uint32_t m_tail = 0; // next hit sequence number to consume

    std::thread m_poll;
    std::atomic<bool> m_running{ false };
    std::atomic<bool> m_stop{ false };
};
