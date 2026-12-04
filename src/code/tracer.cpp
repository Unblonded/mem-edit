#include "code/tracer.h"
#include "code/disasm.h"
#include "core/values.h"

#include <Zydis/Zydis.h>

#include <tlhelp32.h>
#include <algorithm>
#include <cstring>

#ifndef STATUS_WX86_SINGLE_STEP
#define STATUS_WX86_SINGLE_STEP ((DWORD)0x4000001EL)
#endif
#ifndef STATUS_WX86_BREAKPOINT
#define STATUS_WX86_BREAKPOINT ((DWORD)0x4000001FL)
#endif

const char* TraceRegName(int i, bool is64)
{
    static const char* r64[] = { "RAX", "RCX", "RDX", "RBX", "RSP", "RBP", "RSI", "RDI",
                                 "R8",  "R9",  "R10", "R11", "R12", "R13", "R14", "R15" };
    static const char* r32[] = { "EAX", "ECX", "EDX", "EBX", "ESP", "EBP", "ESI", "EDI" };
    if (is64) return i < 16 ? r64[i] : "?";
    return i < 8 ? r32[i] : "?";
}

// ---------------------------------------------------------------------------
// Shared slot bookkeeping.

int SlotTracer::ClaimSlot(uint64_t address, int size, TraceKind kind, std::string& error)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    for (int i = 0; i < kSlots; i++)
    {
        if (m_slots[i].used) continue;
        // Hardware watchpoints must be 1, 2, 4 or 8 bytes and naturally aligned (execute: length 1).
        int len = 8;
        while (len > 1 && (len > size || address % len != 0)) len /= 2;
        if (kind == TraceKind::Instruction) len = 1;
        m_slots[i] = Slot{};
        m_slots[i].used = true;
        m_slots[i].address = address;
        m_slots[i].size = len;
        m_slots[i].kind = kind;
        m_error.clear();
        return i;
    }
    error = "All 4 hardware breakpoints are in use. Close a trace window first.";
    return -1;
}

bool SlotTracer::ReleaseSlot(int slot)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_slots[slot] = Slot{};
    for (const auto& s : m_slots)
        if (s.used) return true;
    return false;
}

void SlotTracer::ClearSlots()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    for (auto& s : m_slots) s = Slot{};
}

void SlotTracer::Clear(int slot)
{
    if (slot < 0 || slot >= kSlots) return;
    std::lock_guard<std::mutex> lock(m_mutex);
    m_slots[slot].hits.clear();
}

std::vector<TraceHit> SlotTracer::Hits(int slot) const
{
    std::vector<TraceHit> out;
    if (slot < 0 || slot >= kSlots) return out;
    std::lock_guard<std::mutex> lock(m_mutex);
    for (const auto& [key, h] : m_slots[slot].hits) out.push_back(h);
    std::sort(out.begin(), out.end(), [](const TraceHit& a, const TraceHit& b) { return a.address < b.address; });
    return out;
}

std::string SlotTracer::Error() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_error;
}

bool SlotTracer::IsInstructionSlot(int slot) const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_slots[slot].used && m_slots[slot].kind == TraceKind::Instruction;
}

void SlotTracer::RecordHit(int slot, HANDLE process, const TraceRegs& regs, bool ipIsStart)
{
    uint64_t watched;
    int size;
    bool instruction;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        Slot& s = m_slots[slot];
        if (!s.used) return;
        instruction = s.kind == TraceKind::Instruction;
        if (!instruction)
        {
            auto it = s.hits.find(regs.ip);
            if (it != s.hits.end())
            {
                it->second.count++;
                it->second.regs = regs;
                return;
            }
        }
        watched = s.address;
        size = s.size;
    }
    // Disassemble outside the lock (it reads the target's memory).
    std::vector<TraceHit> found;
    if (instruction) found = DecodeInstructionTargets(process, m_is64, regs);
    else
    {
        found.push_back(DecodeTraceHit(process, m_is64, regs.ip, regs, watched, size, ipIsStart));
        found.back().count = 1;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    Slot& s = m_slots[slot];
    if (!s.used) return;
    for (TraceHit& h : found)
    {
        const uint64_t key = instruction ? h.address : regs.ip;
        auto it = s.hits.find(key);
        if (it == s.hits.end()) { s.hits.emplace(key, std::move(h)); continue; }
        it->second.count++;
        it->second.regs = h.regs;
        it->second.dataWrite |= h.dataWrite;
    }
}

