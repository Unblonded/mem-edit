#pragma once
// String references: finds the text strings in a module's data sections and the instructions in its
// code that point at them (x64: RIP-relative lea/mov; x86: absolute push/mov). The quickest way into
// unfamiliar code is often "who uses the string 'Game Over'?".
#include "core/target.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

struct StrRef
{
    uint64_t address = 0;       // the instruction
    uint64_t function = 0;      // start of the function it's in (x64 unwind data), 0 if unknown
};

struct StrEntry
{
    uint64_t address = 0;
    std::string text;           // UTF-8 (UTF-16 strings converted)
    bool wide = false;
    std::vector<StrRef> refs;
};

struct StrScanResult
{
    std::string module;
    uint64_t moduleBase = 0;
    std::vector<StrEntry> strings; // ascending address
    size_t totalRefs = 0;
};

struct StrScanOptions
{
    int minLength = 5;
    bool ascii = true;
    bool utf16 = true;
};

class StrRefScanner
{
public:
    ~StrRefScanner();
    // Scans `mod` on a worker thread.
    void Start(const Process& proc, const ModuleInfo& mod, const StrScanOptions& opts);
    void Cancel();
    bool Busy() const { return m_busy; }
    float Progress() const { return m_progress; }
    std::string Status() const;
    std::shared_ptr<const StrScanResult> Result() const;
    void Reset();

    // Synchronous core, for tests.
    static std::shared_ptr<StrScanResult> Scan(const Process& proc, const ModuleInfo& mod, const StrScanOptions& opts,
                                               std::atomic<bool>* cancel, std::atomic<float>* progress,
                                               std::string& error);

private:
    std::thread m_thread;
    std::atomic<bool> m_busy{ false }, m_cancel{ false };
    std::atomic<float> m_progress{ 0 };
    mutable std::mutex m_mutex;
    std::string m_status;
    std::shared_ptr<const StrScanResult> m_result;
};
