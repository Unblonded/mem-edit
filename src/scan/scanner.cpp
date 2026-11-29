#include "scan/scanner.h"

#include <algorithm>
#include <bit>
#include <chrono>
#include <cctype>
#include <cmath>
#include <cstring>
#include <type_traits>

#include <malloc.h>

const char* ScanCompareName(ScanCompare c)
{
    switch (c)
    {
    case ScanCompare::Exact: return "Exact value";
    case ScanCompare::NotEqual: return "Not equal to";
    case ScanCompare::Greater: return "Bigger than";
    case ScanCompare::Less: return "Smaller than";
    case ScanCompare::Between: return "Value between";
    case ScanCompare::Unknown: return "Unknown initial value";
    case ScanCompare::Changed: return "Changed value";
    case ScanCompare::Unchanged: return "Unchanged value";
    case ScanCompare::Increased: return "Increased value";
    case ScanCompare::Decreased: return "Decreased value";
    case ScanCompare::IncreasedBy: return "Increased by";
    case ScanCompare::DecreasedBy: return "Decreased by";
    default: return "?";
    }
}

bool CompareNeedsValue(ScanCompare c)
{
    switch (c)
    {
    case ScanCompare::Exact: case ScanCompare::NotEqual: case ScanCompare::Greater:
    case ScanCompare::Less: case ScanCompare::Between: case ScanCompare::IncreasedBy:
    case ScanCompare::DecreasedBy:
        return true;
    default:
        return false;
    }
}

bool CompareNeedsTwoValues(ScanCompare c) { return c == ScanCompare::Between; }

bool CompareNeedsPrevious(ScanCompare c)
{
    return c == ScanCompare::Changed || c == ScanCompare::Unchanged || c == ScanCompare::Increased ||
           c == ScanCompare::Decreased || c == ScanCompare::IncreasedBy || c == ScanCompare::DecreasedBy;
}