// ---------------------------------------------------------------------------
// Windows-debugger backend.

int AccessTracer::Add(DWORD pid, bool is64, uint64_t address, int size, TraceKind kind, std::string& error)
{
    // A different process (or a stopped session) needs a fresh debugger thread.
    if (m_thread.joinable() && (!m_running || pid != m_pid)) Shutdown();
    const int slot = ClaimSlot(address, size, kind, error);
    if (slot < 0) return -1;
    m_dirty = true;
    if (!m_thread.joinable())
    {
        m_pid = pid;
        m_is64 = is64;
        m_stop = false;
        m_running = true;
        m_thread = std::thread([this]() { Run(); });
    }
    return slot;
}

void AccessTracer::Remove(int slot)
{
    if (slot < 0 || slot >= kSlots) return;
    const bool any = ReleaseSlot(slot);
    m_dirty = true;
    if (!any) Shutdown(); // detach once nothing is being watched
}

void AccessTracer::Shutdown()
{
    m_stop = true;
    if (m_thread.joinable()) m_thread.join();
    m_running = false;
    ClearSlots();
}

// ---------------------------------------------------------------------------
// Debugger thread. Every Debug API call must happen on this one thread.

void AccessTracer::ApplyToThread(HANDLE thread)
{
    CONTEXT ctx{};
    ctx.ContextFlags = CONTEXT_DEBUG_REGISTERS;
    if (!GetThreadContext(thread, &ctx)) return;

    DWORD64 dr[4] = {};
    DWORD64 dr7 = 0;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        for (int i = 0; i < kSlots; i++)
        {
            const Slot& s = m_slots[i];
            if (!s.used) continue;
            dr[i] = s.address;
            // 00 = execute (length must be 0), 01 = write, 11 = read/write
            DWORD64 rw = s.kind == TraceKind::Instruction ? 0 : s.kind == TraceKind::Writes ? 1 : 3;
            DWORD64 len = s.size == 1 ? 0 : s.size == 2 ? 1 : s.size == 8 ? 2 : 3;
            dr7 |= 1ull << (i * 2);                         // local enable
            dr7 |= (rw << (16 + i * 4)) | (len << (18 + i * 4));
        }
    }
    ctx.Dr0 = dr[0];
    ctx.Dr1 = dr[1];
    ctx.Dr2 = dr[2];
    ctx.Dr3 = dr[3];
    ctx.Dr6 = 0;
    ctx.Dr7 = dr7;
    SetThreadContext(thread, &ctx);
}

void AccessTracer::ApplyAll(bool suspend)
{
    for (auto& [tid, h] : m_threads)
    {
        if (suspend && SuspendThread(h) == (DWORD)-1) continue;
        ApplyToThread(h);
        if (suspend) ResumeThread(h);
    }
}

