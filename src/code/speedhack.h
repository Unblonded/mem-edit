#pragma once
#include "code/detour.h"
#include "core/target.h"

#include <cstdint>
#include <string>
#include <vector>

// Speeds the target's clocks up or down. Each clock function gets a detour to a small machine-code
// stub (no DLL) that calls the original and rescales it:
//     fake = F0 + (real - R0) * speed
// The parameters live in a record the stub reaches through a pointer; changing speed writes a new
// record (R0 = now, F0 = the fake time at now) and swaps the pointer, so time never jumps backwards.
// The real clocks are system-wide, so x90 reads "now" from its own process.
class SpeedHack
{
public:
    struct Hooked
    {
        std::string name;    // "QueryPerformanceCounter", ...
        uint64_t entry = 0;  // 0 = not hooked
        std::string note;    // why not, when not
    };

    bool Install(Process& proc, DetourManager& det, std::string& error);
    bool Installed() const { return m_mem != 0; }
    bool SetSpeed(const Process& proc, double speed, std::string& error);
    double Speed() const { return m_speed; }
    const std::vector<Hooked>& Hooks() const { return m_hooks; }
    // The process went away or was detached: forget everything (its memory is gone or restored).
    void Reset();

private:
    enum Clock { kQpc, kTick64, kTick32, kMm, kClocks };
    struct Params { double speed; int64_t r0, f0, pad; };
    static int64_t ReadReal(Clock c);

    uint64_t m_mem = 0;        // our allocation in the target: stubs | pointer slots | record ring
    uint64_t m_ptrSlot[kClocks] = {};
    uint64_t m_ringBase = 0;
    int m_ringNext = 0;
    Params m_cur[kClocks] = {};
    double m_speed = 1.0;
    std::vector<Hooked> m_hooks;
};