namespace
{
struct Ctx
{
    ValueType type = ValueType::Int32;
    ScanCompare cmp = ScanCompare::Exact;
    size_t vsize = 4;
    size_t step = 4;
    ParsedValue v1, v2;
    uint8_t a[8] = {}, b[8] = {};
    double tol = 0;
    bool cs = true;
};

template <typename T>
inline bool MatchNum(const Ctx& c, T cur, T prev)
{
    T a, b;
    memcpy(&a, c.a, sizeof(T));
    memcpy(&b, c.b, sizeof(T));
    if constexpr (std::is_floating_point_v<T>)
    {
        if (std::isnan(cur)) return false;
        switch (c.cmp)
        {
        case ScanCompare::Exact: return std::fabs((double)cur - (double)a) < c.tol;
        case ScanCompare::NotEqual: return !(std::fabs((double)cur - (double)a) < c.tol);
        case ScanCompare::Greater: return cur > a;
        case ScanCompare::Less: return cur < a;
        case ScanCompare::Between: return cur >= a && cur <= b;
        case ScanCompare::Unknown: return true;
        case ScanCompare::Changed: return cur != prev;
        case ScanCompare::Unchanged: return cur == prev;
        case ScanCompare::Increased: return cur > prev;
        case ScanCompare::Decreased: return cur < prev;
        case ScanCompare::IncreasedBy: return std::fabs(((double)cur - (double)prev) - (double)a) < c.tol;
        case ScanCompare::DecreasedBy: return std::fabs(((double)prev - (double)cur) - (double)a) < c.tol;
        default: return false;
        }
    }
    else
    {
        switch (c.cmp)
        {
        case ScanCompare::Exact: return cur == a;
        case ScanCompare::NotEqual: return cur != a;
        case ScanCompare::Greater: return cur > a;
        case ScanCompare::Less: return cur < a;
        case ScanCompare::Between: return cur >= a && cur <= b;
        case ScanCompare::Unknown: return true;
        case ScanCompare::Changed: return cur != prev;
        case ScanCompare::Unchanged: return cur == prev;
        case ScanCompare::Increased: return cur > prev;
        case ScanCompare::Decreased: return cur < prev;
        case ScanCompare::IncreasedBy: return (T)(cur - prev) == a;
        case ScanCompare::DecreasedBy: return (T)(prev - cur) == a;
        default: return false;
        }
    }
}

inline bool PatternAt(const Ctx& c, const uint8_t* p)
{
    const auto& v = c.v1;
    size_t n = v.bytes.size();
    if (c.cs)
    {
        for (size_t i = 0; i < n; i++)
            if (v.mask[i] && p[i] != v.bytes[i]) return false;
    }
    else
    {
        for (size_t i = 0; i < n; i++)
            if (v.mask[i] && tolower(p[i]) != tolower(v.bytes[i])) return false;
    }
    return true;
}

inline bool MatchBytes(const Ctx& c, const uint8_t* cur, const uint8_t* prev)
{
    switch (c.cmp)
    {
    case ScanCompare::Exact: return PatternAt(c, cur);
    case ScanCompare::NotEqual: return !PatternAt(c, cur);
    case ScanCompare::Changed: return memcmp(cur, prev, c.vsize) != 0;
    case ScanCompare::Unchanged: return memcmp(cur, prev, c.vsize) == 0;
    default: return false;
    }
}

template <typename T>
bool MatchT(const Ctx& c, const uint8_t* cur, const uint8_t* prev)
{
    T x, y{};
    memcpy(&x, cur, sizeof(T));
    if (prev) memcpy(&y, prev, sizeof(T));
    return MatchNum<T>(c, x, y);
}

using MatchFn = bool (*)(const Ctx&, const uint8_t*, const uint8_t*);

MatchFn PickMatcher(ValueType t)
{
    switch (t)
    {
    case ValueType::Int8: return &MatchT<int8_t>;
    case ValueType::UInt8: return &MatchT<uint8_t>;
    case ValueType::Int16: return &MatchT<int16_t>;
    case ValueType::UInt16: return &MatchT<uint16_t>;
    case ValueType::Int32: return &MatchT<int32_t>;
    case ValueType::UInt32: return &MatchT<uint32_t>;
    case ValueType::Int64: return &MatchT<int64_t>;
    case ValueType::UInt64: return &MatchT<uint64_t>;
    case ValueType::Float: return &MatchT<float>;
    case ValueType::Double: return &MatchT<double>;
    default: return &MatchBytes;
    }
}


// Collects match offsets (relative to the chunk being scanned).
struct Output
{
    std::vector<uint32_t>* offs;
    void Add(uint64_t at, const uint8_t*, size_t) { offs->push_back((uint32_t)at); }
};

// Scans one contiguous, fully-readable run. Positions are relative to `buf`;
// candidates are positions p in [from, posLimit) with p + vsize <= runEnd.
template <typename T>
void ScanRunNum(const Ctx& c, const uint8_t* buf, size_t from, size_t posLimit, size_t runEnd, Output& out)
{
    if (runEnd < sizeof(T)) return;
    size_t last = std::min(posLimit, runEnd - sizeof(T) + 1);
    size_t step = c.step;
    size_t p = (from + step - 1) / step * step;
    if (c.cmp == ScanCompare::Unknown)
    {
        for (; p < last; p += step) out.offs->push_back((uint32_t)p);
        return;
    }
    for (; p < last; p += step)
    {
        T cur;
        memcpy(&cur, buf + p, sizeof(T));
        if (MatchNum<T>(c, cur, T{})) out.Add(p, buf + p, sizeof(T));
    }
}

void ScanRunBytes(const Ctx& c, const uint8_t* buf, size_t from, size_t posLimit, size_t runEnd, Output& out)
{
    size_t n = c.vsize;
    if (runEnd < n) return;
    size_t last = std::min(posLimit, runEnd - n + 1);
    bool fastFirst = c.cmp == ScanCompare::Exact && c.cs && !c.v1.mask.empty() && c.v1.mask[0];
    uint8_t first = c.v1.bytes.empty() ? 0 : c.v1.bytes[0];
    for (size_t p = from; p < last; p++)
    {
        if (fastFirst)
        {
            const void* hit = memchr(buf + p, first, last - p);
            if (!hit) break;
            p = (const uint8_t*)hit - buf;
        }
        if (MatchBytes(c, buf + p, nullptr)) out.Add(p, buf + p, n);
    }
}

void ScanRun(const Ctx& c, const uint8_t* buf, size_t from, size_t posLimit, size_t runEnd, Output& out)
{
    switch (c.type)
    {
    case ValueType::Int8: ScanRunNum<int8_t>(c, buf, from, posLimit, runEnd, out); break;
    case ValueType::UInt8: ScanRunNum<uint8_t>(c, buf, from, posLimit, runEnd, out); break;
    case ValueType::Int16: ScanRunNum<int16_t>(c, buf, from, posLimit, runEnd, out); break;
    case ValueType::UInt16: ScanRunNum<uint16_t>(c, buf, from, posLimit, runEnd, out); break;
    case ValueType::Int32: ScanRunNum<int32_t>(c, buf, from, posLimit, runEnd, out); break;
    case ValueType::UInt32: ScanRunNum<uint32_t>(c, buf, from, posLimit, runEnd, out); break;
    case ValueType::Int64: ScanRunNum<int64_t>(c, buf, from, posLimit, runEnd, out); break;
    case ValueType::UInt64: ScanRunNum<uint64_t>(c, buf, from, posLimit, runEnd, out); break;
    case ValueType::Float: ScanRunNum<float>(c, buf, from, posLimit, runEnd, out); break;
    case ValueType::Double: ScanRunNum<double>(c, buf, from, posLimit, runEnd, out); break;
    default: ScanRunBytes(c, buf, from, posLimit, runEnd, out); break;
    }
}

// A byte range [begin, end) of a read buffer that could not be read (whole pages).
struct Gap
{
    size_t begin, end;
};

// Reads len bytes at addr. Unreadable pages are zeroed and listed in `gaps`. Returns the bytes read.
// Page granularity instead of a per-byte mask: a partly readable 1 MB chunk costs a few Gap entries,
// not another megabyte.
size_t ReadChunk(const Process* proc, uint64_t addr, uint8_t* buf, size_t len, std::vector<Gap>& gaps)
{
    gaps.clear();
    if (proc->ReadExact(addr, buf, len)) return len;
    size_t got = 0;
    uint64_t cur = addr, end = addr + len;
    while (cur < end)
    {
        uint64_t pageEnd = (cur & ~0xFFFull) + 0x1000;
        size_t n = (size_t)(std::min(pageEnd, end) - cur);
        uint8_t* dst = buf + (cur - addr);
        if (proc->ReadExact(cur, dst, n)) got += n;
        else
        {
            memset(dst, 0, n);
            size_t b = (size_t)(cur - addr);
            if (!gaps.empty() && gaps.back().end == b) gaps.back().end = b + n;
            else gaps.push_back({ b, b + n });
        }
        cur += n;
    }
    return got;
}

// True when [b, e) overlaps a gap. `gi` walks forward; call with ascending b.
inline bool HitsGap(const std::vector<Gap>& gaps, size_t& gi, size_t b, size_t e)
{
    while (gi < gaps.size() && gaps[gi].end <= b) gi++;
    return gi < gaps.size() && gaps[gi].begin < e;
}

// Scans each readable run of a chunk buffer. Candidate offsets are [0, scanLen); bufLen bytes loaded.
void ScanChunk(const Ctx& c, const uint8_t* buf, size_t scanLen, size_t bufLen, const std::vector<Gap>& gaps, Output& out)
{
    size_t s = 0;
    for (const Gap& g : gaps)
    {
        if (g.begin > s) ScanRun(c, buf, s, scanLen, g.begin, out);
        s = g.end;
    }
    if (s < bufLen) ScanRun(c, buf, s, scanLen, bufLen, out);
}

bool BuildCtx(const ScanOptions& o, Ctx& c, std::string& err)
{
    c.type = o.type;
    c.cmp = o.compare;
    c.cs = o.caseSensitive;
    if (CompareNeedsValue(o.compare))
    {
        c.v1 = ParseValue(o.type, o.value1, o.hexInput);
        if (!c.v1.ok) { err = "Invalid value: '" + o.value1 + "'"; return false; }
        if (CompareNeedsTwoValues(o.compare))
        {
            c.v2 = ParseValue(o.type, o.value2, o.hexInput);
            if (!c.v2.ok) { err = "Invalid second value: '" + o.value2 + "'"; return false; }
        }
    }
    if (IsNumeric(o.type))
    {
        c.vsize = ValueTypeSize(o.type);
        c.step = o.fastScan ? (size_t)std::max(1, o.alignment) : 1;
        if (c.v1.ok) memcpy(c.a, c.v1.bytes.data(), c.vsize);
        if (c.v2.ok) memcpy(c.b, c.v2.bytes.data(), c.vsize);
        c.tol = c.v1.floatTolerance;
        if (c.cmp == ScanCompare::Between)
        {
            double x = NumericAsDouble(o.type, c.a), y = NumericAsDouble(o.type, c.b);
            if (x > y) std::swap(c.a, c.b);
        }
    }
    else
    {
        if (o.compare == ScanCompare::Unknown) { err = "Unknown initial value requires a numeric type"; return false; }
        if (o.compare != ScanCompare::Exact && o.compare != ScanCompare::NotEqual &&
            o.compare != ScanCompare::Changed && o.compare != ScanCompare::Unchanged)
        {
            err = "This comparison is not supported for strings / byte arrays";
            return false;
        }
        c.step = 1;
        c.vsize = c.v1.ok ? c.v1.bytes.size() : 0;
    }
    return true;
}

// Scratch space owned by one worker thread and reused for every chunk it handles, so a scan
// allocates a handful of buffers per thread instead of several per chunk.
struct Workspace
{
    std::vector<uint8_t> buf;
    std::vector<Gap> gaps;
    std::vector<uint32_t> offs;
};

template <typename Fn>
void ParallelFor(size_t count, Fn&& fn)
{
    unsigned n = std::max(1u, std::min<unsigned>(std::thread::hardware_concurrency(), 32));
    if (count < n) n = (unsigned)std::max<size_t>(1, count);
    std::atomic<size_t> next{ 0 };
    std::vector<std::thread> pool;
    for (unsigned t = 0; t < n; t++)
    {
        pool.emplace_back([&]() {
            Workspace ws;
            for (;;)
            {
                size_t i = next.fetch_add(1);
                if (i >= count) break;
                fn(i, ws);
            }
        });
    }
    for (auto& th : pool) th.join();
}

struct WorkItem
{
    uint64_t base;
    uint32_t span;
    uint32_t memLen;
};

// 1 MB keeps each worker's scratch small and lets the dense/sparse choice adapt to local density.
constexpr size_t kChunk = 1024 * 1024;

void BuildRank(ResultChunk& ch)
{
    ch.rank.assign((ch.bits.size() + 7) / 8, 0);
    uint32_t sum = 0;
    for (size_t w = 0; w < ch.bits.size(); w++)
    {
        if ((w & 7) == 0) ch.rank[w >> 3] = sum;
        sum += (uint32_t)std::popcount(ch.bits[w]);
    }
}

// Stores a chunk's matches the cheaper way. mem[0] is the byte at offset memOff of the chunk
// (dense needs memOff == 0 and all memLen bytes).
void BuildChunk(ResultChunk& ch, const uint8_t* mem, size_t memOff, const std::vector<uint32_t>& offs, size_t vs,
                size_t step, bool allowDense)
{
    ch.count = (uint32_t)offs.size();
    if (!ch.count) return;
    const size_t slots = (ch.span + step - 1) / step;
    const size_t words = (slots + 63) / 64;
    const size_t denseCost = ch.memLen + words * 8 + (words / 8 + 1) * 4;
    const size_t sparseCost = (size_t)ch.count * (4 + vs);
    if (allowDense && memOff == 0 && denseCost < sparseCost)
    {
        ch.dense = true;
        ch.mem.assign(mem, mem + ch.memLen);
        ch.bits.assign(words, 0);
        for (uint32_t o : offs)
        {
            size_t k = o / step;
            ch.bits[k >> 6] |= 1ull << (k & 63);
        }
        BuildRank(ch);
    }
    else
    {
        ch.offs.assign(offs.begin(), offs.end());
        ch.vals.resize((size_t)ch.count * vs);
        for (size_t k = 0; k < ch.count; k++) memcpy(&ch.vals[k * vs], mem + (offs[k] - memOff), vs);
    }
}

// Drops empty chunks and numbers the results.
void Finalize(ScanState& st)
{
    st.chunks.erase(std::remove_if(st.chunks.begin(), st.chunks.end(), [](const ResultChunk& c) { return c.count == 0; }),
                    st.chunks.end());
    st.chunks.shrink_to_fit();
    st.total = 0;
    for (auto& c : st.chunks)
    {
        c.first = st.total;
        st.total += c.count;
    }
}
} // namespace