namespace
{
void FillRegContext(ZydisRegisterContext& rc, const TraceRegs& regs)
{
    for (int i = 0; i < 16; i++)
    {
        rc.values[ZYDIS_REGISTER_RAX + i] = regs.gp[i];
        if (i < 8) rc.values[ZYDIS_REGISTER_EAX + i] = regs.gp[i] & 0xFFFFFFFF;
        else rc.values[ZYDIS_REGISTER_R8D + (i - 8)] = regs.gp[i] & 0xFFFFFFFF;
    }
    rc.values[ZYDIS_REGISTER_RIP] = regs.ip;
    rc.values[ZYDIS_REGISTER_EIP] = regs.ip & 0xFFFFFFFF;
}

// [reg + disp] (no index, not rip-relative): the field offset a pointer scan can start from.
void SetFieldOffset(const ZydisDecodedOperand& op, TraceHit& h)
{
    const ZydisRegister b = op.mem.base;
    if (b == ZYDIS_REGISTER_NONE || b == ZYDIS_REGISTER_RIP || b == ZYDIS_REGISTER_EIP ||
        op.mem.index != ZYDIS_REGISTER_NONE)
        return;
    h.hasFieldOffset = true;
    h.fieldOffset = op.mem.disp.value;
}

// The memory operand of a decoded instruction that touched [watched, watched+size), for its offset.
void FindWatchedOperand(const ZydisDecodedInstruction& ins, const ZydisDecodedOperand* ops, uint64_t insAddr,
                        const ZydisRegisterContext& rc, uint64_t watched, int size, TraceHit& h)
{
    for (int o = 0; o < ins.operand_count_visible; o++)
    {
        if (ops[o].type != ZYDIS_OPERAND_TYPE_MEMORY || ops[o].mem.type != ZYDIS_MEMOP_TYPE_MEM) continue;
        ZyanU64 ea = 0;
        if (ZYAN_SUCCESS(ZydisCalcAbsoluteAddressEx(&ins, &ops[o], insAddr, &rc, &ea)) && ea < watched + size &&
            ea + ops[o].size / 8 > watched)
        {
            SetFieldOffset(ops[o], h);
            return;
        }
    }
}
} // namespace

