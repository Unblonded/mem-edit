#include "scan/pointerscan.h"
#include "core/parallel.h"
#include "core/values.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <execution>
#include <fstream>
#include <limits>
#include <new>
#include <sstream>

// How the scan works
// ------------------
// 1. Snapshot: read every readable page and keep each pointer-sized, pointer-aligned slot whose value
//    lands in readable memory: the "pointer map", a list of (slot address L, value V), sorted by V.
// 2. Levels: level 0 is the target. Level k is every slot L whose value V satisfies
//        V + off == some address of level k-1,  off in [minOff, maxOff]
//    i.e. the slots that reach the target in exactly k reads. Each level is found with one sweep over
//    the map (sorted by V) against the previous level (sorted by address), so a slot is found once per
//    level however many children it has, and nothing is lost by visiting order. A slot may appear on
//    several levels: that is how paths of different lengths through the same object are all found.
//    Static slots (in a module image, or near a thread's stack top) are where paths start; with
//    stopAtStatic the walk doesn't continue above them, since anything longer through a static slot is
//    a longer spelling of the shorter path that starts at it.
// 3. Paths: from every static slot of level k (k = 1, 2, ... so the shortest paths come first), walk
//    down through the levels to the target. Every walk reaches it (every node of level k has a child in
//    level k-1 by construction), so the collection never wastes time on dead ends. The total number of
//    paths is counted on the way (per-node path counts with prefix sums), even when only maxResults are
//    kept.
// 4. Verify: every kept path is resolved again in the live game and dropped if it no longer leads to
//    the target, so the list never shows a path that isn't true right now.

namespace
{
struct Span
{
    uint64_t base = 0;
    uint64_t end = 0;
};

// Sorted, non-overlapping spans with a one-entry cache: the next lookup is usually in the same span.
struct SpanFinder
{
    const std::vector<Span>* spans = nullptr;
    size_t last = 0;
    uint64_t lo = 0, hi = 0; // overall bounds, a quick reject for small integers

    explicit SpanFinder(const std::vector<Span>& s) : spans(&s)
    {
        if (!s.empty()) { lo = s.front().base; hi = s.back().end; }
    }
    bool Contains(uint64_t a)
    {
        if (a < lo || a >= hi) return false;
        const std::vector<Span>& s = *spans;
        if (a >= s[last].base && a < s[last].end) return true;
        size_t l = 0, h = s.size();
        while (l < h)
        {
            const size_t m = (l + h) / 2;
            if (a < s[m].base) h = m;
            else if (a >= s[m].end) l = m + 1;
            else { last = m; return true; }
        }
        return false;
    }
};

// One pointer in the target: slot l holds value v.
struct Entry
{
    uint64_t l = 0;
    uint64_t v = 0;
};

// A static slot range: a module image or the top stackSize bytes of a thread's stack.
struct StaticRange
{
    uint64_t base = 0, end = 0;
    bool stack = false;
    int index = 0;        // module index, or thread index
    uint64_t anchor = 0;  // module base, or stack top
};

int FindStatic(const std::vector<StaticRange>& r, uint64_t a)
{
    size_t lo = 0, hi = r.size();
    while (lo < hi)
    {
        const size_t m = (lo + hi) / 2;
        if (a < r[m].base) hi = m;
        else if (a >= r[m].end) lo = m + 1;
        else return (int)m;
    }
    return -1;
}

uint64_t AddSat(uint64_t a, int64_t d)
{
    if (d >= 0) return a > UINT64_MAX - (uint64_t)d ? UINT64_MAX : a + (uint64_t)d;
    const uint64_t m = (uint64_t)(-(d + 1)) + 1; // |d| without overflow at INT64_MIN
    return a < m ? 0 : a - m;
}

// Offsets allowed between a node's value and its child's address at one level.
struct Window
{
    int64_t lo = 0, hi = 0;
};

// One level of the search: the slots that reach the target in exactly k reads, sorted by address.
struct Level
{
    std::vector<Entry> nodes;
    std::vector<uint8_t> isStatic;
    std::vector<double> prefix; // prefix sums of each node's path count, as seen from the level above
};

constexpr size_t kChunk = 4 * 1024 * 1024;

std::string SignedHex(int64_t v)
{
    return (v < 0 ? "-" : "") + ToHex(v < 0 ? (uint64_t)0 - (uint64_t)v : (uint64_t)v);
}

bool ParseSignedHex(const std::string& s, int64_t& v)
{
    const bool neg = !s.empty() && s[0] == '-';
    uint64_t u = 0;
    if (!ParseHexU64(neg ? s.substr(1) : s, u)) return false;
    if (u > (uint64_t)INT64_MAX) return false;
    v = neg ? -(int64_t)u : (int64_t)u;
    return true;
}

// Suspends the game for the snapshot and always lets it go again.
struct PauseGuard
{
    Process* proc = nullptr;
    bool paused = false;
    void Pause(Process& p) { proc = &p; paused = p.Suspend(); }
    void Release() { if (paused && proc) proc->Resume(); paused = false; }
    ~PauseGuard() { Release(); }
};
} // namespace

// ---------------------------------------------------------------------------
// PointerChain

