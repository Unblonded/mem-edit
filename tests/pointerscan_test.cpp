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
    bool Paths(uint64_t target, int maxDepth, int64_t maxOff, bool neg, bool known, int64_t lastOff, bool stop,
               std::set<std::string>& out, uint64_t visitCap = 200000000)
    {
        std::vector<uint64_t> chain{ target };
        std::vector<int64_t> suffix; // offsets, last first
        bool ok = true;
        std::function<void(uint64_t, int)> dfs = [&](uint64_t node, int depth) {
            if (!ok) return;
            const int64_t lo = (depth == 0 && known) ? lastOff : (neg ? -maxOff : 0);
            const int64_t hi = (depth == 0 && known) ? lastOff : maxOff;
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
                const Mod* m = StaticMod(l);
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
    const bool refOk = ref.Paths(target, o.maxDepth, (int64_t)o.maxOffset, o.allowNegative, o.knownLastOffset, o.lastOffset,
                                 o.stopAtStatic, want);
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
        o.knownLastOffset = true; // as from "find what writes": the value sits at +2C of its object
        o.lastOffset = 0x2C;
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
        o.knownLastOffset = true;
        o.lastOffset = 4;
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
        if (is32) { o.knownLastOffset = true; o.lastOffset = 0x18; }
        CompareWithReference(proc, heroHp, o, is32 ? "hero hp, depth 4, last offset 18" : "hero hp, depth 4");
        o.knownLastOffset = false;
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
        o.knownLastOffset = true;
        o.lastOffset = 0x18;
        if (is32) o.maxOffset = 0x400;
        CompareWithReference(proc, heroHp, o, is32 ? "hero hp, depth 4, last offset 18, max 400" : "hero hp, depth 5, last offset 18");
        o.maxOffset = 0x1000;
        o.knownLastOffset = is32;
        o.lastOffset = 0;
        o.maxDepth = 4;
        CompareWithReference(proc, ammo, o, is32 ? "weapon ammo, depth 4, last offset 0" : "weapon ammo, depth 4");
        o.maxDepth = 6;
        o.allowNegative = true;
        o.maxOffset = is32 ? 0x80 : 0x100;
        o.knownLastOffset = is32;
        o.lastOffset = 0x2C;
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
        o.knownLastOffset = true;
        o.lastOffset = 0x18;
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
        od.knownLastOffset = true;
        od.lastOffset = 0x2C;
        od.maxResults = 3000000;
        od.allowNegative = true;
        CHECK(Scan(d, proc, od), "save: deep scan");
        CHECK(d.Save(Utf8ToWide(saveDeep), err), "save deep: %s", err.c_str());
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