TraceHit DecodeTraceHit(HANDLE process, bool is64, uint64_t ipAfter, const TraceRegs& regs,
                        uint64_t watched, int watchedSize, bool ipIsStart)
{
    TraceHit hit;
    hit.regs = regs;

    // Page-guard faults point the ip at the faulting instruction itself: decode it directly.
    if (ipIsStart)
    {
        uint8_t ib[16] = {};
        SIZE_T g = 0;
        ReadProcessMemory(process, (LPCVOID)ipAfter, ib, sizeof(ib), &g);
        hit.address = ipAfter;
        ZydisDecoder d2 = MakeDecoder(is64);
        ZydisDecodedInstruction ins;
        ZydisDecodedOperand ops[ZYDIS_MAX_OPERAND_COUNT];
        if (g > 0 && ZYAN_SUCCESS(ZydisDecoderDecodeFull(&d2, ib, g, &ins, ops)))
        {
            hit.length = ins.length;
            hit.bytes.assign(ib, ib + ins.length);
            ZydisFormatter fmt = MakeFormatter();
            hit.text = FormatInsn(fmt, ins, ops, hit.address);
            if (hit.text.empty()) hit.text = BytesToHex(hit.bytes.data(), hit.bytes.size());
            ZydisRegisterContext rc{};
            FillRegContext(rc, regs); // a fault comes before the instruction: registers still as it used them
            FindWatchedOperand(ins, ops, hit.address, rc, watched, watchedSize, hit);
        }
        else
            hit.text = "(could not decode)";
        return hit;
    }

    // The CPU reports data breakpoints *after* the instruction ran, so search
    // backwards for the instruction that ends exactly at ipAfter.
    uint8_t buf[16] = {};
    SIZE_T got = 0;
    uint64_t from = ipAfter >= 15 ? ipAfter - 15 : 0;
    size_t span = (size_t)(ipAfter - from);
    ReadProcessMemory(process, (LPCVOID)from, buf, span, &got);
    if (got != span)
    {
        // Partially unreadable (start of a page): only use the readable tail.
        memset(buf, 0, sizeof(buf));
        for (size_t k = 1; k <= span; k++)
        {
            SIZE_T g = 0;
            if (!ReadProcessMemory(process, (LPCVOID)(ipAfter - k), buf + span - k, k, &g) || g != k) break;
            got = k;
        }
        from = ipAfter - got;
        memmove(buf, buf + (span - got), got);
        span = got;
    }

    ZydisDecoder dec = MakeDecoder(is64);

    ZydisRegisterContext rc{};
    FillRegContext(rc, regs);

    int bestScore = -1, bestLen = 0;
    std::vector<int> tied; // every length with bestScore
    ZydisDecodedInstruction best{};
    ZydisDecodedOperand bestOps[ZYDIS_MAX_OPERAND_COUNT];
    for (size_t k = 1; k <= span; k++)
    {
        ZydisDecodedInstruction ins;
        ZydisDecodedOperand ops[ZYDIS_MAX_OPERAND_COUNT];
        const uint8_t* p = buf + span - k;
        if (!ZYAN_SUCCESS(ZydisDecoderDecodeFull(&dec, p, k, &ins, ops)) || ins.length != k) continue;
        uint64_t insAddr = ipAfter - k;
        int score = 0;
        for (int o = 0; o < ins.operand_count_visible; o++)
        {
            if (ops[o].type != ZYDIS_OPERAND_TYPE_MEMORY || ops[o].mem.type == ZYDIS_MEMOP_TYPE_AGEN) continue;
            score = std::max(score, 1);
            ZyanU64 ea = 0;
            if (ZYAN_SUCCESS(ZydisCalcAbsoluteAddressEx(&ins, &ops[o], insAddr, &rc, &ea)) &&
                ea < watched + watchedSize && ea + ops[o].size / 8 > watched)
                score = 2; // its memory operand really points at the watched bytes
        }
        if (ins.attributes & (ZYDIS_ATTRIB_HAS_REP | ZYDIS_ATTRIB_HAS_REPE | ZYDIS_ATTRIB_HAS_REPNE)) score = std::max(score, 1);
        if (score > bestScore)
        {
            bestScore = score;
            bestLen = (int)k;
            best = ins;
            memcpy(bestOps, ops, sizeof(ops));
            tied.clear();
        }
        if (score == bestScore) tied.push_back((int)k);
    }

    // Several instructions can end at ipAfter and touch the same memory: with and without a prefix
    // (48 89 05 .. "mov qword [rip+x], rax" vs 89 05 .. "mov dword [rip+x], eax"). Decode forward from
    // further back, where instruction boundaries resynchronise, and keep the start those walks land
    // on; if that can't be read, the longest (the prefix belongs to the instruction far more often).
    if (tied.size() > 1)
    {
        int pick = tied.back();
        uint8_t pre[96];
        const uint64_t pf = ipAfter >= sizeof(pre) ? ipAfter - sizeof(pre) : 0;
        const size_t pn = (size_t)(ipAfter - pf);
        SIZE_T pg = 0;
        if (pn > 32 && ReadProcessMemory(process, (LPCVOID)pf, pre, pn, &pg) && pg == pn)
        {
            std::vector<int> votes(tied.size(), 0);
            for (size_t o = 0; o < 32; o++)
            {
                std::vector<size_t> starts;
                size_t at = o;
                while (at < pn)
                {
                    ZydisDecodedInstruction t;
                    if (!ZYAN_SUCCESS(ZydisDecoderDecodeInstruction(&dec, nullptr, pre + at, pn - at, &t))) break;
                    starts.push_back(at);
                    at += t.length;
                }
                if (at != pn) continue; // didn't stay in step with the real stream up to ipAfter
                for (size_t c = 0; c < tied.size(); c++)
                    if (std::find(starts.begin(), starts.end(), pn - (size_t)tied[c]) != starts.end()) votes[c]++;
            }
            size_t bi = tied.size() - 1;
            for (size_t c = 0; c < tied.size(); c++)
                if (votes[c] > votes[bi]) bi = c;
            pick = tied[bi];
        }
        if (pick != bestLen)
        {
            ZydisDecodedInstruction ins;
            ZydisDecodedOperand ops[ZYDIS_MAX_OPERAND_COUNT];
            if (ZYAN_SUCCESS(ZydisDecoderDecodeFull(&dec, buf + span - pick, (size_t)pick, &ins, ops)))
            {
                bestLen = pick;
                best = ins;
                memcpy(bestOps, ops, sizeof(ops));
            }
        }
    }

    if (bestLen == 0)
    {
        hit.address = ipAfter;
        hit.text = "(could not decode)";
        return hit;
    }
    hit.address = ipAfter - bestLen;
    hit.length = bestLen;
    hit.bytes.assign(buf + span - bestLen, buf + span);

    ZydisFormatter fmt = MakeFormatter();
    hit.text = FormatInsn(fmt, best, bestOps, hit.address);
    if (hit.text.empty()) hit.text = BytesToHex(hit.bytes.data(), hit.bytes.size());
    // Registers are as they were after the instruction; fine unless it changed its own base register.
    FindWatchedOperand(best, bestOps, hit.address, rc, watched, watchedSize, hit);
    return hit;
}