std::string PointerChain::BaseText() const
{
    switch (kind)
    {
    case Base::Module: return module + "+" + ToHex((uint64_t)baseOffset);
    case Base::ThreadStack: return "THREADSTACK" + std::to_string(thread) + SignedHex(baseOffset);
    default: return ToHex(base);
    }
}

std::string PointerChain::Expression() const
{
    std::string b;
    if (kind == Base::Module) b = "\"" + module + "\"+" + ToHex((uint64_t)baseOffset);
    else if (kind == Base::ThreadStack) b = "THREADSTACK" + std::to_string(thread) + SignedHex(baseOffset);
    else b = ToHex(base);

    std::string s(offsets.size(), '[');
    s += b;
    for (size_t i = 0; i < offsets.size(); i++)
    {
        s += "]";
        const int64_t o = offsets[i];
        s += o < 0 ? SignedHex(o) : "+" + ToHex((uint64_t)o);
    }
    return s;
}

bool PointerChain::EndsWith(const EndOffsets& ends) const
{
    if (ends.size() > offsets.size()) return false;
    for (size_t i = 0; i < ends.size(); i++)
        if (ends[i] && *ends[i] != offsets[offsets.size() - 1 - i]) return false;
    return true;
}

// ---------------------------------------------------------------------------
// Path endings

bool ParseEndOffsets(const std::string& text, EndOffsets& out, std::string& error)
{
    EndOffsets pathOrder;
    size_t i = 0;
    const size_t n = text.size();
    auto space = [](char c) { return c == ' ' || c == '\t'; };
    for (;;)
    {
        while (i < n && space(text[i])) i++;
        size_t j = i;
        while (j < n && text[j] != ',') j++;
        size_t e = j;
        while (e > i && space(text[e - 1])) e--;
        std::string tok = text.substr(i, e - i);
        const bool last = j >= n;
        if (tok.empty())
        {
            // "" alone is "no ending"; an empty field between commas is a typo.
            if (last && pathOrder.empty()) break;
            error = "an offset is missing between commas";
            return false;
        }
        if (tok == "?" || tok == "*" || tok == "??") pathOrder.push_back(std::nullopt);
        else
        {
            bool neg = false;
            size_t p = 0;
            if (tok[p] == '+' || tok[p] == '-') { neg = tok[p] == '-'; p++; }
            if (tok.size() >= p + 2 && tok[p] == '0' && (tok[p + 1] == 'x' || tok[p + 1] == 'X')) p += 2;
            const std::string digits = tok.substr(p);
            uint64_t u = 0;
            if (digits.empty() || digits.find_first_not_of("0123456789abcdefABCDEF") != std::string::npos ||
                !ParseHexU64(digits, u))
            {
                error = "\"" + tok + "\" isn't a hex offset (or ? for any)";
                return false;
            }
            if (u > 0x7FFFFFFF)
            {
                error = "\"" + tok + "\" is too large for an offset";
                return false;
            }
            pathOrder.push_back(neg ? -(int64_t)u : (int64_t)u);
        }
        if (last) break;
        i = j + 1;
    }
    if (pathOrder.size() > 16)
    {
        error = "more than 16 offsets";
        return false;
    }
    out.assign(pathOrder.rbegin(), pathOrder.rend());
    return true;
}

std::string FormatEndOffsets(const EndOffsets& ends)
{
    std::string s;
    for (size_t i = ends.size(); i-- > 0;)
    {
        if (!s.empty()) s += ", ";
        s += ends[i] ? SignedHex(*ends[i]) : "?";
    }
    return s;
}

// ---------------------------------------------------------------------------
// Job plumbing

PointerScanner::~PointerScanner()
{
    Cancel();
    if (m_thread.joinable()) m_thread.join();
}

void PointerScanner::Cancel() { m_cancel = true; }

float PointerScanner::Progress() const
{
    const uint64_t t = m_total.load();
    if (t == 0) return 0.0f;
    return std::min(1.0f, (float)((double)m_done.load() / (double)t));
}

std::string PointerScanner::Phase() const
{
    std::lock_guard<std::mutex> lk(m_mutex);
    return m_phase;
}

void PointerScanner::SetPhase(const std::string& p)
{
    std::lock_guard<std::mutex> lk(m_mutex);
    m_phase = p;
}

void PointerScanner::Reset()
{
    Cancel();
    if (m_thread.joinable()) m_thread.join();
    {
        std::lock_guard<std::mutex> lk(m_mutex);
        m_pendingReady = false;
        m_pending.reset();
        m_phase.clear();
    }
    m_results.clear();
    m_stats = {};
    m_lastTarget = 0;
    m_ends.clear();
    m_lastError.clear();
    m_rescanBefore = 0;
    m_generation++;
    m_busy = false;
    m_cancel = false;
}

