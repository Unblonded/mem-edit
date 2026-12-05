// Pointer scanner test: runs x90's real PointerScanner against TestTarget and checks what it finds.
//
//   pointerscan_test.exe <TestTarget.exe> [more TestTarget builds, e.g. a 32-bit one]
//
// For each build it launches its own TestTarget (with --answers, so it knows where everything is), and:
//   - finds the known chains (depth 2, 4, 6 with a negative offset, a large offset, a thread-stack base)
//     and checks that limits leave out what they should (no negative offsets, smaller max offset);
//   - compares the scanner's full result set with an independent brute-force search of the same frozen
//     memory, which must match exactly (nothing missed, nothing extra);
//   - checks every path with EvaluateAddress (the expression the address list uses);
//   - saves / loads the paths, rebuilds the chain inside the game and rescans, restarts the game and
//     rescans by address and by value, and checks the survivors;
//   - cancels a big scan, caps the results.
// Build with tests\build_pointerscan_test.ps1. Exit code 0 = every check passed.
#include "scan/pointerscan.h"
#include "core/values.h"

#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

static int g_checks = 0, g_failures = 0;

#define CHECK(cond, ...)                                                                                              \
    do                                                                                                                \
    {                                                                                                                 \
        g_checks++;                                                                                                   \
        if (!(cond))                                                                                                  \
        {                                                                                                             \
            g_failures++;                                                                                             \
            printf("  FAIL  %s:%d  ", __FILE__, __LINE__);                                                            \
            printf(__VA_ARGS__);                                                                                      \
            printf("\n");                                                                                             \
        }                                                                                                             \
    } while (0)

static void Note(const char* fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    printf("  ");
    vprintf(fmt, ap);
    printf("\n");
    va_end(ap);
}

// ---------------------------------------------------------------------------
// TestTarget control

struct Answers
{
    std::map<std::string, std::string> kv;
    uint64_t Hex(const char* k) const
    {
        uint64_t v = 0;
        auto it = kv.find(k);
        if (it != kv.end()) ParseHexU64(it->second, v);
        return v;
    }
    int64_t Dec(const char* k) const
    {
        auto it = kv.find(k);
        return it == kv.end() ? 0 : _strtoi64(it->second.c_str(), nullptr, 10);
    }
    std::string Str(const char* k) const
    {
        auto it = kv.find(k);
        return it == kv.end() ? std::string() : it->second;
    }
};

static bool ReadAnswers(const std::string& path, Answers& a, int minRebuilds, DWORD pid, int timeoutMs = 10000)
{
    const auto t0 = std::chrono::steady_clock::now();
    for (;;)
    {
        Answers n;
        {
            std::ifstream f(path);
            std::string line;
            while (f && std::getline(f, line))
            {
                const size_t eq = line.find('=');
                if (eq != std::string::npos) n.kv[line.substr(0, eq)] = line.substr(eq + 1);
            }
        }
        if (n.Dec("end") == 1 && n.Dec("rebuilds") >= minRebuilds && (DWORD)n.Dec("pid") == pid)
        {
            a = n;
            return true;
        }
        if (std::chrono::steady_clock::now() - t0 > std::chrono::milliseconds(timeoutMs)) return false;
        Sleep(20);
    }
}

struct Game
{
    PROCESS_INFORMATION pi{};
    std::string answers;
    bool Running() const { return pi.hProcess && WaitForSingleObject(pi.hProcess, 0) == WAIT_TIMEOUT; }
    bool Launch(const std::wstring& exe, const std::string& answersPath)
    {
        answers = answersPath;
        DeleteFileA(answersPath.c_str());
        DeleteFileA((answersPath + ".cmd").c_str());
        std::wstring cmd = L"\"" + exe + L"\" --answers \"" + Utf8ToWide(answersPath) + L"\"";
        STARTUPINFOW si{ sizeof(si) };
        si.dwFlags = STARTF_USESHOWWINDOW;
        si.wShowWindow = SW_SHOWMINNOACTIVE;
        std::vector<wchar_t> buf(cmd.begin(), cmd.end());
        buf.push_back(0);
        if (!CreateProcessW(exe.c_str(), buf.data(), nullptr, nullptr, FALSE, CREATE_NEW_CONSOLE, nullptr, nullptr, &si, &pi))
            return false;
        return true;
    }
    void Key(char c)
    {
        std::ofstream f(answers + ".cmd");
        f << c;
    }
    void Kill() // only ever the TestTarget this test started
    {
        if (!pi.hProcess) return;
        TerminateProcess(pi.hProcess, 0);
        WaitForSingleObject(pi.hProcess, 5000);
        CloseHandle(pi.hProcess);
        CloseHandle(pi.hThread);
        pi = {};
    }
    ~Game() { Kill(); }
};

// ---------------------------------------------------------------------------
// Scanner helpers

static bool RunJob(PointerScanner& s, int timeoutMs = 600000)
{
    const auto t0 = std::chrono::steady_clock::now();
    while (!s.Update())
    {
        if (std::chrono::steady_clock::now() - t0 > std::chrono::milliseconds(timeoutMs)) return false;
        Sleep(2);
    }
    return true;
}

static bool Scan(PointerScanner& s, const Process& p, const PointerScanOptions& o)
{
    std::string err;
    if (!s.Start(p, o, err))
    {
        printf("  scan didn't start: %s\n", err.c_str());
        return false;
    }
    if (!RunJob(s)) return false;
    if (!s.LastError().empty()) printf("  scan error: %s\n", s.LastError().c_str());
    return s.LastError().empty();
}

static std::string Key(const PointerChain& c)
{
    std::string k;
    if (c.kind == PointerChain::Base::Module)
    {
        std::string m = c.module;
        for (auto& ch : m) ch = (char)tolower((unsigned char)ch);
        k = "M|" + m + "|" + std::to_string(c.baseOffset);
    }
    else if (c.kind == PointerChain::Base::ThreadStack) k = "T|" + std::to_string(c.thread) + "|" + std::to_string(c.baseOffset);
    else k = "A|" + std::to_string(c.base);
    for (int64_t o : c.offsets) k += "|" + std::to_string(o);
    return k;
}

static std::string ModKey(const std::string& mod, uint64_t rva, std::vector<int64_t> offs)
{
    PointerChain c;
    c.module = mod;
    c.baseOffset = (int64_t)rva;
    c.offsets = std::move(offs);
    return Key(c);
}

static bool Has(const PointerScanner& s, const std::string& key)
{
    for (const auto& c : s.Results())
        if (Key(c) == key) return true;
    return false;
}

static std::string Show(const PointerChain& c) { return c.Expression(); }

static void ShowSome(const PointerScanner& s, size_t n = 10)
{
    for (size_t i = 0; i < s.Results().size() && i < n; i++) Note("    survivor: %s", Show(s.Results()[i]).c_str());
    if (s.Results().size() > n) Note("    ... and %zu more", s.Results().size() - n);
}