std::vector<TraceHit> DecodeInstructionTargets(HANDLE process, bool is64, const TraceRegs& regs)
{
    std::vector<TraceHit> out;
    uint8_t ib[16] = {};
    SIZE_T got = 0;
    for (size_t k = sizeof(ib); k > 0 && !got; k--) // shorter reads at the end of a readable page
        if (!ReadProcessMemory(process, (LPCVOID)regs.ip, ib, k, &got)) got = 0;
    ZydisDecoder dec = MakeDecoder(is64);
    ZydisDecodedInstruction ins;
    ZydisDecodedOperand ops[ZYDIS_MAX_OPERAND_COUNT];
    if (!got || !ZYAN_SUCCESS(ZydisDecoderDecodeFull(&dec, ib, got, &ins, ops))) return out;

    ZydisFormatter fmt = MakeFormatter();
    std::string insText = FormatInsn(fmt, ins, ops, regs.ip);
    if (insText.empty()) insText = BytesToHex(ib, ins.length);
    ZydisRegisterContext rc{};
    FillRegContext(rc, regs);
    // The operands the instruction names, plus the hidden ones of string instructions (movs / stos
    // use rsi / rdi without naming them). Other hidden operands are the stack slots of push / pop /
    // call, which would fill the list with noise. lea only computes an address (AGEN). fs: / gs:
    // operands are relative to a thread block whose base isn't in the registers, so they can't be
    // placed.
    const bool stringOp = (ins.attributes & (ZYDIS_ATTRIB_HAS_REP | ZYDIS_ATTRIB_HAS_REPE | ZYDIS_ATTRIB_HAS_REPNE)) ||
                          ins.mnemonic == ZYDIS_MNEMONIC_MOVSB || ins.mnemonic == ZYDIS_MNEMONIC_MOVSW ||
                          ins.mnemonic == ZYDIS_MNEMONIC_MOVSD || ins.mnemonic == ZYDIS_MNEMONIC_MOVSQ ||
                          ins.mnemonic == ZYDIS_MNEMONIC_STOSB || ins.mnemonic == ZYDIS_MNEMONIC_STOSW ||
                          ins.mnemonic == ZYDIS_MNEMONIC_STOSD || ins.mnemonic == ZYDIS_MNEMONIC_STOSQ ||
                          ins.mnemonic == ZYDIS_MNEMONIC_LODSB || ins.mnemonic == ZYDIS_MNEMONIC_LODSW ||
                          ins.mnemonic == ZYDIS_MNEMONIC_LODSD || ins.mnemonic == ZYDIS_MNEMONIC_LODSQ ||
                          ins.mnemonic == ZYDIS_MNEMONIC_CMPSB || ins.mnemonic == ZYDIS_MNEMONIC_CMPSW ||
                          ins.mnemonic == ZYDIS_MNEMONIC_CMPSD || ins.mnemonic == ZYDIS_MNEMONIC_CMPSQ ||
                          ins.mnemonic == ZYDIS_MNEMONIC_SCASB || ins.mnemonic == ZYDIS_MNEMONIC_SCASW ||
                          ins.mnemonic == ZYDIS_MNEMONIC_SCASD || ins.mnemonic == ZYDIS_MNEMONIC_SCASQ;
    for (int o = 0; o < ins.operand_count; o++)
    {
        const ZydisDecodedOperand& op = ops[o];
        if (op.type != ZYDIS_OPERAND_TYPE_MEMORY || op.mem.type != ZYDIS_MEMOP_TYPE_MEM) continue;
        if (op.visibility != ZYDIS_OPERAND_VISIBILITY_EXPLICIT && !stringOp) continue;
        if (op.mem.segment == ZYDIS_REGISTER_FS || op.mem.segment == ZYDIS_REGISTER_GS) continue;
        ZyanU64 ea = 0;
        if (!ZYAN_SUCCESS(ZydisCalcAbsoluteAddressEx(&ins, &op, regs.ip, &rc, &ea))) continue;
        if (!is64) ea &= 0xFFFFFFFF;
        TraceHit h;
        h.address = ea;
        h.count = 1;
        h.length = ins.length;
        h.bytes.assign(ib, ib + ins.length);
        h.text = insText;
        h.regs = regs;
        h.dataSize = std::max(1, (int)op.size / 8);
        h.dataWrite = (op.actions & ZYDIS_OPERAND_ACTION_MASK_WRITE) != 0;
        SetFieldOffset(op, h);
        out.push_back(std::move(h));
    }
    return out;
}