bool PointerScanner::Start(const Process& proc, const PointerScanOptions& opts, std::string& error)
{
    if (m_busy) { error = "A pointer scan is already running."; return false; }
    if (!proc.IsOpen()) { error = "No process attached."; return false; }
    if (opts.target == 0) { error = "Enter a target address first."; return false; }
    if (opts.maxDepth < 1 || opts.maxDepth > 16) { error = "Max depth must be 1 to 16."; return false; }
    if (opts.maxOffset > 0x7FFFFFFF) { error = "Max offset is too large."; return false; }
    if (opts.maxResults == 0) { error = "Max results must be at least 1."; return false; }
    if (opts.target > proc.MaxAddress()) { error = "The target is outside the process's address space."; return false; }
    if ((int)opts.endOffsets.size() > opts.maxDepth)
    {
        error = "The path ending has " + std::to_string(opts.endOffsets.size()) + " offsets, more than the max depth (" +
                std::to_string(opts.maxDepth) + ").";
        return false;
    }
    for (const auto& e : opts.endOffsets)
        if (e && (*e > 0x7FFFFFFF || *e < -0x7FFFFFFF)) { error = "An ending offset is too large."; return false; }

    if (m_thread.joinable()) m_thread.join();
    m_cancel = false;
    m_busy = true;
    m_done = 0;
    m_total = 1;
    m_lastError.clear();
    {
        std::lock_guard<std::mutex> lk(m_mutex);
        m_phase = "Starting";
        m_jobRescan = false;
        m_pendingReady = false;
        m_pendingEnds = opts.endOffsets;
        m_pendingHasEnds = true;
    }
    const DWORD pid = proc.Pid();
    m_thread = std::thread([this, pid, opts]() { Run(pid, opts); });
    return true;
}

// The ending paths have after filtering by `filter` when they already had `known`: per level, the
// filter's offset where it gives one, else what was known.
static EndOffsets MergeEnds(const EndOffsets& known, const EndOffsets& filter)
{
    EndOffsets m(std::max(known.size(), filter.size()));
    for (size_t i = 0; i < m.size(); i++)
    {
        if (i < filter.size() && filter[i]) m[i] = filter[i];
        else if (i < known.size()) m[i] = known[i];
    }
    return m;
}

bool PointerScanner::StartRescan(const Process& proc, Keep keep, std::string& error, uint64_t newTarget,
                                 const EndOffsets& ends)
{
    if (m_busy) { error = "A pointer scan is already running."; return false; }
    if (!proc.IsOpen()) { error = "No process attached."; return false; }
    if (m_results.empty()) { error = "No paths to check."; return false; }
    if (m_thread.joinable()) m_thread.join();
    m_cancel = false;
    m_busy = true;
    m_done = 0;
    m_total = std::max<uint64_t>(1, m_results.size());
    m_lastError.clear();
    m_rescanBefore = m_results.size();
    {
        std::lock_guard<std::mutex> lk(m_mutex);
        m_phase = "Checking paths";
        m_jobRescan = true;
        m_pendingReady = false;
        m_pendingTarget = newTarget;
        m_pendingHasEnds = !ends.empty();
        if (m_pendingHasEnds) m_pendingEnds = MergeEnds(m_ends, ends);
    }
    const DWORD pid = proc.Pid();
    std::vector<PointerChain> copy = m_results; // the worker owns its copy; the UI keeps showing these
    m_thread = std::thread([this, pid, c = std::move(copy), keep = std::move(keep), ends]() mutable {
        RunRescan(pid, std::move(c), std::move(keep), std::move(ends));
    });
    return true;
}

bool PointerScanner::StartRescanAddress(const Process& proc, uint64_t newTarget, std::string& error,
                                        const EndOffsets& ends)
{
    return StartRescan(proc, [newTarget](const Process&, uint64_t r) { return r == newTarget; }, error, newTarget, ends);
}

void PointerScanner::Finish(std::unique_ptr<std::vector<PointerChain>> res, const PointerScanStats* stats, double ms,
                            const std::string& error, uint64_t target)
{
    std::lock_guard<std::mutex> lk(m_mutex);
    m_pending = std::move(res);
    m_pendingHasStats = stats != nullptr;
    if (stats) m_pendingStats = *stats;
    m_pendingMs = ms;
    m_pendingError = error;
    if (target) m_pendingTarget = target;
    m_pendingReady = true;
}

bool PointerScanner::Update()
{
    {
        std::lock_guard<std::mutex> lk(m_mutex);
        if (!m_pendingReady) return false;
    }
    if (m_thread.joinable()) m_thread.join(); // it has published everything; let it exit
    std::lock_guard<std::mutex> lk(m_mutex);
    m_pendingReady = false;
    m_lastWasRescan = m_jobRescan;
    if (m_pending)
    {
        m_results = std::move(*m_pending);
        m_pending.reset();
        if (m_pendingHasStats) m_stats = m_pendingStats;
        if (m_pendingTarget) m_lastTarget = m_pendingTarget;
        if (m_pendingHasEnds) m_ends = m_pendingEnds;
        m_generation++;
    }
    m_lastMs = m_pendingMs;
    m_lastError = m_pendingError;
    m_phase.clear();
    m_busy = false;
    return true;
}

// ---------------------------------------------------------------------------
// Resolving

