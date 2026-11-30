#include "code/vehtracer.h"
#include "code/embedded.h"

#include <algorithm>
#include <string>

using namespace vehipc;

int VehTracer::Add(DWORD pid, bool is64, uint64_t address, int size, TraceKind kind, std::string& error)
{
    if (!is64)
    {
        error = "The VEH debugger currently supports 64-bit targets only. Use the Windows debugger.";
        return -1;
    }
    if (kind == TraceKind::Instruction && m_method == 1)
    {
        error = "Tracing an instruction needs a hardware breakpoint: switch the VEH debugger to the hardware "
                "method, or use the Windows debugger.";
        return -1;
    }
    // A different process (or a stopped session) needs a fresh agent connection.
    if (m_running && pid != m_pid) Shutdown();
    m_pid = pid;
    m_is64 = is64;
    if (!m_running)
    {
        if (!EnsureAgent(error)) return -1;
        m_stop = false;
        m_running = true;
        m_poll = std::thread([this]() { PollLoop(); });
    }
    const int slot = ClaimSlot(address, size, kind, error);
    if (slot >= 0) PushConfig();
    return slot;
}

void VehTracer::Remove(int slot)
{
    if (slot < 0 || slot >= kSlots) return;
    const bool any = ReleaseSlot(slot);
    PushConfig();
    if (!any) Shutdown(); // disarm and disconnect once nothing is watched
}

void VehTracer::SetMethod(int method)
{
    m_method = method ? 1 : 0;
    if (m_block)
    {
        m_block->mode = (uint32_t)m_method;
        InterlockedIncrement((volatile LONG*)&m_block->configGen);
    }
}

void VehTracer::Shutdown()
{
    m_stop = true;
    if (m_poll.joinable()) m_poll.join();

    // Disarm the agent (clears the debug registers) but leave it resident - the DLL stays loaded so a
    // later session can reconnect without re-injecting (LoadLibrary wouldn't re-run DllMain anyway).
    if (m_block)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        for (auto& s : m_block->slots) s.active = 0;
        InterlockedIncrement((volatile LONG*)&m_block->configGen);
    }
    if (m_block) { UnmapViewOfFile(m_block); m_block = nullptr; }
    if (m_mapping) { CloseHandle(m_mapping); m_mapping = nullptr; }
    if (m_process) { CloseHandle(m_process); m_process = nullptr; }

    m_running = false;
    ClearSlots();
}

bool VehTracer::EnsureAgent(std::string& error)
{
    m_process = OpenForInjection(m_pid, error);
    if (!m_process) return false;

    // Reconnect to an agent already injected earlier this run, otherwise create a fresh block.
    wchar_t name[64];
    MappingName(m_pid, name, 64);
    bool created = false;
    void* mapping = nullptr;
    m_block = (Block*)MapSharedBlock(name, sizeof(Block), mapping, created, error);
    m_mapping = mapping;
    if (!m_block) { CloseHandle(m_process); m_process = nullptr; return false; }

    if (created)
    {
        m_block->magic = kMagic;
        m_block->version = kVersion;
        m_block->is64 = 1;
        m_block->mode = (uint32_t)m_method;
        m_block->configGen = 0;
        m_block->appliedGen = 0;
        m_block->stop = 0;
        m_block->agentReady = 0;
        m_block->hitSeq = 0;
        for (auto& s : m_block->slots) s = vehipc::Slot{};
        if (!InjectAgent(error)) { Shutdown(); return false; }
    }
    else
    {
        // Reconnecting to a resident agent: make sure it's on our chosen method.
        m_block->mode = (uint32_t)m_method;
        InterlockedIncrement((volatile LONG*)&m_block->configGen);
    }

    // Wait for the agent to signal the handler is live.
    for (int i = 0; i < 300 && !m_block->agentReady; i++) Sleep(10);
    if (!m_block->agentReady) { error = "The VEH agent did not start inside the target."; Shutdown(); return false; }

    m_tail = m_block->hitSeq; // ignore anything from before we connected
    return true;
}

bool VehTracer::InjectAgent(std::string& error)
{
    std::wstring dll;
    return EmbeddedDllPath(101 /*res/app.rc*/, L"veh_agent.dll", L"veh_agent", dll, error) &&
           InjectDll(m_process, dll, 5000, error);
}

void VehTracer::PushConfig()
{
    if (!m_block) return;
    std::lock_guard<std::mutex> lock(m_mutex);
    for (int i = 0; i < kSlots; i++)
    {
        const Slot& s = m_slots[i];
        m_block->slots[i].active = s.used ? 1 : 0;
        m_block->slots[i].size = (uint32_t)s.size;
        m_block->slots[i].kind = s.kind == TraceKind::Writes ? 0 : s.kind == TraceKind::Instruction ? 2 : 1;
        m_block->slots[i].address = s.address;
    }
    InterlockedIncrement((volatile LONG*)&m_block->configGen);
}

void VehTracer::PollLoop()
{
    while (!m_stop)
    {
        uint32_t seq = m_block->hitSeq;
        if (seq != m_tail)
        {
            // If we fell more than a full ring behind, skip forward to the oldest still-present hit.
            if (seq - m_tail > kMaxHits) m_tail = seq - kMaxHits;
            while (m_tail != seq && !m_stop)
            {
                Hit h = m_block->hits[m_tail % kMaxHits]; // copy out
                if (h.slot < (uint32_t)kSlots)
                {
                    TraceRegs r;
                    r.is64 = m_is64;
                    for (int i = 0; i < 16; i++) r.gp[i] = h.gp[i];
                    r.ip = h.ip;
                    r.flags = h.flags;
                    // Execute breakpoints and page-guard faults report the instruction itself.
                    RecordHit((int)h.slot, m_process, r, m_method == 1 || IsInstructionSlot((int)h.slot));
                }
                m_tail++;
            }
        }
        Sleep(8);
    }
}