bool AccessTracer::HandleSingleStep(HANDLE thread)
{
    CONTEXT ctx{};
    ctx.ContextFlags = CONTEXT_FULL | CONTEXT_DEBUG_REGISTERS;
    if (!GetThreadContext(thread, &ctx)) return false;
    DWORD64 bits = ctx.Dr6 & 0xF;
    if (!bits) return false; // not ours (e.g. the program single-steps itself)

    TraceRegs r;
    r.is64 = m_is64;
    if (m_is64)
    {
        const DWORD64 gp[16] = { ctx.Rax, ctx.Rcx, ctx.Rdx, ctx.Rbx, ctx.Rsp, ctx.Rbp, ctx.Rsi, ctx.Rdi,
                                 ctx.R8,  ctx.R9,  ctx.R10, ctx.R11, ctx.R12, ctx.R13, ctx.R14, ctx.R15 };
        memcpy(r.gp, gp, sizeof(gp));
        r.ip = ctx.Rip;
        r.flags = ctx.EFlags;
    }
    else
    {
        WOW64_CONTEXT w{};
        w.ContextFlags = WOW64_CONTEXT_FULL;
        if (Wow64GetThreadContext(thread, &w))
        {
            const DWORD gp[8] = { w.Eax, w.Ecx, w.Edx, w.Ebx, w.Esp, w.Ebp, w.Esi, w.Edi };
            for (int i = 0; i < 8; i++) r.gp[i] = gp[i];
            r.ip = w.Eip;
            r.flags = w.EFlags;
        }
    }

    bool execute = false;
    for (int i = 0; i < kSlots; i++)
    {
        if (!(bits & (1ull << i))) continue;
        execute |= IsInstructionSlot(i);
        RecordHit(i, m_process, r, IsInstructionSlot(i));
    }

    // An execute breakpoint fires *before* the instruction and would fire again forever: the resume
    // flag (RF) lets this one execution through.
    ctx.ContextFlags = CONTEXT_DEBUG_REGISTERS | (execute && m_is64 ? CONTEXT_CONTROL : 0);
    ctx.Dr6 = 0;
    if (execute && m_is64) ctx.EFlags |= 0x10000;
    SetThreadContext(thread, &ctx);
    if (execute && !m_is64)
    {
        WOW64_CONTEXT w{};
        w.ContextFlags = WOW64_CONTEXT_CONTROL;
        if (Wow64GetThreadContext(thread, &w))
        {
            w.EFlags |= 0x10000;
            Wow64SetThreadContext(thread, &w);
        }
    }
    return true;
}

