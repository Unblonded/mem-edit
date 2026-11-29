#pragma once
#include "core/target.h"
#include "core/values.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

enum class ScanCompare : int
{
    Exact, NotEqual, Greater, Less, Between, Unknown,
    Changed, Unchanged, Increased, Decreased, IncreasedBy, DecreasedBy,
    Count
};

const char* ScanCompareName(ScanCompare c);
bool CompareNeedsValue(ScanCompare c);
bool CompareNeedsTwoValues(ScanCompare c);
bool CompareNeedsPrevious(ScanCompare c);

struct ScanOptions
{
    ValueType type = ValueType::Int32;
    ScanCompare compare = ScanCompare::Exact;
    std::string value1;
    std::string value2;
    bool hexInput = false;
    bool caseSensitive = true;

    bool fastScan = true;       // only check addresses aligned to `alignment`
    int alignment = 4;
    bool requireWritable = true;
    bool includeExecutable = true;
    bool includeImage = true;
    bool includePrivate = true;
    bool includeMapped = false;
    uint64_t startAddress = 0;
    uint64_t endAddress = 0x00007FFFFFFFFFFFull;
};

// Results for one chunk (at most 1 MB) of target memory, stored whichever way is smaller:
//  - dense:  a copy of the chunk's bytes plus one bit per candidate slot (offset / step). Used when
//            most slots match, e.g. "unknown initial value" or a broad first scan. The copy doubles
//            as every result's previous value, so a hit costs a single bit.
//  - sparse: the matching offsets (4 bytes each) and their values.
struct ResultChunk
{
    uint64_t base = 0;      // address of offset 0
    uint32_t span = 0;      // candidate offsets are [0, span)
    uint32_t memLen = 0;    // bytes readable from base for values (span + value size - 1, clipped)
    uint32_t count = 0;     // results in this chunk
    uint64_t first = 0;     // index of this chunk's first result across the whole scan
    bool dense = false;
    std::vector<uint8_t> mem;   // dense: memLen bytes
    std::vector<uint64_t> bits; // dense: bit k = offset k * step is a result
    std::vector<uint32_t> rank; // dense: results before bits[8 * j]
    std::vector<uint32_t> offs; // sparse: ascending offsets
    std::vector<uint8_t> vals;  // sparse: value size bytes per offset

    size_t Bytes() const
    {
        return sizeof(*this) + mem.capacity() + bits.capacity() * 8 + rank.capacity() * 4 + offs.capacity() * 4 +
               vals.capacity();
    }
};

struct ScanState
{
    bool valid = false;
    bool snapshot = false;   // "unknown initial value": every readable slot is a candidate
    ValueType type = ValueType::Int32;
    size_t valueSize = 4;
    size_t step = 4;
    std::vector<ResultChunk> chunks; // ascending addresses, empty chunks dropped
    uint64_t total = 0;
    uint64_t scanNumber = 0;

    size_t Count() const { return (size_t)total; }
    // Result i: its address and the value recorded when it was scanned (valueSize bytes).
    bool At(size_t i, uint64_t& address, const uint8_t** previous = nullptr) const;
    uint64_t Address(size_t i) const { uint64_t a = 0; At(i, a); return a; }
    // Heap bytes held by the results.
    size_t MemoryBytes() const;
};

class Scanner
{
public:
    ~Scanner();

    // Starts an asynchronous scan. `first` = new scan, otherwise filters the current results.
    bool Start(const Process& proc, const ScanOptions& opts, bool first, std::string& error);
    void Cancel();
    // Must be called once per frame from the UI thread: commits finished scans.
    void Update();
    void Reset();
    bool Undo();
    bool CanUndo() const { return m_undo && m_undo->valid; }
    // Keeping the previous results for Undo can double the memory held after a scan.
    bool KeepUndo() const { return m_keepUndo; }
    void SetKeepUndo(bool on) { m_keepUndo = on; if (!on && !m_busy) m_undo.reset(); }
    size_t MemoryBytes() const { return m_state.MemoryBytes() + (m_undo ? m_undo->MemoryBytes() : 0); }

    bool Busy() const { return m_busy; }
    float Progress() const;
    double LastDurationMs() const { return m_lastMs; }
    const std::string& LastError() const { return m_lastError; }

    const ScanState& State() const { return m_state; }
    bool HasResults() const { return m_state.valid; }

private:
    void RunFirst(const Process* proc, ScanOptions opts);
    void RunNext(const Process* proc, ScanOptions opts);
    void Finish(std::unique_ptr<ScanState> st, double ms, const std::string& err);

    ScanState m_state;
    std::unique_ptr<ScanState> m_undo;
    std::unique_ptr<ScanState> m_pending;
    std::mutex m_pendingMutex;
    bool m_pendingReady = false;
    std::string m_pendingError;
    double m_pendingMs = 0;

    std::thread m_thread;
    std::atomic<bool> m_busy{ false };
    std::atomic<bool> m_cancel{ false };
    std::atomic<uint64_t> m_done{ 0 };
    std::atomic<uint64_t> m_total{ 1 };
    double m_lastMs = 0;
    std::string m_lastError;
    bool m_keepUndo = true;
};