bool PointerScanner::Resolve(const Process& proc, const PointerChain& ch, uint64_t& resolved, uint64_t* baseOut,
                             const std::vector<uint64_t>* stackTops)
{
    if (ch.offsets.empty()) return false;
    uint64_t base = 0;
    switch (ch.kind)
    {
    case PointerChain::Base::Module:
    {
        ModuleInfo m;
        if (!proc.FindModule(ch.module, m)) return false;
        base = m.base + (uint64_t)ch.baseOffset;
        break;
    }
    case PointerChain::Base::ThreadStack:
    {
        uint64_t top = 0;
        if (stackTops)
        {
            if (ch.thread < 0 || ch.thread >= (int)stackTops->size()) return false;
            top = (*stackTops)[ch.thread];
        }
        else if (!proc.ThreadStackTop(ch.thread, top)) return false;
        if (!top) return false;
        base = top + (uint64_t)ch.baseOffset;
        break;
    }
    default: base = ch.base; break;
    }
    const uint64_t mask = proc.Is64() ? ~0ull : 0xFFFFFFFFull; // a 32-bit game's address arithmetic wraps at 4 GB
    uint64_t t = 0;
    if (!proc.ReadPointer(base & mask, t)) return false;
    for (size_t i = 0; i + 1 < ch.offsets.size(); i++)
        if (!proc.ReadPointer((t + (uint64_t)ch.offsets[i]) & mask, t)) return false;
    resolved = (t + (uint64_t)ch.offsets.back()) & mask;
    if (baseOut) *baseOut = base & mask;
    return true;
}

// ---------------------------------------------------------------------------
// The scan

