#pragma once
#include <windows.h>

#include <atomic>
#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

enum class TraceKind
{
    Writes,
    Accesses, // reads or writes
    // An instruction rather than an address: an execute breakpoint on it, recording every address its
    // memory operands touch ("find out what addresses this instruction accesses").
    Instruction,
};

// Register snapshot taken the last time an instruction hit the watchpoint.
struct TraceRegs
{
    uint64_t gp[16] = {}; // rax rcx rdx rbx rsp rbp rsi rdi r8..r15 (x86: eax..edi)
    uint64_t ip = 0;      // instruction pointer *after* the access
    uint64_t flags = 0;
    bool is64 = true;
};

struct TraceHit
{
    uint64_t address = 0;    // start of the instruction that touched the memory
    uint64_t count = 0;
    int length = 0;
    std::string text;        // disassembly
    std::vector<uint8_t> bytes;
    TraceRegs regs;
    // TraceKind::Instruction: `address` is the memory the instruction touched (not the instruction),
    // `dataSize` how many bytes, `dataWrite` whether it writes them. text/bytes are the instruction.
    int dataSize = 0;
    bool dataWrite = false;
    // The memory operand was [register + offset] with no index: the register held the start of a
    // structure and `fieldOffset` is where the value sits in it - the last offset of a pointer path.
    bool hasFieldOffset = false;
    int64_t fieldOffset = 0;
};

// Data breakpoints fire *after* the instruction, so given the instruction pointer afterwards (plus
// the register snapshot and the watched range) this searches backwards for the instruction that
// made the access and disassembles it. Shared by both tracer backends. `process` is read only.
// With ipIsStart=false the ip is the address *after* the access (hardware breakpoint) and we search
// backwards; with ipIsStart=true the ip is the faulting instruction itself (page-guard) and we
// decode it forwards.
TraceHit DecodeTraceHit(HANDLE process, bool is64, uint64_t ipAfter, const TraceRegs& regs,
                        uint64_t watched, int watchedSize, bool ipIsStart = false);

const char* TraceRegName(int i, bool is64);

// For an execute breakpoint (fires before the instruction runs, so regs.ip is the instruction):
// one hit per memory operand, keyed by the address it accesses. Empty if it has no memory operand.
std::vector<TraceHit> DecodeInstructionTargets(HANDLE process, bool is64, const TraceRegs& regs);

// A memory-access tracer: both the Windows-debugger and the injected-VEH backend implement this,
// so the UI can drive either interchangeably.
class ITracer
{
public:
    static constexpr int kSlots = 4;
    virtual ~ITracer() = default;

    // Returns a slot id (0-3) or -1 with `error` set.
    virtual int Add(DWORD pid, bool is64, uint64_t address, int size, TraceKind kind, std::string& error) = 0;
    virtual void Remove(int slot) = 0;
    virtual void Clear(int slot) = 0;
    virtual std::vector<TraceHit> Hits(int slot) const = 0;
    virtual bool Attached() const = 0;
    virtual std::string Error() const = 0;
    virtual void Shutdown() = 0;
};

// Slot bookkeeping and hit recording shared by both backends: the four hardware breakpoint slots,
// each with its results, deduplicated and disassembled as hits arrive.
class SlotTracer : public ITracer
{
public:
    void Clear(int slot) override;
    std::vector<TraceHit> Hits(int slot) const override;
    std::string Error() const override;

protected:
    struct Slot
    {
        bool used = false;
        uint64_t address = 0;
        int size = 4;
        TraceKind kind = TraceKind::Writes;
        // Writes / Accesses: keyed by the ip the CPU reported. Instruction: by the address touched.
        std::map<uint64_t, TraceHit> hits;
    };

    // Takes a free slot for the watch (length rounded to what a debug register can hold), or -1.
    int ClaimSlot(uint64_t address, int size, TraceKind kind, std::string& error);
    bool ReleaseSlot(int slot); // true while any slot is still in use
    void ClearSlots();
    // A breakpoint fired in `slot`. ipIsStart: the ip is the instruction itself (execute breakpoints,
    // page-guard faults) rather than the one after it. Disassembles outside the lock.
    void RecordHit(int slot, HANDLE process, const TraceRegs& regs, bool ipIsStart);
    bool IsInstructionSlot(int slot) const;

    mutable std::mutex m_mutex;
    Slot m_slots[kSlots];
    std::string m_error;
    bool m_is64 = true;
};

// Finds the instructions that write to / access an address, using the CPU's
// hardware debug registers (DR0-DR3). Attaches to the target as a debugger
// while at least one watch is active, and detaches without killing it.
class AccessTracer : public SlotTracer
{
public:
    ~AccessTracer() override { Shutdown(); }

    int Add(DWORD pid, bool is64, uint64_t address, int size, TraceKind kind, std::string& error) override;
    void Remove(int slot) override;
    bool Attached() const override { return m_running; }
    void Shutdown() override;

    static const char* RegName(int i, bool is64) { return TraceRegName(i, is64); }

private:
    void Run();
    void ApplyToThread(HANDLE thread);
    void ApplyAll(bool suspend);
    bool HandleSingleStep(HANDLE thread);

    std::thread m_thread;
    std::atomic<bool> m_running{ false };
    std::atomic<bool> m_stop{ false };
    std::atomic<bool> m_dirty{ false };
    DWORD m_pid = 0;

    // Debugger-thread state
    HANDLE m_process = nullptr;
    std::map<DWORD, HANDLE> m_threads;
};