bool ScanState::At(size_t i, uint64_t& address, const uint8_t** previous) const
{
    if (i >= total) return false;
    auto it = std::upper_bound(chunks.begin(), chunks.end(), (uint64_t)i,
                               [](uint64_t v, const ResultChunk& c) { return v < c.first; });
    const ResultChunk& c = *(it - 1);
    uint32_t k = (uint32_t)(i - c.first);
    size_t off;
    if (!c.dense)
    {
        off = c.offs[k];
        if (previous) *previous = c.vals.data() + (size_t)k * valueSize;
    }
    else
    {
        // Last 8-word block whose running count is <= k, then the k-th set bit from there.
        size_t j = (size_t)(std::upper_bound(c.rank.begin(), c.rank.end(), k) - c.rank.begin()) - 1;
        uint32_t left = k - c.rank[j];
        size_t w = j * 8;
        for (;; w++)
        {
            uint32_t pc = (uint32_t)std::popcount(c.bits[w]);
            if (left < pc) break;
            left -= pc;
        }
        uint64_t x = c.bits[w];
        for (uint32_t n = 0; n < left; n++) x &= x - 1;
        off = (w * 64 + (size_t)std::countr_zero(x)) * step;
        if (previous) *previous = c.mem.data() + off;
    }
    address = c.base + off;
    return true;
}