void PointerScanner::Run(DWORD pid, PointerScanOptions o)
{
    const auto t0 = std::chrono::steady_clock::now();
    auto elapsed = [&] { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count(); };
    PointerScanStats st;

    try
    {
        Process proc;
        std::string err;
        SetPhase("Opening the process");
        if (!proc.Open(pid, err) || !proc.IsAlive())
        {
            Finish(nullptr, nullptr, elapsed(), "The process is gone" + (err.empty() ? std::string() : ": " + err), 0);
            return;
        }
        const int ps = proc.PointerSize();
        const uint64_t maxAddr = proc.MaxAddress();

        // --- Static ranges: module images, and optionally the tops of thread stacks. ---
        const std::vector<ModuleInfo> mods = proc.Modules();
        std::vector<StaticRange> statics;
        for (size_t i = 0; i < mods.size(); i++)
        {
            const ModuleInfo& m = mods[i];
            if (m.size == 0 || m.base > maxAddr) continue; // a WOW64 game's 64-bit system DLLs can't be pointed at
            statics.push_back({ m.base, std::min(m.base + m.size, maxAddr + 1), false, (int)i, m.base });
        }
        std::vector<uint64_t> tops;
        if (o.threadStacks && o.stackThreads > 0 && o.stackSize > 0)
        {
            tops = proc.ThreadStackTops();
            for (int i = 0; i < (int)tops.size() && i < o.stackThreads; i++)
            {
                if (!tops[i] || tops[i] > maxAddr + 1) continue;
                const uint64_t lo = tops[i] > o.stackSize ? tops[i] - o.stackSize : 0;
                statics.push_back({ lo, tops[i], true, i, tops[i] });
                st.threadStacks++;
            }
        }
        std::sort(statics.begin(), statics.end(), [](const StaticRange& a, const StaticRange& b) { return a.base < b.base; });
        // Overlaps can't happen between images and stacks, but be safe: trim any overlap away.
        for (size_t i = 1; i < statics.size(); i++)
            if (statics[i].base < statics[i - 1].end) statics[i].base = std::min(statics[i - 1].end, statics[i].end);
        statics.erase(std::remove_if(statics.begin(), statics.end(), [](const StaticRange& r) { return r.base >= r.end; }),
                      statics.end());

        // --- Snapshot: which memory may hold a chain link, and which may be pointed at. ---
        PauseGuard pause;
        if (o.pauseTarget)
        {
            pause.Pause(proc);
            st.paused = pause.paused;
        }
        const std::vector<RegionInfo> regions = proc.QueryRegions(true);
        auto usable = [&](const RegionInfo& r) {
            if (!IsReadable(r.protect)) return false;
            if (o.skipCode && IsExecutable(r.protect) && !IsWritable(r.protect)) return false;
            return r.base <= maxAddr;
        };
        std::vector<Span> pointable; // where a pointer value may land
        for (const RegionInfo& r : regions)
        {
            if (!usable(r)) continue;
            const uint64_t end = std::min(r.base + r.size, maxAddr + 1);
            if (!pointable.empty() && pointable.back().end == r.base) pointable.back().end = end;
            else pointable.push_back({ r.base, end });
        }
        struct Chunk { uint64_t base; size_t size; };
        std::vector<Chunk> chunks;
        uint64_t totalBytes = 0;
        for (const RegionInfo& r : regions)
        {
            if (!usable(r)) continue;
            if (r.type == MEM_MAPPED && !o.includeMapped) continue;
            const uint64_t end = std::min(r.base + r.size, maxAddr + 1);
            for (uint64_t x = r.base; x < end; x += kChunk)
            {
                const size_t sz = (size_t)std::min<uint64_t>(kChunk, end - x);
                chunks.push_back({ x, sz });
                totalBytes += sz;
            }
        }

        SetPhase("Reading memory");
        m_done = 0;
        m_total = std::max<uint64_t>(1, totalBytes);
        std::vector<std::vector<Entry>> perChunk(chunks.size());
        std::atomic<uint64_t> bytesRead{ 0 };
        ParallelForWith<std::vector<uint8_t>>(chunks.size(), 64, [&](size_t ci, std::vector<uint8_t>& buf) {
            if (m_cancel) return;
            const Chunk& c = chunks[ci];
            buf.resize(c.size);
            // Pages that can't be read come back as zeros, which never pass the "points into memory" test.
            const size_t got = proc.Read(c.base, buf.data(), c.size);
            if (got)
            {
                bytesRead += got;
                SpanFinder pf(pointable);
                std::vector<Entry>& out = perChunk[ci];
                const size_t limit = c.size - (size_t)ps; // chunk bases are page aligned, so slots are aligned
                for (size_t off = 0; off <= limit; off += (size_t)ps)
                {
                    uint64_t v = 0;
                    memcpy(&v, buf.data() + off, (size_t)ps); // little-endian, 4 or 8 bytes
                    if (pf.Contains(v)) out.push_back({ c.base + off, v });
                }
                out.shrink_to_fit();
            }
            m_done += c.size;
        });
        pause.Release();
        st.bytesRead = bytesRead;
        if (m_cancel) { Finish(nullptr, nullptr, elapsed(), "Scan cancelled", 0); return; }

        SetPhase("Sorting pointers");
        std::vector<Entry> map;
        {
            size_t n = 0;
            for (const auto& c : perChunk) n += c.size();
            map.reserve(n);
            for (auto& c : perChunk) { map.insert(map.end(), c.begin(), c.end()); std::vector<Entry>().swap(c); }
            std::vector<std::vector<Entry>>().swap(perChunk);
        }
        std::sort(std::execution::par_unseq, map.begin(), map.end(),
                  [](const Entry& a, const Entry& b) { return a.v != b.v ? a.v < b.v : a.l < b.l; });
        st.mapSize = map.size();
        if (m_cancel) { Finish(nullptr, nullptr, elapsed(), "Scan cancelled", 0); return; }

        // --- Levels ---
        const int64_t maxOff = (int64_t)o.maxOffset;
        // Level k adds the k-th offset from the end: a given ending pins it to one value, which is where
        // the pruning comes from (each level only holds slots that can still end the right way).
        auto windowFor = [&](int k) {
            const size_t i = (size_t)(k - 1);
            if (i < o.endOffsets.size() && o.endOffsets[i]) return Window{ *o.endOffsets[i], *o.endOffsets[i] };
            return Window{ o.allowNegative ? -maxOff : 0, maxOff };
        };
        // A path of k reads has k offsets, so with an ending of n offsets a static slot on a level below n
        // can't start a path: walk through it like any other slot instead.
        const int minLevel = std::max<int>(1, (int)o.endOffsets.size());
        auto isStatic = [&](uint64_t a) { return FindStatic(statics, a) >= 0; };

        std::vector<Level> levels(1);
        levels[0].nodes.push_back({ o.target, 0 });
        levels[0].isStatic.push_back(0); // the target is an end, never a base
        levels[0].prefix = { 0.0, 1.0 };
        uint64_t nodesUsed = 1;
        const unsigned hw = std::max(1u, std::thread::hardware_concurrency());
        const size_t parts = std::max<size_t>(1, std::min<size_t>(map.size() / 4096 + 1, (size_t)hw * 8));

        for (int k = 1; k <= o.maxDepth && !m_cancel; k++)
        {
            SetPhase("Level " + std::to_string(k) + " of " + std::to_string(o.maxDepth));
            const Level& prev = levels[k - 1];
            // Addresses the walk may continue from: the previous level, minus static slots (stopAtStatic).
            std::vector<uint64_t> expandable;
            expandable.reserve(prev.nodes.size());
            for (size_t i = 0; i < prev.nodes.size(); i++)
                if (k == 1 || !o.stopAtStatic || !prev.isStatic[i]) expandable.push_back(prev.nodes[i].l);
            if (expandable.empty()) break;

            const Window w = windowFor(k);
            m_done = 0;
            m_total = parts;
            std::vector<std::vector<Entry>> found(parts);
            ParallelFor(parts, 64, [&](size_t p) {
                const size_t b = map.size() * p / parts, e = map.size() * (p + 1) / parts;
                if (b >= e || m_cancel) { m_done++; return; }
                // Entry e qualifies when some expandable address a has a - e.v in [w.lo, w.hi]. The map is
                // sorted by v, so the lower edge only moves up and one cursor serves the whole part.
                size_t j = std::lower_bound(expandable.begin(), expandable.end(), AddSat(map[b].v, w.lo)) - expandable.begin();
                std::vector<Entry>& out = found[p];
                for (size_t i = b; i < e; i++)
                {
                    const uint64_t lo = AddSat(map[i].v, w.lo);
                    while (j < expandable.size() && expandable[j] < lo) j++;
                    if (j == expandable.size()) break;
                    if (expandable[j] <= AddSat(map[i].v, w.hi)) out.push_back(map[i]);
                    if ((i & 0xFFFF) == 0 && m_cancel) break;
                }
                m_done++;
            });
            if (m_cancel) break;

            size_t n = 0;
            for (const auto& f : found) n += f.size();
            if (n == 0) break;
            if (nodesUsed + n > o.maxNodes)
            {
                st.truncatedNodes = true;
                break;
            }
            Level lv;
            lv.nodes.reserve(n);
            for (auto& f : found) { lv.nodes.insert(lv.nodes.end(), f.begin(), f.end()); std::vector<Entry>().swap(f); }
            // Each slot is in the map once, so there are no duplicates to remove.
            std::sort(std::execution::par_unseq, lv.nodes.begin(), lv.nodes.end(),
                      [](const Entry& a, const Entry& b) { return a.l < b.l; });
            lv.isStatic.resize(n);
            for (size_t i = 0; i < n; i++) lv.isStatic[i] = k >= minLevel && isStatic(lv.nodes[i].l) ? 1 : 0;

            // Path counts: a node's count is the sum over its children; prefix sums make that one subtraction.
            lv.prefix.resize(n + 1);
            lv.prefix[0] = 0;
            std::vector<double> counts(n);
            ParallelFor((n + 65535) / 65536, 64, [&](size_t blk) {
                const size_t b = blk * 65536, e = std::min(n, b + 65536);
                for (size_t i = b; i < e; i++)
                {
                    const uint64_t lo = AddSat(lv.nodes[i].v, w.lo), hi = AddSat(lv.nodes[i].v, w.hi);
                    auto a = std::lower_bound(prev.nodes.begin(), prev.nodes.end(), lo, [](const Entry& x, uint64_t val) { return x.l < val; });
                    auto z = std::upper_bound(prev.nodes.begin(), prev.nodes.end(), hi, [](uint64_t val, const Entry& x) { return val < x.l; });
                    counts[i] = prev.prefix[z - prev.nodes.begin()] - prev.prefix[a - prev.nodes.begin()];
                }
            });
            for (size_t i = 0; i < n; i++)
            {
                if (lv.isStatic[i]) st.totalPaths += counts[i];
                // What this node contributes to the level above: nothing when the walk stops at statics.
                const double contrib = (o.stopAtStatic && lv.isStatic[i]) ? 0.0 : counts[i];
                lv.prefix[i + 1] = lv.prefix[i] + contrib;
            }
            nodesUsed += n;
            st.levelNodes.push_back(n);
            st.depthReached = k;
            levels.push_back(std::move(lv));
        }
        if (m_cancel) { Finish(nullptr, nullptr, elapsed(), "Scan cancelled", 0); return; }
        std::vector<Entry>().swap(map); // the levels hold everything the collection needs

        // --- Collect paths, shortest first. ---
        SetPhase("Collecting paths");
        auto out = std::make_unique<std::vector<PointerChain>>();
        const size_t cap = o.maxResults;
        m_done = 0;
        m_total = std::max<uint64_t>(1, (uint64_t)std::min<double>(st.totalPaths, (double)cap));
        std::vector<int64_t> offs;
        std::vector<uint64_t> onPath; // slots of the current walk: a path through the same slot twice is a
                                      // longer spelling of the path without the loop (linked lists), skip it
        bool full = false;

        // Walk from node idx of level j down to the target, appending one offset per level.
        std::function<void(int, size_t)> walk = [&](int j, size_t idx) {
            if (full || m_cancel) return;
            const Entry& n = levels[j].nodes[idx];
            const Window w = windowFor(j);
            const Level& below = levels[j - 1];
            const uint64_t lo = AddSat(n.v, w.lo), hi = AddSat(n.v, w.hi);
            auto a = std::lower_bound(below.nodes.begin(), below.nodes.end(), lo, [](const Entry& x, uint64_t val) { return x.l < val; });
            for (; a != below.nodes.end() && a->l <= hi; ++a)
            {
                const size_t ci = a - below.nodes.begin();
                if (j - 1 >= 1 && o.stopAtStatic && below.isStatic[ci]) continue;
                if (std::find(onPath.begin(), onPath.end(), a->l) != onPath.end()) continue;
                offs.push_back((int64_t)(a->l - n.v));
                if (j - 1 == 0)
                {
                    if (out->size() >= cap) { full = true; offs.pop_back(); return; }
                    out->emplace_back();
                    out->back().offsets = offs;
                    m_done++;
                }
                else
                {
                    onPath.push_back(a->l);
                    walk(j - 1, ci);
                    onPath.pop_back();
                }
                offs.pop_back();
                if (full) return;
            }
        };

        for (int k = 1; k < (int)levels.size() && !full && !m_cancel; k++)
        {
            const Level& lv = levels[k];
            for (size_t i = 0; i < lv.nodes.size() && !full && !m_cancel; i++)
            {
                if (!lv.isStatic[i]) continue;
                const size_t first = out->size();
                onPath.assign(1, lv.nodes[i].l);
                walk(k, i);
                // Fill in the base of every path this static slot produced.
                const uint64_t l = lv.nodes[i].l;
                const StaticRange& r = statics[FindStatic(statics, l)];
                for (size_t p = first; p < out->size(); p++)
                {
                    PointerChain& ch = (*out)[p];
                    ch.base = l;
                    ch.resolved = o.target;
                    if (r.stack)
                    {
                        ch.kind = PointerChain::Base::ThreadStack;
                        ch.thread = r.index;
                        ch.baseOffset = (int64_t)(l - r.anchor); // negative: below the stack top
                    }
                    else
                    {
                        ch.kind = PointerChain::Base::Module;
                        ch.module = mods[r.index].name;
                        ch.baseOffset = (int64_t)(l - r.anchor);
                    }
                }
            }
        }
        st.truncatedResults = full;
        levels.clear();
        levels.shrink_to_fit();
        if (m_cancel) { Finish(nullptr, nullptr, elapsed(), "Scan cancelled", 0); return; }

        // --- Verify every path against the live game. ---
        SetPhase("Verifying paths");
        m_done = 0;
        m_total = std::max<uint64_t>(1, out->size());
        std::vector<uint8_t> ok(out->size(), 0);
        ParallelFor((out->size() + 255) / 256, 32, [&](size_t blk) {
            const size_t b = blk * 256, e = std::min(out->size(), b + 256);
            for (size_t i = b; i < e && !m_cancel; i++)
            {
                uint64_t r = 0;
                ok[i] = Resolve(proc, (*out)[i], r, nullptr, &tops) && r == o.target;
            }
            m_done += e - b;
        });
        if (m_cancel) { Finish(nullptr, nullptr, elapsed(), "Scan cancelled", 0); return; }
        std::vector<PointerChain> kept;
        kept.reserve(out->size());
        for (size_t i = 0; i < out->size(); i++)
            if (ok[i]) kept.push_back(std::move((*out)[i]));
        st.droppedLive = out->size() - kept.size();
        *out = std::move(kept);
        st.kept = out->size();

        Finish(std::move(out), &st, elapsed(), std::string(), o.target);
    }
    catch (const std::bad_alloc&)
    {
        Finish(nullptr, nullptr, elapsed(),
               "Out of memory. Lower the max depth or max offset, give the offsets the path ends with, or keep stop-at-static on.", 0);
    }
    catch (const std::exception& e)
    {
        Finish(nullptr, nullptr, elapsed(), std::string("Scan failed: ") + e.what(), 0);
    }
}

