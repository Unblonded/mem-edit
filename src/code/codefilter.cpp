#include "code/codefilter.h"
#include "code/embedded.h"
#include "code/vehtracer.h"

#include <algorithm>
#include <cctype>
#include <iterator>

using namespace vehipc;

namespace
{
bool ReadAt(HANDLE h, uint64_t address, void* out, size_t size)
{
    SIZE_T got = 0;
    return ReadProcessMemory(h, (LPCVOID)address, out, size, &got) && got == size;
}

// The agent's handler, and the APIs it calls, live in these: an int3 there would trap forever.
bool IsSystemModule(std::string name)
{
    for (auto& c : name) c = (char)tolower((unsigned char)c);
    for (const char* n : { "ntdll.dll", "kernel32.dll", "kernelbase.dll", "win32u.dll", "veh_agent.dll" })
        if (name == n) return true;
    return false;
}
} // namespace

bool CodeFilter::ReadFunctions(HANDLE process, uint64_t base, std::vector<uint64_t>& out, std::string& error)
{
    out.clear();
    DWORD lfanew = 0;
    IMAGE_NT_HEADERS64 nt{};
    if (!ReadAt(process, base + 0x3C, &lfanew, sizeof(lfanew)) || !ReadAt(process, base + lfanew, &nt, sizeof(nt)) ||
        nt.Signature != IMAGE_NT_SIGNATURE || nt.FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64)
    {
        error = "Not a 64-bit module.";
        return false;
    }
    const IMAGE_DATA_DIRECTORY dir = nt.OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXCEPTION];
    if (!dir.VirtualAddress || dir.Size < sizeof(RUNTIME_FUNCTION))
    {
        error = "The module has no exception directory (.pdata), so its functions can't be listed.";
        return false;
    }
    std::vector<RUNTIME_FUNCTION> pdata(dir.Size / sizeof(RUNTIME_FUNCTION));
    if (!ReadAt(process, base + dir.VirtualAddress, pdata.data(), pdata.size() * sizeof(RUNTIME_FUNCTION)))
    {
        error = "Could not read the exception directory.";
        return false;
    }

    // Chained entries are the later parts of a function that was split up: they aren't entry points.
    // Their UNWIND_INFO has UNW_FLAG_CHAININFO; read the span holding every unwind record at once.
    uint32_t lo = UINT32_MAX, hi = 0;
    for (const auto& f : pdata)
    {
        const uint32_t u = f.UnwindData & ~1u;
        lo = std::min(lo, u);
        hi = std::max(hi, u + 1);
    }
    std::vector<uint8_t> unwind;
    if (lo < hi && hi - lo < (256u << 20))
    {
        unwind.resize(hi - lo);
        if (!ReadAt(process, base + lo, unwind.data(), unwind.size())) unwind.clear();
    }
    out.reserve(pdata.size());
    for (const auto& f : pdata)
    {
        if (!f.BeginAddress || f.UnwindData & 1) continue; // odd = indirect: points into another entry
        const uint32_t u = f.UnwindData - lo;
        if (!unwind.empty() && u < unwind.size() && ((unwind[u] >> 3) & UNW_FLAG_CHAININFO)) continue;
        out.push_back(base + f.BeginAddress);
    }
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    if (out.empty()) error = "No functions found in the exception directory.";
    return !out.empty();
}

bool CodeFilter::Start(DWORD pid, const std::string& moduleName, uint64_t base, std::string& error)
{
    Stop();
    if (IsSystemModule(moduleName))
    {
        error = moduleName + " holds the code the filter itself runs on; pick the game's own module.";
        return false;
    }
    HANDLE probe = OpenProcess(PROCESS_VM_READ | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!probe)
    {
        error = "Could not open the process.";
        return false;
    }
    std::vector<uint64_t> fns;
    const bool ok = ReadFunctions(probe, base, fns, error);
    CloseHandle(probe);
    if (!ok) return false;

    m_block = ConnectVehAgent(pid, m_process, m_mapping, error);
    if (!m_block) return false;
    m_pid = pid;
    m_module = moduleName;
    m_gen = m_block->filterGen;
    m_all = std::move(fns);
    m_step = 0;
    Publish(m_all);
    return true;
}

void CodeFilter::Publish(std::vector<uint64_t> candidates)
{
    m_candidates = std::move(candidates);
    CloseTable();
    const uint32_t gen = m_gen + 1;
    if (!m_candidates.empty())
    {
        wchar_t name[64];
        FilterName(m_pid, gen, name, 64);
        void* map = nullptr;
        bool created = false;
        std::string err;
        m_table = (FilterEntry*)MapSharedBlock(name, m_candidates.size() * sizeof(FilterEntry), map, created, err);
        m_tableMap = map;
        if (m_table)
        {
            for (size_t i = 0; i < m_candidates.size(); i++)
            {
                m_table[i] = FilterEntry{};
                m_table[i].address = m_candidates[i];
            }
        }
    }
    m_gen = gen;
    m_block->filterCount = m_table ? (uint32_t)m_candidates.size() : 0;
    MemoryBarrier();
    m_block->filterGen = gen;
}

void CodeFilter::CloseTable()
{
    if (m_table) UnmapViewOfFile(m_table);
    if (m_tableMap) CloseHandle(m_tableMap);
    m_table = nullptr;
    m_tableMap = nullptr;
}

bool CodeFilter::Busy() const
{
    return m_block && m_block->filterAck != m_gen;
}

size_t CodeFilter::Armed() const
{
    if (!m_table || Busy()) return 0;
    size_t n = 0;
    for (size_t i = 0; i < m_candidates.size(); i++)
        n += m_table[i].armed || m_table[i].hit;
    return n;
}

std::vector<uint64_t> CodeFilter::RanSinceStep() const
{
    std::vector<uint64_t> out;
    if (!m_table || Busy()) return out;
    for (size_t i = 0; i < m_candidates.size(); i++)
        if (m_table[i].hit) out.push_back(m_candidates[i]);
    return out;
}

void CodeFilter::RemoveRan()
{
    if (!Active() || Busy()) return;
    const auto ran = RanSinceStep();
    std::vector<uint64_t> left;
    left.reserve(m_candidates.size());
    std::set_difference(m_candidates.begin(), m_candidates.end(), ran.begin(), ran.end(), std::back_inserter(left));
    m_step++;
    Publish(std::move(left));
}

void CodeFilter::KeepRan()
{
    if (!Active() || Busy()) return;
    m_step++;
    Publish(RanSinceStep());
}

void CodeFilter::Reset()
{
    if (!Active() || Busy()) return;
    m_step = 0;
    Publish(m_all);
}

void CodeFilter::Stop()
{
    if (!m_block) return;
    m_candidates.clear();
    Publish({}); // an empty table: the agent puts every byte back
    for (int i = 0; i < 200 && Busy(); i++) Sleep(10);
    CloseTable();
    UnmapViewOfFile(m_block);
    m_block = nullptr;
    if (m_mapping) CloseHandle(m_mapping);
    if (m_process) CloseHandle(m_process);
    m_mapping = m_process = nullptr;
    m_all.clear();
    m_module.clear();
    m_step = 0;
}
