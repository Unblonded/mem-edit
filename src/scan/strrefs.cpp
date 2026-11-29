#include "scan/strrefs.h"

#include <windows.h>
#include <algorithm>
#include <cstring>

namespace
{
struct Section
{
    uint32_t rva = 0, size = 0, flags = 0;
    char name[9] = {};
};

bool Printable(uint8_t c) { return (c >= 0x20 && c < 0x7F) || c == '\t' || c == '\n' || c == '\r'; }

template <class T> bool Get(const std::vector<uint8_t>& img, size_t off, T& out)
{
    if (off + sizeof(T) > img.size()) return false;
    memcpy(&out, img.data() + off, sizeof(T));
    return true;
}

// Start of the function containing `rva`, from the x64 exception directory (.pdata). Follows chained
// unwind entries back to the primary one.
uint32_t FunctionFor(const std::vector<uint8_t>& img, const std::vector<RUNTIME_FUNCTION>& pdata, uint32_t rva)
{
    auto it = std::upper_bound(pdata.begin(), pdata.end(), rva,
                               [](uint32_t v, const RUNTIME_FUNCTION& f) { return v < f.BeginAddress; });
    if (it == pdata.begin()) return 0;
    --it;
    if (rva >= it->EndAddress) return 0;
    RUNTIME_FUNCTION f = *it;
    for (int depth = 0; depth < 8; depth++)
    {
        uint8_t hdr[4];
        if (f.UnwindData & 1 || !Get(img, f.UnwindData, hdr)) break; // odd = points at another entry (rare)
        if (!((hdr[0] >> 3) & UNW_FLAG_CHAININFO)) break;
        size_t codes = (hdr[2] + 1) & ~1u; // unwind codes, padded to an even count
        RUNTIME_FUNCTION parent;
        if (!Get(img, f.UnwindData + 4 + codes * 2, parent)) break;
        f = parent;
    }
    return f.BeginAddress;
}
} // namespace