// Every path must lead to `target` both through the scanner's resolver and through the address
// expression x90 puts in the address list.
static void CheckAllResolve(const Process& p, const PointerScanner& s, uint64_t target, const char* what)
{
    size_t bad = 0, badExpr = 0;
    for (const auto& c : s.Results())
    {
        uint64_t r = 0;
        if (!PointerScanner::Resolve(p, c, r) || r != target) bad++;
        uint64_t e = 0;
        std::string err;
        if (!EvaluateAddress(p, c.Expression(), e, &err) || e != target)
        {
            if (badExpr++ < 3) printf("    expression %s -> %s (%s)\n", c.Expression().c_str(), ToHex(e).c_str(), err.c_str());
        }
    }
    CHECK(bad == 0, "%s: %zu of %zu paths don't resolve to %s", what, bad, s.Results().size(), ToHex(target).c_str());
    CHECK(badExpr == 0, "%s: %zu of %zu expressions don't evaluate to %s", what, badExpr, s.Results().size(),
          ToHex(target).c_str());
}

// Scan with the game suspended and check every path before letting it run again. (TestTarget redraws
// its console every 50 ms, so a path through its text buffers can be true at the scan and false a
// moment later; checking against frozen memory makes "every path is true" a strict check.)
static bool ScanChecked(PointerScanner& s, const Process& p, PointerScanOptions o, const char* what)
{
    Process frozen;
    std::string err;
    if (!frozen.Open(p.Pid(), err) || !frozen.Suspend()) return false;
    const bool ok = Scan(s, frozen, o);
    if (ok) CheckAllResolve(frozen, s, o.target, what);
    frozen.Resume();
    return ok;
}

static bool RescanChecked(PointerScanner& s, const Process& p, PointerScanner::Keep keep, uint64_t target, const char* what)
{
    Process frozen;
    std::string err;
    if (!frozen.Open(p.Pid(), err) || !frozen.Suspend()) return false;
    bool ok = s.StartRescan(frozen, std::move(keep), err) && RunJob(s) && s.LastError().empty();
    if (ok) CheckAllResolve(frozen, s, target, what);
    frozen.Resume();
    return ok;
}

// ---------------------------------------------------------------------------
// Reference: a deliberately simple brute-force search over the same memory, written independently of
// the scanner (no levels, no sweeps, no prefix sums): depth-first from the target, every candidate slot.

struct Reference
{
    std::vector<std::pair<uint64_t, uint64_t>> byValue; // (value, slot), sorted
    struct Mod { uint64_t base, end; std::string name; };
    std::vector<Mod> mods;
    uint64_t visits = 0;

    void Build(const Process& p)
    {
        const uint64_t maxAddr = p.MaxAddress();
        const int ps = p.PointerSize();
        for (const auto& m : p.Modules())
            if (m.base <= maxAddr && m.size) mods.push_back({ m.base, std::min(m.base + m.size, maxAddr + 1), m.name });
        auto usable = [&](const RegionInfo& r) {
            if (!IsReadable(r.protect)) return false;
            if (IsExecutable(r.protect) && !IsWritable(r.protect)) return false;
            return r.base <= maxAddr;
        };
        std::vector<RegionInfo> regs;
        for (const auto& r : p.QueryRegions(true))
            if (usable(r)) regs.push_back(r);
        auto pointable = [&](uint64_t v) {
            for (const auto& r : regs)
                if (v >= r.base && v < std::min(r.base + r.size, maxAddr + 1)) return true;
            return false;
        };
        for (const auto& r : regs)
        {
            if (r.type == MEM_MAPPED) continue;
            const uint64_t end = std::min(r.base + r.size, maxAddr + 1);
            std::vector<uint8_t> buf((size_t)(end - r.base));
            p.Read(r.base, buf.data(), buf.size());
            for (size_t off = 0; off + ps <= buf.size(); off += ps)
            {
                uint64_t v = 0;
                memcpy(&v, buf.data() + off, ps);
                if (v && pointable(v)) byValue.push_back({ v, r.base + off });
            }
        }
        std::sort(byValue.begin(), byValue.end());
    }

    const Mod* StaticMod(uint64_t a) const
    {
        for (const auto& m : mods)
            if (a >= m.base && a < m.end) return &m;
        return nullptr;
    }

    // Every static path to target: keys in the same form as Key().
    // `ends` (last first): the offset at depth d must be ends[d] where given, and a path needs at least
    // ends.size() offsets, so a static slot nearer than that is not a base (and is walked through).
    bool Paths(uint64_t target, int maxDepth, int64_t maxOff, bool neg, const EndOffsets& ends, bool stop,
               std::set<std::string>& out, uint64_t visitCap = 200000000)
    {
        std::vector<uint64_t> chain{ target };
        std::vector<int64_t> suffix; // offsets, last first
        bool ok = true;
        std::function<void(uint64_t, int)> dfs = [&](uint64_t node, int depth) {
            if (!ok) return;
            const bool pinned = depth < (int)ends.size() && ends[depth].has_value();
            const int64_t lo = pinned ? *ends[depth] : (neg ? -maxOff : 0);
            const int64_t hi = pinned ? *ends[depth] : maxOff;
            // node - v in [lo, hi]  =>  v in [node - hi, node - lo]
            const uint64_t vlo = (int64_t)node - hi < 0 ? 0 : node - hi;
            const uint64_t vhi = node - lo;
            auto it = std::lower_bound(byValue.begin(), byValue.end(), std::make_pair(vlo, (uint64_t)0));
            for (; it != byValue.end() && it->first <= vhi; ++it)
            {
                if (++visits > visitCap) { ok = false; return; }
                const uint64_t l = it->second;
                if (std::find(chain.begin(), chain.end(), l) != chain.end()) continue;
                const int64_t off = (int64_t)(node - it->first);
                suffix.push_back(off);
                const Mod* m = depth + 1 >= (int)ends.size() ? StaticMod(l) : nullptr;
                if (m)
                {
                    PointerChain c;
                    c.module = m->name;
                    c.baseOffset = (int64_t)(l - m->base);
                    c.offsets.assign(suffix.rbegin(), suffix.rend());
                    out.insert(Key(c));
                }
                if (depth + 1 < maxDepth && !(stop && m))
                {
                    chain.push_back(l);
                    dfs(l, depth + 1);
                    chain.pop_back();
                }
                suffix.pop_back();
            }
        };
        dfs(target, 0);
        return ok;
    }
};

static void CompareWithReference(const Process& p, uint64_t target, PointerScanOptions o, const char* what)
{
    Process frozen;
    std::string err;
    frozen.Open(p.Pid(), err);
    CHECK(frozen.Suspend(), "%s: couldn't suspend TestTarget", what);

    PointerScanner s;
    o.target = target;
    o.maxResults = 5000000;
    o.threadStacks = false;
    o.skipCode = true;
    o.includeMapped = false;
    const auto t0 = std::chrono::steady_clock::now();
    const bool scanned = Scan(s, frozen, o);
    const double scanMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();

    Reference ref;
    ref.Build(frozen);
    std::set<std::string> want;
    const auto t1 = std::chrono::steady_clock::now();
    const bool refOk = ref.Paths(target, o.maxDepth, (int64_t)o.maxOffset, o.allowNegative, o.endOffsets, o.stopAtStatic,
                                 want);
    const double refMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t1).count();
    frozen.Resume();

    CHECK(scanned, "%s: scan failed", what);
    CHECK(refOk, "%s: the brute-force reference ran out of budget", what);
    if (!scanned || !refOk) return;
    std::set<std::string> got;
    for (const auto& c : s.Results()) got.insert(Key(c));
    size_t missing = 0, extra = 0;
    for (const auto& k : want)
        if (!got.count(k) && missing++ < 5) printf("    missing: %s\n", k.c_str());
    for (const auto& k : got)
        if (!want.count(k) && extra++ < 5) printf("    extra:   %s\n", k.c_str());
    missing = 0;
    extra = 0;
    for (const auto& k : want) missing += !got.count(k);
    for (const auto& k : got) extra += !want.count(k);
    CHECK(got.size() == s.Results().size(), "%s: duplicate paths in the results (%zu unique of %zu)", what, got.size(),
          s.Results().size());
    CHECK(missing == 0 && extra == 0, "%s: scanner %zu paths, reference %zu, missing %zu, extra %zu", what, got.size(),
          want.size(), missing, extra);
    CHECK(s.Stats().droppedLive == 0, "%s: %llu paths dropped against frozen memory", what,
          (unsigned long long)s.Stats().droppedLive);
    CHECK(s.Stats().totalPaths + 0.5 >= (double)want.size(), "%s: counted %.0f paths, fewer than the %zu that exist", what,
          s.Stats().totalPaths, want.size());
    Note("%-44s scanner %6zu paths (%5.0f ms)  reference %6zu (%6.0f ms, %llu visits)  %s", what, got.size(), scanMs,
         want.size(), refMs, (unsigned long long)ref.visits, (missing || extra) ? "MISMATCH" : "identical");
}