size_t ScanState::MemoryBytes() const
{
    size_t n = chunks.capacity() * sizeof(ResultChunk);
    for (const auto& c : chunks) n += c.Bytes() - sizeof(ResultChunk);
    return n;
}

Scanner::~Scanner()
{
    Cancel();
    if (m_thread.joinable()) m_thread.join();
}

float Scanner::Progress() const
{
    uint64_t t = m_total.load();
    return t ? (float)((double)m_done.load() / (double)t) : 0.f;
}

void Scanner::Cancel() { m_cancel = true; }

void Scanner::Reset()
{
    if (m_busy) return;
    m_state = ScanState{};
    m_undo.reset();
    m_lastError.clear();
    _heapmin();
}

bool Scanner::Undo()
{
    if (m_busy || !m_undo) return false;
    m_state = std::move(*m_undo);
    m_undo.reset();
    _heapmin();
    return true;
}

bool Scanner::Start(const Process& proc, const ScanOptions& opts, bool first, std::string& error)
{
    if (m_busy) { error = "A scan is already running"; return false; }
    if (!proc.IsOpen()) { error = "No process attached"; return false; }
    if (m_thread.joinable()) m_thread.join();

    if (first)
    {
        if (CompareNeedsPrevious(opts.compare)) { error = "That comparison needs a previous scan"; return false; }
    }
    else
    {
        if (!m_state.valid) { error = "No previous scan"; return false; }
        if (opts.compare == ScanCompare::Unknown) { error = "'Unknown initial value' is only for a first scan"; return false; }
        if (opts.type != m_state.type) { error = "Value type differs from the previous scan"; return false; }
    }
    Ctx c;
    if (!BuildCtx(opts, c, error)) return false;
    if (!first && !IsNumeric(opts.type) && c.vsize != 0 && c.vsize != m_state.valueSize)
    {
        error = "Pattern length differs from the previous scan";
        return false;
    }

    // A new first scan replaces everything: free the old results (and undo) before allocating new
    // ones so the two never coexist at the peak.
    if (first)
    {
        m_state = ScanState{};
        m_undo.reset();
        _heapmin();
    }

    m_cancel = false;
    m_done = 0;
    m_total = 1;
    m_busy = true;
    m_lastError.clear();
    const Process* p = &proc;
    if (first) m_thread = std::thread([this, p, opts]() { RunFirst(p, opts); });
    else m_thread = std::thread([this, p, opts]() { RunNext(p, opts); });
    return true;
}