std::shared_ptr<StrScanResult> StrRefScanner::Scan(const Process& proc, const ModuleInfo& mod, const StrScanOptions& opts,
                                                   std::atomic<bool>* cancel, std::atomic<float>* progress,
                                                   std::string& error)
{
    auto res = std::make_shared<StrScanResult>();
    res->module = mod.name;
    res->moduleBase = mod.base;
    const bool is64 = proc.Is64();
    const size_t minLen = (size_t)std::max(2, opts.minLength);

    // Headers and sections.
    std::vector<uint8_t> img(mod.size);
    if (mod.size < 0x400 || proc.Read(mod.base, img.data(), 0x1000 < mod.size ? 0x1000 : mod.size) < 0x400)
    {
        error = "Could not read the module's headers.";
        return nullptr;
    }
    IMAGE_DOS_HEADER dos;
    uint32_t sig = 0;
    IMAGE_FILE_HEADER fh;
    if (!Get(img, 0, dos) || dos.e_magic != IMAGE_DOS_SIGNATURE || !Get(img, dos.e_lfanew, sig) || sig != IMAGE_NT_SIGNATURE ||
        !Get(img, dos.e_lfanew + 4, fh))
    {
        error = "Not a PE image.";
        return nullptr;
    }
    const size_t opt = dos.e_lfanew + 4 + sizeof(IMAGE_FILE_HEADER);
    const size_t secOff = opt + fh.SizeOfOptionalHeader;
    std::vector<Section> sections;
    for (int i = 0; i < fh.NumberOfSections; i++)
    {
        IMAGE_SECTION_HEADER sh;
        if (!Get(img, secOff + i * sizeof(sh), sh)) break;
        Section s;
        s.rva = sh.VirtualAddress;
        s.size = sh.Misc.VirtualSize ? sh.Misc.VirtualSize : sh.SizeOfRawData;
        s.flags = sh.Characteristics;
        memcpy(s.name, sh.Name, 8);
        if (s.rva >= mod.size) continue;
        s.size = std::min<uint32_t>(s.size, (uint32_t)(mod.size - s.rva));
        sections.push_back(s);
        proc.Read(mod.base + s.rva, img.data() + s.rva, s.size); // unreadable pages stay zero
    }
    if (sections.empty()) { error = "The module has no sections."; return nullptr; }

    // x64 unwind data, to name the function each reference is in.
    std::vector<RUNTIME_FUNCTION> pdata;
    if (is64)
    {
        IMAGE_DATA_DIRECTORY dir{};
        if (Get(img, opt + offsetof(IMAGE_OPTIONAL_HEADER64, DataDirectory) + IMAGE_DIRECTORY_ENTRY_EXCEPTION * sizeof(dir), dir) &&
            dir.VirtualAddress && dir.VirtualAddress + (uint64_t)dir.Size <= img.size())
        {
            pdata.resize(dir.Size / sizeof(RUNTIME_FUNCTION));
            memcpy(pdata.data(), img.data() + dir.VirtualAddress, pdata.size() * sizeof(RUNTIME_FUNCTION));
            std::sort(pdata.begin(), pdata.end(),
                      [](const RUNTIME_FUNCTION& a, const RUNTIME_FUNCTION& b) { return a.BeginAddress < b.BeginAddress; });
        }
    }

    uint64_t codeBytes = 0, dataBytes = 0, doneBytes = 0;
    for (const auto& s : sections) (s.flags & IMAGE_SCN_MEM_EXECUTE ? codeBytes : dataBytes) += s.size;
    const double totalWork = (double)dataBytes + codeBytes * 4.0 + 1; // code is the slower pass
    auto report = [&](double extra) { if (progress) *progress = (float)((doneBytes + extra) / totalWork); };

    // 1. Strings in the data sections.
    for (const auto& s : sections)
    {
        if (s.flags & IMAGE_SCN_MEM_EXECUTE) continue;
        if (!(s.flags & IMAGE_SCN_MEM_READ) || !strncmp(s.name, ".reloc", 6) || !strncmp(s.name, ".pdata", 6)) continue;
        const uint8_t* p = img.data() + s.rva;
        const size_t n = s.size;
        if (opts.ascii)
        {
            size_t i = 0;
            while (i < n)
            {
                if (!Printable(p[i])) { i++; continue; }
                size_t j = i;
                while (j < n && Printable(p[j])) j++;
                if (j < n && p[j] == 0 && j - i >= minLen)
                {
                    StrEntry e;
                    e.address = mod.base + s.rva + i;
                    e.text.assign((const char*)p + i, j - i);
                    res->strings.push_back(std::move(e));
                }
                i = j + 1;
            }
        }
        if (opts.utf16)
        {
            size_t i = 0;
            while (i + 1 < n)
            {
                if (!(Printable(p[i]) && p[i + 1] == 0)) { i += 2; continue; }
                size_t j = i;
                while (j + 1 < n && Printable(p[j]) && p[j + 1] == 0) j += 2;
                if (j + 1 < n && p[j] == 0 && p[j + 1] == 0 && (j - i) / 2 >= minLen)
                {
                    StrEntry e;
                    e.address = mod.base + s.rva + i;
                    e.wide = true;
                    for (size_t k = i; k < j; k += 2) e.text += (char)p[k];
                    res->strings.push_back(std::move(e));
                }
                i = j + 2;
            }
        }
        doneBytes += s.size;
        report(0);
        if (cancel && *cancel) return res;
    }
    std::sort(res->strings.begin(), res->strings.end(), [](const StrEntry& a, const StrEntry& b) { return a.address < b.address; });
    res->strings.erase(std::unique(res->strings.begin(), res->strings.end(),
                                   [](const StrEntry& a, const StrEntry& b) { return a.address == b.address; }),
                       res->strings.end());

    auto lookup = [&](uint64_t target) -> StrEntry* {
        auto it = std::lower_bound(res->strings.begin(), res->strings.end(), target,
                                   [](const StrEntry& e, uint64_t v) { return e.address < v; });
        return it != res->strings.end() && it->address == target ? &*it : nullptr;
    };
    const uint64_t lo = mod.base, hi = mod.base + mod.size;
    auto addRef = [&](StrEntry* e, uint64_t at) {
        StrRef r;
        r.address = at;
        if (!pdata.empty())
            if (uint32_t f = FunctionFor(img, pdata, (uint32_t)(at - mod.base))) r.function = mod.base + f;
        e->refs.push_back(r);
        res->totalRefs++;
    };

    // 2. Code that points at them.
    for (const auto& s : sections)
    {
        if (!(s.flags & IMAGE_SCN_MEM_EXECUTE)) continue;
        const uint8_t* p = img.data() + s.rva;
        const size_t n = s.size;
        const uint64_t va = mod.base + s.rva;
        for (size_t i = 0; i + 7 <= n; i++)
        {
            if ((i & 0xFFFFF) == 0)
            {
                report(i * 4.0);
                if (cancel && *cancel) return res;
            }
            if (is64)
            {
                // [REX] 8D/8B modrm(mod 00, rm 101) disp32 : lea/mov reg, [rip+disp32]
                size_t k = i;
                if ((p[k] & 0xF0) == 0x40) k++;
                if ((p[k] != 0x8D && p[k] != 0x8B) || (p[k + 1] & 0xC7) != 0x05) continue;
                int32_t disp;
                memcpy(&disp, p + k + 2, 4);
                const uint64_t target = va + k + 6 + disp;
                if (target < lo || target >= hi) continue;
                if (StrEntry* e = lookup(target))
                {
                    addRef(e, va + i);
                    i = k + 5; // skip past this instruction (the REX-less match at i+1 is the same one)
                }
            }
            else
            {
                // push imm32 / mov r32, imm32 / lea|mov r32, [disp32]
                size_t at;
                uint32_t v;
                if (p[i] == 0x68 || (p[i] >= 0xB8 && p[i] <= 0xBF)) { at = i; memcpy(&v, p + i + 1, 4); }
                else if ((p[i] == 0x8D || p[i] == 0x8B) && (p[i + 1] & 0xC7) == 0x05) { at = i; memcpy(&v, p + i + 2, 4); }
                else continue;
                if (v < lo || v >= hi) continue;
                if (StrEntry* e = lookup(v))
                {
                    addRef(e, va + at);
                    i += 4;
                }
            }
        }
        doneBytes += (uint64_t)s.size * 4;
        report(0);
    }
    if (progress) *progress = 1.0f;
    return res;
}