// ---------------------------------------------------------------------------
// Rescans

void PointerScanner::RunRescan(DWORD pid, std::vector<PointerChain> chains, Keep keep, EndOffsets ends)
{
    const auto t0 = std::chrono::steady_clock::now();
    auto elapsed = [&] { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count(); };
    try
    {
        Process proc;
        std::string err;
        if (!proc.Open(pid, err) || !proc.IsAlive())
        {
            Finish(nullptr, nullptr, elapsed(), "The process is gone" + (err.empty() ? std::string() : ": " + err), 0);
            return;
        }
        bool anyStack = false;
        for (const auto& ch : chains) anyStack |= ch.kind == PointerChain::Base::ThreadStack;
        const std::vector<uint64_t> tops = anyStack ? proc.ThreadStackTops() : std::vector<uint64_t>();

        std::vector<uint8_t> ok(chains.size(), 0);
        ParallelFor((chains.size() + 255) / 256, 32, [&](size_t blk) {
            const size_t b = blk * 256, e = std::min(chains.size(), b + 256);
            for (size_t i = b; i < e && !m_cancel; i++)
            {
                PointerChain& ch = chains[i];
                if (!ch.EndsWith(ends)) continue; // the wrong ending: not even read
                uint64_t r = 0, base = 0;
                if (Resolve(proc, ch, r, &base, &tops) && keep(proc, r))
                {
                    ch.base = base;
                    ch.resolved = r;
                    ok[i] = 1;
                }
            }
            m_done += e - b;
        });
        if (m_cancel) { Finish(nullptr, nullptr, elapsed(), "Rescan cancelled", 0); return; }
        auto out = std::make_unique<std::vector<PointerChain>>();
        out->reserve(chains.size());
        for (size_t i = 0; i < chains.size(); i++)
            if (ok[i]) out->push_back(std::move(chains[i]));
        Finish(std::move(out), nullptr, elapsed(), std::string(), 0);
    }
    catch (const std::bad_alloc&)
    {
        Finish(nullptr, nullptr, elapsed(), "Out of memory", 0);
    }
}