void Scanner::Finish(std::unique_ptr<ScanState> st, double ms, const std::string& err)
{
    std::lock_guard<std::mutex> lock(m_pendingMutex);
    m_pending = std::move(st);
    m_pendingMs = ms;
    m_pendingError = err;
    m_pendingReady = true;
}

void Scanner::Update()
{
    {
        std::lock_guard<std::mutex> lock(m_pendingMutex);
        if (!m_pendingReady) return;
        m_pendingReady = false;
    }
    if (m_thread.joinable()) m_thread.join();
    m_lastError = m_pendingError;
    m_lastMs = m_pendingMs;
    if (m_pending)
    {
        if (m_state.valid && m_keepUndo) m_undo = std::make_unique<ScanState>(std::move(m_state));
        else m_undo.reset();
        m_state = std::move(*m_pending);
        m_pending.reset();
    }
    _heapmin(); // hand freed scratch and old results back to the OS
    m_busy = false;
}

void Scanner::RunFirst(const Process* proc, ScanOptions o)
{
    auto t0 = std::chrono::steady_clock::now();
    Ctx c;
    std::string err;
    BuildCtx(o, c, err);
    const size_t vs = c.vsize;
    const size_t overlap = vs > 0 ? vs - 1 : 0;

    std::vector<WorkItem> items;
    uint64_t total = 0;
    for (const auto& r : proc->QueryRegions(true))
    {
        if (!IsReadable(r.protect)) continue;
        if (o.requireWritable && !IsWritable(r.protect)) continue;
        if (!o.includeExecutable && IsExecutable(r.protect)) continue;
        if (r.type == MEM_IMAGE && !o.includeImage) continue;
        if (r.type == MEM_PRIVATE && !o.includePrivate) continue;
        if (r.type == MEM_MAPPED && !o.includeMapped) continue;
        uint64_t b = std::max(r.base, o.startAddress);
        uint64_t e = std::min(r.base + r.size, o.endAddress);
        if (b >= e) continue;
        for (uint64_t x = b; x < e; x += kChunk)
        {
            uint32_t span = (uint32_t)std::min<uint64_t>(kChunk, e - x);
            uint32_t memLen = (uint32_t)std::min<uint64_t>(span + overlap, e - x);
            items.push_back({ x, span, memLen });
            total += span;
        }
    }
    m_total = std::max<uint64_t>(1, total);

    auto st = std::make_unique<ScanState>();
    st->type = o.type;
    st->valueSize = vs;
    st->step = c.step;
    st->scanNumber = 1;
    st->snapshot = o.compare == ScanCompare::Unknown;
    st->chunks.resize(items.size());

    ParallelFor(items.size(), [&](size_t i, Workspace& ws) {
        if (m_cancel) return;
        const WorkItem& it = items[i];
        ResultChunk& ch = st->chunks[i];
        ch.base = it.base;
        ch.span = it.span;
        ch.memLen = it.memLen;
        if (ws.buf.size() < it.memLen) ws.buf.resize(it.memLen);
        if (ReadChunk(proc, it.base, ws.buf.data(), it.memLen, ws.gaps) > 0)
        {
            ws.offs.clear();
            Output out{ &ws.offs };
            ScanChunk(c, ws.buf.data(), it.span, it.memLen, ws.gaps, out);
            BuildChunk(ch, ws.buf.data(), 0, ws.offs, vs, c.step, true);
        }
        m_done += it.span;
    });

    if (m_cancel)
    {
        st.reset();
        Finish(nullptr, 0, "Scan cancelled");
        return;
    }

    Finalize(*st);
    st->valid = true;
    double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    Finish(std::move(st), ms, {});
}