StrRefScanner::~StrRefScanner() { Reset(); }

void StrRefScanner::Start(const Process& proc, const ModuleInfo& mod, const StrScanOptions& opts)
{
    if (m_busy) return;
    if (m_thread.joinable()) m_thread.join();
    m_cancel = false;
    m_progress = 0;
    m_busy = true;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_status = "Scanning " + mod.name + "...";
    }
    m_thread = std::thread([this, &proc, mod, opts]() {
        std::string err;
        auto r = Scan(proc, mod, opts, &m_cancel, &m_progress, err);
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!r) m_status = err;
        else if (m_cancel) m_status = "Cancelled.";
        else
        {
            size_t used = 0;
            for (const auto& s : r->strings) used += !s.refs.empty();
            m_status = std::to_string(r->strings.size()) + " strings, " + std::to_string(used) + " referenced by code (" +
                       std::to_string(r->totalRefs) + " references).";
            m_result = r;
        }
        m_busy = false;
    });
}

void StrRefScanner::Cancel() { m_cancel = true; }

void StrRefScanner::Reset()
{
    m_cancel = true;
    if (m_thread.joinable()) m_thread.join();
    std::lock_guard<std::mutex> lock(m_mutex);
    m_result.reset();
    m_status.clear();
    m_busy = false;
}

std::string StrRefScanner::Status() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_status;
}

std::shared_ptr<const StrScanResult> StrRefScanner::Result() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_result;
}