size_t PointerScanner::Filter(const Process& proc, uint64_t newTarget, const EndOffsets& ends)
{
    if (m_busy) return m_results.size();
    const size_t n = FilterWhere(proc, [newTarget](const Process&, uint64_t r) { return r == newTarget; }, ends);
    m_lastTarget = newTarget;
    return n;
}

size_t PointerScanner::FilterWhere(const Process& proc, const Keep& keep, const EndOffsets& ends)
{
    if (m_busy) return m_results.size(); // a job is about to replace them anyway
    const std::vector<uint64_t> tops = proc.ThreadStackTops();
    std::vector<PointerChain> kept;
    kept.reserve(m_results.size());
    if (!ends.empty()) m_ends = MergeEnds(m_ends, ends);
    for (auto& ch : m_results)
    {
        if (!ch.EndsWith(ends)) continue;
        uint64_t r = 0, base = 0;
        if (Resolve(proc, ch, r, &base, &tops) && keep(proc, r))
        {
            ch.base = base;
            ch.resolved = r;
            kept.push_back(std::move(ch));
        }
    }
    m_rescanBefore = m_results.size();
    m_results = std::move(kept);
    m_generation++;
    return m_results.size();
}

// ---------------------------------------------------------------------------
// Files
//
// A header line, a target line, optionally the ending every path has (ends|8, ?, 18, path order), then
// one path per line (numbers hex, offsets signed):
//   M|module|baseOffset|off,off,...     a module base
//   T|thread|baseOffset|off,off,...     THREADSTACKn base (baseOffset is negative)
//   A|address|off,off,...               an absolute base (only valid in the same run of the game)
// Version 1 files (S| lines for module bases) still load.

