#pragma once
#include "code/veh_ipc.h"

#include <windows.h>

#include <cstdint>
#include <string>
#include <vector>

// Code filter: which functions of a module run only while you do something in the game.
//
// Every function entry in the module's exception directory (.pdata) gets a one-shot int3, planted
// and handled by veh_agent.dll inside the target (no debugger attached). A function that runs trips
// its int3 once; the agent puts the byte back and marks it. Narrow the candidates by alternating:
//   - let the game idle, then "Remove what ran"   (drops everything that runs all the time)
//   - do the action,       then "Keep what ran"     (keeps only what the action ran)
// until a handful of functions is left. 64-bit targets only.
class CodeFilter
{
public:
    ~CodeFilter() { Stop(); }

    // Arms every function of the module at [base, base+size). False + error on failure.
    bool Start(DWORD pid, const std::string& moduleName, uint64_t base, std::string& error);
    void RemoveRan(); // candidates -= functions that ran since the last step
    void KeepRan();   // candidates  = functions that ran since the last step
    void Reset();     // every function of the module is a candidate again
    void Stop();      // put every byte back and disconnect

    bool Active() const { return m_block != nullptr; }
    bool Busy() const; // the agent hasn't armed the latest table yet
    const std::string& Module() const { return m_module; }
    size_t Total() const { return m_all.size(); }
    size_t Candidates() const { return m_candidates.size(); }
    size_t Armed() const;   // breakpoints in place (some function starts can't be patched)
    // Candidates that ran since the last step (sorted).
    std::vector<uint64_t> RanSinceStep() const;
    const std::vector<uint64_t>& CandidateList() const { return m_candidates; }
    int Step() const { return m_step; }

    // Function starts from the x64 exception directory of a module, sorted; chained entries (the
    // other parts of one function) are left out. Exposed for tests.
    static bool ReadFunctions(HANDLE process, uint64_t base, std::vector<uint64_t>& out, std::string& error);

private:
    void Publish(std::vector<uint64_t> candidates); // new table with these, armed by the agent
    void CloseTable();

    std::string m_module;
    DWORD m_pid = 0;
    HANDLE m_process = nullptr;
    HANDLE m_mapping = nullptr;
    vehipc::Block* m_block = nullptr;

    HANDLE m_tableMap = nullptr;          // current table (kept open so the agent can map it)
    vehipc::FilterEntry* m_table = nullptr;
    uint32_t m_gen = 0;

    std::vector<uint64_t> m_all;          // every function of the module
    std::vector<uint64_t> m_candidates;   // what is left (the current table)
    int m_step = 0;
};