void Scanner::RunNext(const Process* proc, ScanOptions o)
{
    auto t0 = std::chrono::steady_clock::now();
    const ScanState& old = m_state; // read-only while busy
    Ctx c;
    std::string err;
    BuildCtx(o, c, err);
    c.vsize = old.valueSize;
    c.step = old.step;
    const size_t vs = old.valueSize, step = old.step;
    const MatchFn match = PickMatcher(old.type);

    auto st = std::make_unique<ScanState>();
    st->type = old.type;
    st->valueSize = vs;
    st->step = step;
    st->scanNumber = old.scanNumber + 1;
    st->chunks.resize(old.chunks.size());

    uint64_t total = 0;
    for (const auto& oc : old.chunks) total += oc.span;
    m_total = std::max<uint64_t>(1, total);

    ParallelFor(old.chunks.size(), [&](size_t i, Workspace& ws) {
        if (m_cancel) return;
        const ResultChunk& oc = old.chunks[i];
        ResultChunk& ch = st->chunks[i];
        ch.base = oc.base;
        ch.span = oc.span;
        ch.memLen = oc.memLen;
        ws.offs.clear();
        size_t gi = 0;

        if (oc.dense)
        {
            // Re-read the whole chunk and test every remaining slot against the stored copy.
            if (ws.buf.size() < oc.memLen) ws.buf.resize(oc.memLen);
            if (ReadChunk(proc, oc.base, ws.buf.data(), oc.memLen, ws.gaps) > 0)
            {
                const uint8_t* cur = ws.buf.data();
                for (size_t w = 0; w < oc.bits.size(); w++)
                {
                    for (uint64_t x = oc.bits[w]; x; x &= x - 1)
                    {
                        size_t off = (w * 64 + (size_t)std::countr_zero(x)) * step;
                        if (HitsGap(ws.gaps, gi, off, off + vs)) continue;
                        if (match(c, cur + off, oc.mem.data() + off)) ws.offs.push_back((uint32_t)off);
                    }
                }
                BuildChunk(ch, cur, 0, ws.offs, vs, step, true);
            }
        }
        else
        {
            // Only read the span the remaining results cover.
            const size_t lo = oc.offs.front(), hi = (size_t)oc.offs.back() + vs;
            if (ws.buf.size() < hi - lo) ws.buf.resize(hi - lo);
            if (ReadChunk(proc, oc.base + lo, ws.buf.data(), hi - lo, ws.gaps) > 0)
            {
                const uint8_t* cur = ws.buf.data();
                for (size_t k = 0; k < oc.count; k++)
                {
                    size_t off = oc.offs[k];
                    if (HitsGap(ws.gaps, gi, off - lo, off - lo + vs)) continue;
                    if (match(c, cur + (off - lo), oc.vals.data() + k * vs)) ws.offs.push_back((uint32_t)off);
                }
                BuildChunk(ch, cur, lo, ws.offs, vs, step, false);
            }
        }
        m_done += oc.span;
    });

    if (m_cancel)
    {
        st.reset();
        Finish(nullptr, 0, "Scan cancelled");
        return;
    }

    Finalize(*st);
    st->valid = true;
    double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    Finish(std::move(st), ms, {});
}