static const char* kPtrFileHeader1 = "x90 pointer paths 1";
static const char* kPtrFileHeader2 = "x90 pointer paths 2";

bool PointerScanner::Save(const std::wstring& path, std::string& error) const
{
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    if (!f) { error = "can't write the file"; return false; }
    f << kPtrFileHeader2 << "\n" << "target|" << ToHex(m_lastTarget) << "\n";
    if (!m_ends.empty()) f << "ends|" << FormatEndOffsets(m_ends) << "\n";
    for (const auto& ch : m_results)
    {
        switch (ch.kind)
        {
        case PointerChain::Base::Module: f << "M|" << ch.module << "|" << SignedHex(ch.baseOffset) << "|"; break;
        case PointerChain::Base::ThreadStack: f << "T|" << ch.thread << "|" << SignedHex(ch.baseOffset) << "|"; break;
        default: f << "A|" << ToHex(ch.base) << "|"; break;
        }
        for (size_t i = 0; i < ch.offsets.size(); i++) f << (i ? "," : "") << SignedHex(ch.offsets[i]);
        f << "\n";
    }
    f.flush();
    if (!f) { error = "writing the file failed"; return false; }
    return true;
}

bool PointerScanner::Load(const std::wstring& path, std::string& error)
{
    if (m_busy) { error = "a scan is running"; return false; }
    std::ifstream f(path, std::ios::binary);
    if (!f) { error = "can't open the file"; return false; }
    std::string line;
    if (!std::getline(f, line)) { error = "empty file"; return false; }
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (line.size() >= 3 && (uint8_t)line[0] == 0xEF && (uint8_t)line[1] == 0xBB && (uint8_t)line[2] == 0xBF) line.erase(0, 3);
    const bool v1 = line == kPtrFileHeader1;
    if (!v1 && line != kPtrFileHeader2) { error = "not an x90 pointer path file"; return false; }

    auto split = [](const std::string& s, char sep) {
        std::vector<std::string> out;
        size_t start = 0;
        for (;;)
        {
            const size_t p = s.find(sep, start);
            out.push_back(s.substr(start, p == std::string::npos ? std::string::npos : p - start));
            if (p == std::string::npos) break;
            start = p + 1;
        }
        return out;
    };

    std::vector<PointerChain> chains;
    uint64_t target = 0;
    EndOffsets ends;
    int lineNo = 1;
    while (std::getline(f, line))
    {
        lineNo++;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty()) continue;
        const auto parts = split(line, '|');
        if (parts.size() == 2 && parts[0] == "target") { ParseHexU64(parts[1], target); continue; }
        if (!v1 && parts.size() == 2 && parts[0] == "ends")
        {
            std::string e;
            if (!ParseEndOffsets(parts[1], ends, e))
            {
                error = "line " + std::to_string(lineNo) + ": bad path ending (" + e + ")";
                return false;
            }
            continue;
        }
        PointerChain ch;
        std::string offs;
        bool ok = false;
        if (parts.size() == 4 && (parts[0] == "S" || parts[0] == "M") && !parts[1].empty())
        {
            ch.kind = PointerChain::Base::Module;
            ch.module = parts[1];
            ok = ParseSignedHex(parts[2], ch.baseOffset) && ch.baseOffset >= 0;
            offs = parts[3];
        }
        else if (!v1 && parts.size() == 4 && parts[0] == "T")
        {
            ch.kind = PointerChain::Base::ThreadStack;
            char* end = nullptr;
            const long t = strtol(parts[1].c_str(), &end, 10);
            ok = !parts[1].empty() && end && *end == 0 && t >= 0 && t < 100000 && ParseSignedHex(parts[2], ch.baseOffset);
            ch.thread = (int)t;
            offs = parts[3];
        }
        else if (parts.size() == 3 && parts[0] == "A")
        {
            ch.kind = PointerChain::Base::Absolute;
            ok = ParseHexU64(parts[1], ch.base);
            offs = parts[2];
        }
        if (ok)
            for (const auto& o : split(offs, ','))
            {
                int64_t v = 0;
                if (!ParseSignedHex(o, v)) { ok = false; break; }
                ch.offsets.push_back(v);
            }
        if (!ok || ch.offsets.empty())
        {
            error = "line " + std::to_string(lineNo) + " isn't a pointer path";
            return false;
        }
        chains.push_back(std::move(ch));
    }
    m_results = std::move(chains);
    m_lastTarget = target;
    m_ends = std::move(ends);
    m_stats = {};
    m_rescanBefore = 0;
    m_generation++;
    return true;
}