// ---------------------------------------------------------------------------
// Path endings

static uint64_t Work(const PointerScanner& s)
{
    uint64_t n = 0;
    for (uint64_t k : s.Stats().levelNodes) n += k;
    return n;
}

static EndOffsets Ends(const char* text)
{
    EndOffsets e;
    std::string err;
    if (!ParseEndOffsets(text, e, err)) printf("  bad ending in the test itself: %s (%s)\n", text, err.c_str());
    return e;
}

static bool AllEndWith(const PointerScanner& s, const EndOffsets& e, const char* what)
{
    size_t bad = 0;
    for (const auto& c : s.Results())
        if (!c.EndsWith(e) && bad++ < 3) printf("    %s: %s doesn't end with %s\n", what, Show(c).c_str(), FormatEndOffsets(e).c_str());
    CHECK(bad == 0, "%s: %zu of %zu paths don't end with %s", what, bad, s.Results().size(), FormatEndOffsets(e).c_str());
    return bad == 0;
}

static void TestEndings(const Process& proc, const Answers& a, const std::string& mod, bool is32, const std::string& tmpDir)
{
    std::string err;
    const uint64_t heroHp = a.Hex("hero_hp"), deepVal = a.Hex("deep_value_addr");
    const std::string kHero = ModKey(mod, a.Hex("world_rva"), { 8, 0x18 });
    const std::string kDeep = ModKey(mod, a.Hex("deep_rva"), { 0x10, 0x18, 8, -0x20, 0, 0x2C });

    // Parsing: path order in, last first out; ? = any; bad input refused with a reason.
    {
        EndOffsets e;
        CHECK(ParseEndOffsets("8, 18", e, err) && e.size() == 2 && e[0] == 0x18 && e[1] == 8, "parse '8, 18'");
        CHECK(ParseEndOffsets(" -20 ,?, 0x2C ", e, err) && e.size() == 3 && e[0] == 0x2C && !e[1] && e[2] == -0x20,
              "parse '-20, ?, 0x2C'");
        CHECK(ParseEndOffsets("+8,*", e, err) && e.size() == 2 && !e[0] && e[1] == 8, "parse '+8,*'");
        CHECK(ParseEndOffsets("", e, err) && e.empty(), "parse ''");
        CHECK(!ParseEndOffsets("8,,18", e, err), "parse '8,,18' accepted");
        CHECK(!ParseEndOffsets("zz", e, err), "parse 'zz' accepted");
        CHECK(!ParseEndOffsets("8,", e, err), "parse '8,' accepted");
        CHECK(!ParseEndOffsets("100000000", e, err), "parse of a too-large offset accepted");
        CHECK(FormatEndOffsets(Ends("-20, ?, 2C")) == "-20, ?, 2C", "format: '%s'", FormatEndOffsets(Ends("-20, ?, 2C")).c_str());
        PointerChain c;
        c.offsets = { 0x10, 0x18, 8, -0x20, 0, 0x2C };
        CHECK(c.EndsWith({}) && c.EndsWith(Ends("2C")) && c.EndsWith(Ends("-20, 0, 2C")) && c.EndsWith(Ends("8, ?, ?, 2C")) &&
                  c.EndsWith(Ends("10, 18, 8, -20, 0, 2C")),
              "EndsWith: a matching ending refused");
        CHECK(!c.EndsWith(Ends("0, 0, 2C")) && !c.EndsWith(Ends("2D")) && !c.EndsWith(Ends("?, 10, 18, 8, -20, 0, 2C")),
              "EndsWith: a wrong (or too long) ending accepted");
    }

    // An ending longer than the max depth is refused up front.
    {
        PointerScanner s;
        PointerScanOptions o;
        o.target = heroHp;
        o.maxDepth = 2;
        o.endOffsets = Ends("8, 8, 18");
        CHECK(!s.Start(proc, o, err), "an ending of 3 offsets was accepted with max depth 2");
    }

    Process frozen;
    frozen.Open(proc.Pid(), err);
    CHECK(frozen.Suspend(), "endings: couldn't suspend TestTarget");

    // Deep chain [[[[[[exe+g_deep]+10]+18]+8]-20]+0]+2C: right endings find it, wrong ones exclude it,
    // and every extra pinned level cuts the work.
    {
        PointerScanOptions o;
        o.target = deepVal;
        o.maxDepth = 6;
        o.maxOffset = 0x100;
        o.allowNegative = true;
        o.maxResults = 3000000;
        struct Case { const char* ends; bool found; };
        const Case cases[] = {
            { "2C", true }, { "0, 2C", true }, { "-20, 0, 2C", true }, { "8, ?, 0, 2C", true },
            { "10, 18, 8, -20, 0, 2C", true }, { "-18, 0, 2C", false }, { "8, 2C", false },
        };
        uint64_t work1 = 0;
        for (const Case& t : cases)
        {
            PointerScanner s;
            o.endOffsets = Ends(t.ends);
            char what[96];
            snprintf(what, sizeof(what), "deep, ends with %s", t.ends);
            const bool ok = Scan(s, frozen, o);
            CHECK(ok, "%s: scan", what);
            if (!ok) continue;
            CheckAllResolve(frozen, s, deepVal, what);
            AllEndWith(s, o.endOffsets, what);
            CHECK(Has(s, kDeep) == t.found, "%s: the deep chain is %s", what, t.found ? "missing" : "there");
            CHECK(!s.Stats().truncatedResults, "%s: capped", what);
            CHECK(s.Ends() == o.endOffsets, "%s: Ends() not recorded", what);
            if (work1 == 0) work1 = Work(s);
            else if (std::string(t.ends) == "-20, 0, 2C")
                CHECK(Work(s) * 2 < work1, "%s: pruning: %llu nodes vs %llu with the last offset only", what,
                      (unsigned long long)Work(s), (unsigned long long)work1);
            Note("%-40s %7zu paths, %9llu nodes searched, %5.0f ms, deep chain %s", what, s.Results().size(),
                 (unsigned long long)Work(s), s.LastDurationMs(), Has(s, kDeep) ? "found" : "excluded");
        }
    }

    // Pruning, against no ending at all: hero hp ...+8]+18 at depth 5.
    {
        PointerScanner none, two;
        PointerScanOptions o;
        o.target = heroHp;
        o.maxDepth = is32 ? 4 : 5;
        o.maxResults = 5000000;
        CHECK(Scan(none, frozen, o), "pruning: scan without an ending");
        o.endOffsets = Ends("8, 18");
        CHECK(Scan(two, frozen, o), "pruning: scan ending 8, 18");
        CHECK(Has(two, kHero), "ending 8, 18: %s missing", kHero.c_str());
        AllEndWith(two, o.endOffsets, "ending 8, 18");
        CHECK(Work(two) * 10 < Work(none), "pruning: %llu nodes with the ending, %llu without (less than 10x fewer)",
              (unsigned long long)Work(two), (unsigned long long)Work(none));
        std::string lv1, lv2;
        for (uint64_t k : none.Stats().levelNodes) lv1 += std::to_string(k) + " ";
        for (uint64_t k : two.Stats().levelNodes) lv2 += std::to_string(k) + " ";
        Note("pruning, hero hp depth %d: no ending %llu nodes (%s) %.0f ms, %zu paths; ending 8, 18: %llu nodes (%s) %.0f ms, %zu paths",
             o.maxDepth, (unsigned long long)Work(none), lv1.c_str(), none.LastDurationMs(), none.Results().size(),
             (unsigned long long)Work(two), lv2.c_str(), two.LastDurationMs(), two.Results().size());
    }

    // Exactly the right paths: the ending scan equals the full scan filtered by the ending (walking through
    // every static slot, so both see the same paths), and the brute-force reference agrees.
    {
        PointerScanner full, ends;
        PointerScanOptions o;
        o.target = heroHp;
        o.maxDepth = 3;
        o.maxResults = 5000000;
        o.stopAtStatic = false;
        CHECK(Scan(full, frozen, o), "filter equality: full scan");
        CHECK(!full.Stats().truncatedResults, "filter equality: full scan capped");
        for (const char* e : { "8, 18", "?, 18", "?, ?, 18", "8, ?" })
        {
            o.endOffsets = Ends(e);
            CHECK(Scan(ends, frozen, o), "filter equality %s: scan", e);
            std::set<std::string> want, got;
            for (const auto& c : full.Results())
                if (c.EndsWith(o.endOffsets)) want.insert(Key(c));
            for (const auto& c : ends.Results()) got.insert(Key(c));
            CHECK(want == got, "ending %s: %zu paths, the full scan has %zu with that ending", e, got.size(), want.size());
            Note("ending %-9s (through statics, depth 3): %6zu paths = the full scan's %zu with that ending", e, got.size(),
                 want.size());
        }
    }
    frozen.Resume();
    {
        PointerScanOptions o;
        o.maxDepth = 4;
        o.endOffsets = Ends("8, 18");
        CompareWithReference(proc, heroHp, o, "hero hp, depth 4, ending 8, 18");
        o.maxDepth = 6;
        o.maxOffset = is32 ? 0x80 : 0x100;
        o.allowNegative = true;
        o.endOffsets = Ends("-20, ?, 2C");
        CompareWithReference(proc, deepVal, o, "deep value, depth 6, ending -20, ?, 2C");
        o.maxDepth = 3;
        o.maxOffset = 0x1000;
        o.allowNegative = false;
        o.endOffsets = Ends("?, ?, 18");
        CompareWithReference(proc, heroHp, o, "hero hp, depth 3, ending ?, ?, 18");
    }

    // Rescans narrow by an ending too, without reading the paths that don't have it; the ending is kept
    // and saved with the paths.
    {
        Process fz;
        fz.Open(proc.Pid(), err);
        CHECK(fz.Suspend(), "rescan ending: suspend");
        PointerScanner s;
        PointerScanOptions o;
        o.target = heroHp;
        o.maxResults = 5000000;
        o.maxDepth = is32 ? 3 : 4;
        CHECK(Scan(s, fz, o), "rescan ending: scan");
        const std::vector<PointerChain> all = s.Results();
        const EndOffsets e = Ends("8, 18");
        size_t want = 0;
        for (const auto& c : all) want += c.EndsWith(e);
        CHECK(s.StartRescanAddress(fz, heroHp, err, e) && RunJob(s) && s.LastError().empty(), "rescan ending: rescan");
        CHECK(s.Results().size() == want, "rescan ending 8, 18: %zu kept, %zu paths have that ending", s.Results().size(), want);
        AllEndWith(s, e, "rescan ending 8, 18");
        CHECK(Has(s, kHero), "rescan ending 8, 18: %s lost", kHero.c_str());
        CHECK(s.Ends() == e, "rescan ending: Ends() is '%s'", FormatEndOffsets(s.Ends()).c_str());
        Note("rescan with ending 8, 18: %zu of %zu paths kept (exactly those with the ending)", s.Results().size(), all.size());

        // Saved with the paths, and back on load.
        const std::string f = tmpDir + "\\ends.x90p";
        CHECK(s.Save(Utf8ToWide(f), err), "ending save: %s", err.c_str());
        PointerScanner l;
        CHECK(l.Load(Utf8ToWide(f), err) && l.Ends() == e && l.Results().size() == s.Results().size(),
              "ending load: %s, ends '%s'", err.c_str(), FormatEndOffsets(l.Ends()).c_str());
        {
            std::ifstream in(f);
            std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            CHECK(text.find("\nends|8, 18\n") != std::string::npos, "ending save: no 'ends|8, 18' line");
        }
        {
            std::ofstream out(f, std::ios::binary);
            out << "x90 pointer paths 2\ntarget|10\nends|8,,18\nM|game.exe|10|8,18\n";
        }
        CHECK(!l.Load(Utf8ToWide(f), err), "ending load: a bad ending line was accepted");
        DeleteFileA(f.c_str());

        // A wrong ending drops the real chain; the synchronous Filter agrees with the background rescan.
        PointerScanner w;
        CHECK(Scan(w, fz, o), "rescan wrong ending: scan");
        const EndOffsets bad = Ends("10, 18");
        size_t wantBad = 0;
        for (const auto& c : w.Results()) wantBad += c.EndsWith(bad);
        CHECK(w.Filter(fz, heroHp, bad) == wantBad, "Filter with ending 10, 18: %zu kept, want %zu", w.Results().size(), wantBad);
        CHECK(!Has(w, kHero), "wrong ending 10, 18: %s survived", kHero.c_str());
        AllEndWith(w, bad, "Filter ending 10, 18");
        Note("rescan with the wrong ending 10, 18: %zu paths left, the real chain dropped", w.Results().size());
        fz.Resume();
    }
}