void AccessTracer::Run()
{
    if (!DebugActiveProcess(m_pid))
    {
        DWORD e = GetLastError();
        std::lock_guard<std::mutex> lock(m_mutex);
        m_error = "Could not attach the debugger (error " + std::to_string(e) +
                  "). The process may already be debugged or need administrator rights.";
        m_running = false;
        return;
    }
    DebugSetProcessKillOnExit(FALSE); // never take the target down with us

    bool exited = false;
    bool sawNativeBreak = false, sawWowBreak = false;
    while (!m_stop && !exited)
    {
        DEBUG_EVENT ev{};
        if (!WaitForDebugEvent(&ev, 30))
        {
            if (m_dirty.exchange(false)) ApplyAll(true);
            continue;
        }
        DWORD status = DBG_CONTINUE;
        switch (ev.dwDebugEventCode)
        {
        case CREATE_PROCESS_DEBUG_EVENT:
            if (ev.u.CreateProcessInfo.hFile) CloseHandle(ev.u.CreateProcessInfo.hFile);
            m_process = ev.u.CreateProcessInfo.hProcess;
            m_threads[ev.dwThreadId] = ev.u.CreateProcessInfo.hThread;
            ApplyToThread(ev.u.CreateProcessInfo.hThread);
            break;
        case CREATE_THREAD_DEBUG_EVENT:
            m_threads[ev.dwThreadId] = ev.u.CreateThread.hThread;
            ApplyToThread(ev.u.CreateThread.hThread);
            break;
        case EXIT_THREAD_DEBUG_EVENT:
            m_threads.erase(ev.dwThreadId);
            break;
        case EXIT_PROCESS_DEBUG_EVENT:
            exited = true;
            break;
        case LOAD_DLL_DEBUG_EVENT:
            if (ev.u.LoadDll.hFile) CloseHandle(ev.u.LoadDll.hFile);
            break;
        case EXCEPTION_DEBUG_EVENT:
        {
            DWORD code = ev.u.Exception.ExceptionRecord.ExceptionCode;
            auto it = m_threads.find(ev.dwThreadId);
            if (code == EXCEPTION_SINGLE_STEP || code == STATUS_WX86_SINGLE_STEP)
            {
                bool ours = it != m_threads.end() && HandleSingleStep(it->second);
                status = ours ? DBG_CONTINUE : DBG_EXCEPTION_NOT_HANDLED;
            }
            else if (code == EXCEPTION_BREAKPOINT && !sawNativeBreak)
            {
                sawNativeBreak = true; // the break-in from DebugActiveProcess
            }
            else if (code == STATUS_WX86_BREAKPOINT && !sawWowBreak)
            {
                sawWowBreak = true;
            }
            else
            {
                status = DBG_EXCEPTION_NOT_HANDLED; // the program's own exceptions
            }
            break;
        }
        default:
            break;
        }
        // All threads are frozen while an event is pending: a safe moment to update them.
        if (m_dirty.exchange(false)) ApplyAll(false);
        ContinueDebugEvent(ev.dwProcessId, ev.dwThreadId, status);
    }

    if (!exited)
    {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            for (auto& s : m_slots) s.used = false;
        }
        ApplyAll(true); // clear the debug registers before letting go
        DebugActiveProcessStop(m_pid);
    }
    else
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_error = "Target process exited";
    }
    m_threads.clear();
    m_process = nullptr;
    m_running = false;
}