static void TestBuild(const std::wstring& exe, const std::string& tmpDir)
{
    printf("\n=== %s ===\n", WideToUtf8(exe.c_str()).c_str());
    const std::string ansPath = tmpDir + "\\answers.txt";
    Game game;
    const bool launched = game.Launch(exe, ansPath);
    CHECK(launched, "can't start TestTarget");
    Answers a;
    const bool answered = launched && ReadAnswers(ansPath, a, 0, game.pi.dwProcessId);
    CHECK(answered, "TestTarget didn't write its answers");
    if (!answered) return;
    Sleep(300); // let it settle into its loop

    Process proc;
    std::string err;
    CHECK(proc.Open(game.pi.dwProcessId, err), "can't open TestTarget: %s", err.c_str());
    const std::string mod = a.Str("module");
    const uint64_t worldRva = a.Hex("world_rva"), deepRva = a.Hex("deep_rva"), bigRva = a.Hex("big_rva");
    const uint64_t heroHp = a.Hex("hero_hp"), ammo = a.Hex("weapon_ammo"), deepVal = a.Hex("deep_value_addr");
    const uint64_t bigVal = a.Hex("big_value_addr");
    Note("pid %lu, %d-bit, %s at %s, hero hp %s, deep value %s", game.pi.dwProcessId, proc.PointerSize() * 8, mod.c_str(),
         ToHex(a.Hex("base")).c_str(), ToHex(heroHp).c_str(), ToHex(deepVal).c_str());
    CHECK((int)a.Dec("ptrsize") == proc.PointerSize(), "pointer size: x90 says %d, the game %lld", proc.PointerSize(),
          a.Dec("ptrsize"));

    const std::string kHero = ModKey(mod, worldRva, { 8, 0x18 });
    const std::string kAmmo = ModKey(mod, worldRva, { 8, 0x20, 8, 0 });
    const std::string kDeep = ModKey(mod, deepRva, { 0x10, 0x18, 8, -0x20, 0, 0x2C });
    const std::string kBig = ModKey(mod, bigRva, { 0x1A40, 4 });

    // --- 1. Known chains, with the defaults and with limits that must leave them out. ---
    {
        PointerScanner s;
        PointerScanOptions o;
        o.target = heroHp;
        CHECK(ScanChecked(s, proc, o, "hero hp"), "hero hp scan");
        CHECK(Has(s, kHero), "hero hp: expected path %s not found among %zu", kHero.c_str(), s.Results().size());
        const auto& st = s.Stats();
        Note("hero hp (depth 5, max offset 1000): %zu paths in %.0f ms, %llu pointers in the map, %llu dropped live",
             s.Results().size(), s.LastDurationMs(), (unsigned long long)st.mapSize, (unsigned long long)st.droppedLive);
        // Shortest first.
        bool sorted = true;
        for (size_t i = 1; i < s.Results().size(); i++) sorted &= s.Results()[i - 1].offsets.size() <= s.Results()[i].offsets.size();
        CHECK(sorted, "hero hp: results are not shortest first");
        for (size_t i = 0; i < s.Results().size() && i < 6; i++) Note("    %s", Show(s.Results()[i]).c_str());
    }
    {
        PointerScanner s;
        PointerScanOptions o;
        o.target = ammo;
        o.maxResults = 3000000;
        CHECK(ScanChecked(s, proc, o, "weapon ammo"), "weapon ammo scan");
        CHECK(Has(s, kAmmo), "weapon ammo: expected path %s not found among %zu", kAmmo.c_str(), s.Results().size());
        Note("weapon ammo (depth 4 chain): %zu paths, expected one found", s.Results().size());
    }
    {
        PointerScanner s;
        PointerScanOptions o;
        o.target = deepVal;
        o.maxDepth = 6;
        o.maxOffset = 0x100;
        o.endOffsets = { 0x2C }; // as from "find what writes": the value sits at +2C of its object
        o.maxResults = 3000000;
        o.allowNegative = false;
        CHECK(ScanChecked(s, proc, o, "deep, no negative"), "deep scan, no negative offsets");
        CHECK(!Has(s, kDeep), "deep: found a path with a negative offset while negative offsets were off");
        for (const auto& c : s.Results())
            for (int64_t off : c.offsets) CHECK(off >= 0, "deep: negative offset in %s", Show(c).c_str());
        o.allowNegative = true;
        CHECK(ScanChecked(s, proc, o, "deep"), "deep scan, negative offsets");
        CHECK(Has(s, kDeep), "deep: expected path %s not found among %zu", kDeep.c_str(), s.Results().size());
        o.maxDepth = 5;
        PointerScanner s5;
        CHECK(Scan(s5, proc, o), "deep scan, depth 5");
        CHECK(!Has(s5, kDeep), "deep: a depth-6 path came back from a depth-5 scan");
        for (const auto& c : s5.Results()) CHECK(c.offsets.size() <= 5, "deep: depth %zu > 5", c.offsets.size());
        Note("deep value (depth 6, -20 hop): found with negative offsets, absent without them and at depth 5");
    }
    {
        PointerScanner s;
        PointerScanOptions o;
        o.target = bigVal;
        o.maxOffset = 0x1000;
        o.endOffsets = { 4 };
        o.maxResults = 3000000;
        CHECK(ScanChecked(s, proc, o, "big 1000"), "big scan 1000");
        CHECK(!Has(s, kBig), "big: found offset 1A40 with max offset 1000");
        for (const auto& c : s.Results())
            for (int64_t off : c.offsets) CHECK(off <= 0x1000, "big: offset %llX over the max", (unsigned long long)off);
        o.maxOffset = 0x2000;
        CHECK(ScanChecked(s, proc, o, "big 2000"), "big scan 2000");
        CHECK(Has(s, kBig), "big: expected path %s not found", kBig.c_str());
        Note("big value (+1A40): found with max offset 2000, absent with 1000");
    }

    // --- 2. Thread stack base. ---
    {
        const std::vector<uint64_t> tops = proc.ThreadStackTops();
        CHECK(!tops.empty() && tops[0], "no stack top for the main thread");
        const uint64_t slot = a.Hex("stack_slot");
        if (!tops.empty() && tops[0])
        {
            PointerChain want;
            want.kind = PointerChain::Base::ThreadStack;
            want.thread = 0;
            want.baseOffset = (int64_t)(slot - tops[0]);
            want.offsets = { 0x18 };
            PointerScanner s;
            PointerScanOptions o;
            o.target = heroHp;
            o.threadStacks = true;
            o.stackThreads = 1;
            o.stackSize = 0x4000;
            CHECK(ScanChecked(s, proc, o, "thread stack"), "thread stack scan");
            CHECK(Has(s, Key(want)), "thread stack: expected %s not found (stack top %s, slot %s)", want.Expression().c_str(),
                  ToHex(tops[0]).c_str(), ToHex(slot).c_str());
            CHECK(Has(s, kHero), "thread stack scan lost the module path");
            Note("thread stack: %s found (%zu paths, %d stacks)", want.Expression().c_str(), s.Results().size(),
                 s.Stats().threadStacks);
        }
    }

    // --- 3. Exhaustive: the same frozen memory, scanner vs brute force. ---
    // (A 32-bit game's small pointer values match far more often, so it gets tighter limits to keep the
    // brute force and the full result set under a few million paths.)
    const bool is32 = proc.PointerSize() == 4;
    {
        PointerScanOptions o;
        o.maxOffset = 0x1000;
        o.maxDepth = 3;
        CompareWithReference(proc, heroHp, o, "hero hp, depth 3");
        o.maxDepth = 4;
        if (is32) o.endOffsets = { 0x18 };
        CompareWithReference(proc, heroHp, o, is32 ? "hero hp, depth 4, last offset 18" : "hero hp, depth 4");
        o.endOffsets.clear();
        o.maxDepth = 3;
        o.allowNegative = true;
        if (is32) o.maxOffset = 0x400;
        CompareWithReference(proc, heroHp, o, is32 ? "hero hp, depth 3, +-400" : "hero hp, depth 3, negative offsets");
        o.allowNegative = false;
        o.maxOffset = 0x1000;
        o.stopAtStatic = false;
        CompareWithReference(proc, heroHp, o, "hero hp, depth 3, through statics");
        o.stopAtStatic = true;
        o.maxDepth = is32 ? 4 : 5;
        o.endOffsets = { 0x18 };
        if (is32) o.maxOffset = 0x400;
        CompareWithReference(proc, heroHp, o, is32 ? "hero hp, depth 4, last offset 18, max 400" : "hero hp, depth 5, last offset 18");
        o.maxOffset = 0x1000;
        o.endOffsets = is32 ? EndOffsets{ 0 } : EndOffsets{};
        o.maxDepth = 4;
        CompareWithReference(proc, ammo, o, is32 ? "weapon ammo, depth 4, last offset 0" : "weapon ammo, depth 4");
        o.maxDepth = 6;
        o.allowNegative = true;
        o.maxOffset = is32 ? 0x80 : 0x100;
        o.endOffsets = is32 ? EndOffsets{ 0x2C } : EndOffsets{};
        CompareWithReference(proc, deepVal, o, is32 ? "deep value, depth 6, +-80, last offset 2C" : "deep value, depth 6, +-100");
    }

    // --- 4. Known last offset gives exactly the paths of a full scan that end with it. ---
    {
        Process frozen;
        frozen.Open(proc.Pid(), err);
        frozen.Suspend();
        PointerScanner full, known;
        PointerScanOptions o;
        o.target = heroHp;
        o.maxDepth = is32 ? 3 : 4;
        o.maxResults = 5000000;
        Scan(full, frozen, o);
        CHECK(!full.Stats().truncatedResults, "last offset: the full scan was capped");
        o.endOffsets = { 0x18 };
        Scan(known, frozen, o);
        frozen.Resume();
        std::set<std::string> a1, a2;
        for (const auto& c : full.Results())
            if (c.offsets.back() == 0x18) a1.insert(Key(c));
        for (const auto& c : known.Results()) a2.insert(Key(c));
        CHECK(a1 == a2, "last offset 18: %zu paths, but the full scan has %zu ending in +18", a2.size(), a1.size());
        CHECK(Has(known, kHero), "last offset 18: expected path missing");
        Note("last offset 18: %zu paths, identical to the %zu of the full scan's %zu that end in +18", a2.size(), a1.size(),
             full.Results().size());
    }

    // --- 4b. Path endings ("pointers must end with specific offsets"), several levels, ? wildcards. ---
    TestEndings(proc, a, mod, is32, tmpDir);

    // --- 5. Result cap keeps the shortest; cancel leaves the results alone. ---
    {
        PointerScanner s, c3;
        PointerScanOptions o;
        o.target = heroHp;
        {
            Process frozen;
            frozen.Open(proc.Pid(), err);
            frozen.Suspend();
            CHECK(Scan(s, frozen, o), "cap: full scan");
            o.maxResults = 3;
            CHECK(Scan(c3, frozen, o), "cap: capped scan");
            frozen.Resume();
        }
        CHECK(c3.Results().size() == std::min<size_t>(3, s.Results().size()), "cap: %zu results with max 3", c3.Results().size());
        if (s.Results().size() > 3) CHECK(c3.Stats().truncatedResults, "cap: not flagged as truncated");
        for (size_t i = 0; i < c3.Results().size() && i < s.Results().size(); i++)
            CHECK(Key(c3.Results()[i]) == Key(s.Results()[i]), "cap: path %zu is %s, the uncapped scan's is %s", i,
                  Show(c3.Results()[i]).c_str(), Show(s.Results()[i]).c_str());
        const size_t minDepth = s.Results().empty() ? 0 : s.Results()[0].offsets.size();

        const size_t before = s.Results().size();
        const uint64_t gen = s.Generation();
        PointerScanOptions big;
        big.target = heroHp;
        big.maxDepth = 12;
        big.maxOffset = 0x8000;
        big.allowNegative = true;
        big.stopAtStatic = false;
        std::string e;
        CHECK(s.Start(proc, big, e), "cancel: start");
        Sleep(40);
        s.Cancel();
        CHECK(RunJob(s, 60000), "cancel: the scan didn't stop");
        CHECK(s.LastError() == "Scan cancelled", "cancel: error is '%s'", s.LastError().c_str());
        CHECK(s.Results().size() == before && s.Generation() == gen, "cancel: results changed");
        CHECK(!s.Busy(), "cancel: still busy");
        // Reset in the middle of a scan, and destroying a scanner mid-scan, must not hang or crash.
        CHECK(s.Start(proc, big, e), "reset: start");
        Sleep(20);
        s.Reset();
        CHECK(!s.Busy() && s.Results().empty(), "reset: busy or results left");
        {
            PointerScanner dying;
            dying.Start(proc, big, e);
            Sleep(20);
        }
        Note("cap 3: kept %zu depth-%zu paths; cancel/reset/destroy mid-scan: clean", c3.Results().size(), minDepth);
    }

    // --- 6. Save / load. ---
    const std::string saveHero = tmpDir + "\\hero.x90p", saveDeep = tmpDir + "\\deep.x90p";
    const std::string mapHero = tmpDir + "\\hero.x90pm", mapDeep = tmpDir + "\\deep.x90pm";
    {
        PointerScanner s;
        PointerScanOptions o;
        o.target = heroHp;
        o.threadStacks = true;
        o.stackThreads = 1;
        o.stackSize = 0x4000;
        CHECK(Scan(s, proc, o), "save: scan");
        CHECK(s.Save(Utf8ToWide(saveHero), err), "save: %s", err.c_str());
        PointerScanner l;
        CHECK(l.Load(Utf8ToWide(saveHero), err), "load: %s", err.c_str());
        bool same = l.Results().size() == s.Results().size();
        for (size_t i = 0; same && i < s.Results().size(); i++)
            same = Key(l.Results()[i]) == Key(s.Results()[i]) && l.Results()[i].Expression() == s.Results()[i].Expression();
        CHECK(same, "load: %zu paths back, %zu saved, or they differ", l.Results().size(), s.Results().size());
        CHECK(l.LastTarget() == heroHp, "load: target %s", ToHex(l.LastTarget()).c_str());
        // A version-1 file (from the old scanner) still loads.
        const std::string v1 = tmpDir + "\\v1.x90p";
        {
            std::ofstream f(v1, std::ios::binary);
            f << "x90 pointer paths 1\ntarget|" << ToHex(heroHp) << "\nS|" << mod << "|" << ToHex(worldRva) << "|8,18\n";
        }
        PointerScanner l1;
        CHECK(l1.Load(Utf8ToWide(v1), err) && l1.Results().size() == 1 && Key(l1.Results()[0]) == kHero,
              "load v1: %s", err.c_str());
        // Garbage is refused.
        {
            std::ofstream f(v1, std::ios::binary);
            f << "x90 pointer paths 2\nM|game.exe|10|8,zz\n";
        }
        CHECK(!l1.Load(Utf8ToWide(v1), err), "load: a bad line was accepted");
        Note("save/load: %zu paths round-trip; v1 files load; bad files are refused", s.Results().size());

        PointerScanner d;
        PointerScanOptions od;
        od.target = deepVal;
        od.maxDepth = 6;
        od.maxOffset = 0x100;
        od.endOffsets = { 0x2C };
        od.maxResults = 3000000;
        od.allowNegative = true;
        CHECK(Scan(d, proc, od), "save: deep scan");
        CHECK(d.Save(Utf8ToWide(saveDeep), err), "save deep: %s", err.c_str());

        // Pointer maps of this run, for after the restart (section 8).
        PointerScanner m;
        PointerScanOptions mo;
        CHECK(m.StartSaveMap(proc, heroHp, mo, Utf8ToWide(mapHero), err) && RunJob(m) && m.LastError().empty() && m.LastWasMap(),
              "save map: %s %s", err.c_str(), m.LastError().c_str());
        CHECK(m.Results().empty() && !m.LastWasRescan(), "save map: changed the results");
        CHECK(m.StartSaveMap(proc, deepVal, mo, Utf8ToWide(mapDeep), err) && RunJob(m) && m.LastError().empty(),
              "save deep map: %s %s", err.c_str(), m.LastError().c_str());
        Note("%s", m.LastNote().c_str());
        PointerMap pm;
        CHECK(pm.Load(Utf8ToWide(mapHero), err), "map load: %s", err.c_str());
        CHECK(pm.info.target == heroHp && pm.info.pointerSize == proc.PointerSize() && pm.info.pointers == pm.slots.size() &&
                  pm.slots.size() > 1000 && _stricmp(pm.info.process.c_str(), mod.c_str()) == 0,
              "map header: target %s, ptr %d, %llu pointers, process '%s'", ToHex(pm.info.target).c_str(), pm.info.pointerSize,
              (unsigned long long)pm.info.pointers, pm.info.process.c_str());
        // Every path of this run's scan leads to the value inside the map too (the game didn't change in between
        // except for moving values, and the hero chain doesn't move).
        uint64_t r = 0;
        bool heroInMap = false;
        for (const auto& ch : s.Results())
            if (Key(ch) == kHero) heroInMap = pm.Resolve(ch, r) && r == heroHp;
        CHECK(heroInMap, "map: %s doesn't lead to the hero in the map", kHero.c_str());
        PointerMapInfo info;
        CHECK(PointerMap::ReadInfo(Utf8ToWide(mapHero), info, err) && info.target == heroHp && info.pointers == pm.slots.size(),
              "map ReadInfo: %s", err.c_str());
        // A cut-short or foreign file is refused.
        const std::string cut = tmpDir + "\\cut.x90pm";
        {
            std::ifstream in(mapHero, std::ios::binary);
            std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            std::ofstream(cut, std::ios::binary).write(bytes.data(), (std::streamsize)(bytes.size() / 2));
        }
        PointerMap bad;
        CHECK(!bad.Load(Utf8ToWide(cut), err), "map load: a cut-short map was accepted");
        CHECK(!bad.Load(Utf8ToWide(saveHero), err), "map load: a path file was accepted as a map");
        Note("pointer maps: %llu pointers, header and paths check out; broken files refused", (unsigned long long)pm.info.pointers);
    }

    // --- 7. The chain is rebuilt inside the game: rescan by the new address. ---
    {
        PointerScanner s;
        CHECK(s.Load(Utf8ToWide(saveHero), err), "rebuild: load");
        const size_t before = s.Results().size();
        CHECK(game.Running(), "rebuild: TestTarget isn't running any more");
        game.Key('N');
        Answers b;
        const bool got = ReadAnswers(ansPath, b, 1, game.pi.dwProcessId);
        CHECK(got, "rebuild: no new answers (game running %d, command file %s)", game.Running() ? 1 : 0,
              GetFileAttributesA((ansPath + ".cmd").c_str()) != INVALID_FILE_ATTRIBUTES ? "not picked up" : "consumed");
        const uint64_t newHp = b.Hex("hero_hp");
        CHECK(newHp != heroHp, "rebuild: hero didn't move");
        CHECK(RescanChecked(s, proc, [newHp](const Process&, uint64_t r) { return r == newHp; }, newHp, "rebuild"),
              "rebuild: rescan");
        CHECK(s.LastWasRescan(), "rebuild: not flagged as a rescan");
        CHECK(Has(s, kHero), "rebuild: the static path didn't survive");
        Note("rebuild inside the game (hero %s -> %s): %zu of %zu paths still reach it", ToHex(heroHp).c_str(),
             ToHex(newHp).c_str(), s.Results().size(), before);
        ShowSome(s);
    }

    // --- 8. Restart the game: load the files, rescan by address and by value. ---
    game.Kill();
    proc.Close();
    Game game2;
    CHECK(game2.Launch(exe, ansPath), "restart: can't start TestTarget");
    Answers c;
    CHECK(ReadAnswers(ansPath, c, 0, game2.pi.dwProcessId), "restart: no answers");
    Sleep(300);
    Process proc2;
    CHECK(proc2.Open(game2.pi.dwProcessId, err), "restart: open: %s", err.c_str());
    {
        const uint64_t hp2 = c.Hex("hero_hp");
        Note("restarted: pid %lu, %s at %s, hero hp %s (was %s)", game2.pi.dwProcessId, mod.c_str(), ToHex(c.Hex("base")).c_str(),
             ToHex(hp2).c_str(), ToHex(heroHp).c_str());
        PointerScanner s;
        CHECK(s.Load(Utf8ToWide(saveHero), err), "restart: load");
        const size_t before = s.Results().size();
        CHECK(RescanChecked(s, proc2, [hp2](const Process&, uint64_t r) { return r == hp2; }, hp2, "restart"),
              "restart: rescan");
        CHECK(Has(s, kHero), "restart: %s didn't survive", kHero.c_str());
        const std::vector<uint64_t> tops = proc2.ThreadStackTops();
        bool stackSurvived = false;
        for (const auto& ch : s.Results()) stackSurvived |= ch.kind == PointerChain::Base::ThreadStack;
        CHECK(stackSurvived, "restart: the THREADSTACK0 path didn't survive");
        Note("restart, rescan by address: %zu of %zu paths survive", s.Results().size(), before);
        ShowSome(s);

        // By value: the deep chain's value is different every run.
        PointerScanner d;
        CHECK(d.Load(Utf8ToWide(saveDeep), err), "restart: load deep");
        const size_t dBefore = d.Results().size();
        const int32_t uv = (int32_t)c.Dec("unique_value");
        CHECK(d.StartRescan(proc2,
                            [uv](const Process& p, uint64_t addr) {
                                int32_t v = 0;
                                return p.ReadExact(addr, &v, 4) && v == uv;
                            },
                            err),
              "restart: value rescan start");
        CHECK(RunJob(d), "restart: value rescan");
        // Every survivor ends on the value, but only the paths that reach the value's real home lead to
        // deep_value_addr; others found another copy of it (the big leaf holds the same value).
        CHECK(Has(d, kDeep), "restart by value: %s didn't survive", kDeep.c_str());
        for (const auto& ch : d.Results())
        {
            int32_t v = 0;
            CHECK(proc2.ReadExact(ch.resolved, &v, 4) && v == uv, "restart by value: %s ends on %d, not %d", Show(ch).c_str(), v, uv);
        }
        size_t home = 0;
        for (const auto& ch : d.Results()) home += ch.resolved == c.Hex("deep_value_addr");
        CHECK(home > 0, "restart by value: no survivor reaches the deep value's new address");
        Note("restart, rescan by value %d: %zu of %zu deep paths survive", uv, d.Results().size(), dBefore);
        ShowSome(d);

        // The same rescan with an ending: only the survivors that end that way, the real chain among them.
        PointerScanner de;
        CHECK(de.Load(Utf8ToWide(saveDeep), err), "restart: load deep again");
        const EndOffsets e = Ends("-20, 0, 2C");
        CHECK(de.StartRescan(proc2,
                             [uv](const Process& p, uint64_t addr) {
                                 int32_t v = 0;
                                 return p.ReadExact(addr, &v, 4) && v == uv;
                             },
                             err, 0, e) && RunJob(de),
              "restart: value rescan with an ending");
        size_t wantE = 0;
        for (const auto& ch : d.Results()) wantE += ch.EndsWith(e);
        CHECK(de.Results().size() == wantE, "restart by value, ending -20, 0, 2C: %zu kept, %zu of the plain rescan's end so",
              de.Results().size(), wantE);
        CHECK(Has(de, kDeep), "restart by value, ending -20, 0, 2C: %s didn't survive", kDeep.c_str());
        AllEndWith(de, e, "restart by value, ending -20, 0, 2C");
        Note("restart, rescan by value with ending -20, 0, 2C: %zu of %zu deep paths survive", de.Results().size(), dBefore);
        ShowSome(de);
    }

    // --- 9. Pointer maps from the first run: a scan in this run keeps only the paths that also work there. ---
    {
        // Frozen, so every scan below sees the same memory and the sets can be compared exactly.
        Process fz;
        fz.Open(proc2.Pid(), err);
        CHECK(fz.Suspend(), "maps: couldn't suspend TestTarget");
        auto keys = [](const PointerScanner& s) {
            std::set<std::string> k;
            for (const auto& ch : s.Results()) k.insert(Key(ch));
            return k;
        };
        struct MapCase
        {
            const char* what;
            uint64_t target;
            PointerScanOptions o;
            std::string map;
            std::string mustHave;
        };
        PointerScanOptions oh;
        oh.target = c.Hex("hero_hp");
        oh.maxDepth = 4; // depth 5 with stack bases is ~3M paths here, more than the comparison should hold
        oh.threadStacks = true;
        oh.stackThreads = 1;
        oh.stackSize = 0x4000;
        oh.maxResults = 3000000;
        PointerScanOptions od;
        od.target = c.Hex("deep_value_addr");
        od.maxDepth = 6;
        od.maxOffset = 0x100;
        od.endOffsets = { 0x2C, 0 }; // ...+0]+2C: keeps the plain scan under the cap on every heap layout
        od.allowNegative = true;
        od.maxResults = 3000000;
        const MapCase cases[] = { { "hero", oh.target, oh, mapHero, kHero }, { "deep", od.target, od, mapDeep, kDeep } };
        for (const MapCase& mc : cases)
        {
            PointerScanner plain, withMap, compared;
            CHECK(Scan(plain, fz, mc.o), "maps %s: plain scan", mc.what);
            CHECK(!plain.Stats().truncatedResults, "maps %s: plain scan capped", mc.what);
            PointerScanOptions o = mc.o;
            o.compareMaps = { Utf8ToWide(mc.map) };
            CHECK(Scan(withMap, fz, o), "maps %s: scan with the map: %s", mc.what, withMap.LastError().c_str());
            CHECK(withMap.Stats().mapsCompared == 1, "maps %s: mapsCompared %d", mc.what, withMap.Stats().mapsCompared);
            CheckAllResolve(fz, withMap, mc.target, "maps");
            CHECK(Has(withMap, mc.mustHave), "maps %s: %s missing", mc.what, mc.mustHave.c_str());
            // Exactly the plain scan's paths that lead to the map's target inside the map.
            PointerMap pm;
            CHECK(pm.Load(Utf8ToWide(mc.map), err), "maps %s: load", mc.what);
            std::set<std::string> want;
            for (const auto& ch : plain.Results())
            {
                uint64_t r = 0;
                if (pm.Resolve(ch, r) && r == pm.info.target) want.insert(Key(ch));
            }
            const std::set<std::string> got = keys(withMap);
            CHECK(got == want, "maps %s: %zu paths with the map, %zu of the plain scan's work in it", mc.what, got.size(), want.size());
            CHECK(got.size() == withMap.Results().size(), "maps %s: duplicates", mc.what);
            // The same through the background check of an existing list.
            CHECK(Scan(compared, fz, mc.o), "maps %s: scan to compare", mc.what);
            CHECK(compared.StartCompareMaps({ Utf8ToWide(mc.map) }, err) && RunJob(compared) && compared.LastError().empty() &&
                      compared.LastWasRescan(),
                  "maps %s: compare job: %s %s", mc.what, err.c_str(), compared.LastError().c_str());
            CHECK(keys(compared) == want, "maps %s: compare job kept %zu, want %zu", mc.what, compared.Results().size(), want.size());
            CHECK(want.size() < plain.Results().size(), "maps %s: the map removed nothing (%zu paths)", mc.what, want.size());
            Note("maps %s: %zu paths without the map, %zu with it (%.0f ms vs %.0f ms)", mc.what, plain.Results().size(),
                 got.size(), plain.LastDurationMs(), withMap.LastDurationMs());
            ShowSome(withMap, 5);
        }
        // The deep value's map while scanning for the hero: no hero path leads to the deep value there.
        {
            PointerScanner s;
            PointerScanOptions o = oh;
            o.compareMaps = { Utf8ToWide(mapDeep) };
            CHECK(Scan(s, fz, o), "maps wrong target: scan");
            CHECK(s.Results().empty(), "maps wrong target: %zu paths kept", s.Results().size());
            // Two maps: every path must pass both (hero map + itself again is the hero map's result).
            o.compareMaps = { Utf8ToWide(mapHero), Utf8ToWide(mapHero) };
            PointerScanner two, one;
            CHECK(Scan(two, fz, o), "maps twice: scan");
            o.compareMaps = { Utf8ToWide(mapHero) };
            CHECK(Scan(one, fz, o), "maps once: scan");
            CHECK(keys(two) == keys(one) && two.Stats().mapsCompared == 2, "maps twice: %zu vs %zu", two.Results().size(),
                  one.Results().size());
            // A missing map file fails the scan with a message, before reading the game.
            o.compareMaps = { Utf8ToWide(tmpDir + "\\nope.x90pm") };
            PointerScanner m;
            CHECK(m.Start(fz, o, err) && RunJob(m) && !m.LastError().empty() && m.Results().empty(),
                  "maps missing file: error '%s'", m.LastError().c_str());
            Note("maps: the wrong map keeps nothing, two maps = both, a missing map fails with '%s'", m.LastError().c_str());
        }
        fz.Resume();
    }
    proc2.Close();
    game2.Kill();
}

int main(int argc, char** argv)
{
    if (argc < 2)
    {
        printf("usage: pointerscan_test <TestTarget.exe> [<TestTarget32.exe> ...]\n");
        return 2;
    }
    char tmp[MAX_PATH];
    GetTempPathA(MAX_PATH, tmp);
    std::string dir = std::string(tmp) + "x90_ptrscan_test_" + std::to_string(GetCurrentProcessId());
    CreateDirectoryA(dir.c_str(), nullptr);
    for (int i = 1; i < argc; i++)
    {
        char full[MAX_PATH];
        GetFullPathNameA(argv[i], MAX_PATH, full, nullptr);
        TestBuild(Utf8ToWide(full), dir);
    }
    printf("\n%d checks, %d failed\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
