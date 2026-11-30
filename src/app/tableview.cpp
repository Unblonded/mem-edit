// Cheat Table window: a tree of values and asm / C++ scripts for one game, switched on and off with
// checkboxes or hotkeys, saved as a shareable .x90t file (format in cheattable.h).
#include "app/app.h"
#include "app/app_ui.h"
#include "code/cpphook.h"
#include "scan/aobscan.h"
#include "ui/ui.h"
#include "misc/cpp/imgui_stdlib.h"

#include <windows.h>
#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <sstream>

namespace
{
const wchar_t* kTableFilter = L"x90 cheat table (*.x90t)\0*.x90t\0All files\0*.*\0";
const wchar_t* kOpenFilter = L"Tables (*.x90t, *.mtbl)\0*.x90t;*.mtbl\0x90 cheat table (*.x90t)\0*.x90t\0"
                             L"Old address table (*.mtbl)\0*.mtbl\0All files\0*.*\0";


const char* KindName(CtKind k)
{
    switch (k)
    {
    case CtKind::Group: return "Group";
    case CtKind::Value: return "Value";
    case CtKind::Asm: return "Asm script";
    default: return "C++ script";
    }
}

const char* kAsmTemplate =
    "// Runs when switched on. Switching off restores every byte written here and keeps the\n"
    "// allocated memory for next time, so no [DISABLE] section is needed.\n"
    "//\n"
    "// Tip: right-click an instruction in the Memory View and pick \"Detour script here\"\n"
    "// to get this filled in for that spot.\n"
    "//\n"
    "// Find the code (survives updates), then get memory near it:\n"
    "// aobscanmodule(INJECT, game.exe, 89 46 08 8B 45 ??)\n"
    "// alloc(newmem, 0x1000, INJECT)\n"
    "//\n"
    "// newmem:\n"
    "//   mov dword ptr [rsi+8], 999   // your code\n"
    "//   jmp return\n"
    "//\n"
    "// INJECT:\n"
    "//   jmp newmem\n"
    "//   nop 1                        // pad to the end of the instruction\n"
    "// return:\n";

const char* kCppTemplate =
    "#include \"memhook.h\"\n"
    "using namespace memhook;\n"
    "\n"
    "// Runs inside the game when this script is switched on / off.\n"
    "void OnEnable() {\n"
    "    Print(\"enabled\\n\");\n"
    "    // Write<int>(0x7FF6A0001234, 999);\n"
    "}\n"
    "\n"
    "void OnDisable() {\n"
    "    Print(\"disabled\\n\");\n"
    "}\n"
    "\n"
    "// With addresses in Hooks, this runs every time one is reached (site = its position in the list).\n"
    "// void OnCall(int site, Regs* r) {\n"
    "//     r->rax = 1; r->skipOriginal = 1;   // make the function return 1\n"
    "// }\n";

// The vector holding entry `id` and its index there.
bool Locate(std::vector<CtEntry>& v, int id, std::vector<CtEntry>*& parent, size_t& index)
{
    for (size_t i = 0; i < v.size(); i++)
    {
        if (v[i].id == id) { parent = &v; index = i; return true; }
        if (Locate(v[i].children, id, parent, index)) return true;
    }
    return false;
}

size_t EntrySize(const CtEntry& e)
{
    size_t s = ValueTypeSize(e.type);
    if (s) return s;
    int len = std::clamp(e.length, 1, 4096);
    return e.type == ValueType::WString ? (size_t)len * 2 : (size_t)len;
}

void Renumber(std::vector<CtEntry>& v, int& next)
{
    for (auto& e : v)
    {
        e.id = next++;
        Renumber(e.children, next);
    }
}
} // namespace

// ---------------------------------------------------------------------------------------- runtime

void App::TableFreeze()
{
    if (!m_proc.IsOpen()) return;
    ForEachEntry(m_table.entries, [&](CtEntry& e, int) {
        if (e.kind != CtKind::Value || !e.active || e.frozenBytes.empty()) return;
        uint64_t a = 0;
        if (EvaluateAddress(m_proc, e.address, a)) m_proc.Write(a, e.frozenBytes.data(), e.frozenBytes.size());
    });
}

void App::TableSetActive(CtEntry& e, bool on)
{
    if (e.kind == CtKind::Group || e.busy) return;
    if (!m_proc.IsOpen()) { e.status = "Attach to the game first."; return; }
    std::string err;
    switch (e.kind)
    {
    case CtKind::Value:
    {
        if (!on) { e.active = false; return; }
        uint64_t a = 0;
        std::vector<uint8_t> buf(EntrySize(e));
        if (!EvaluateAddress(m_proc, e.address, a, &err) || !m_proc.ReadExact(a, buf.data(), buf.size()))
        {
            e.status = err.empty() ? "Can't read the address." : err;
            return;
        }
        e.frozenBytes = buf;
        e.active = true;
        e.status.clear();
        return;
    }
    case CtKind::Asm:
        // Off the render thread: aobscan can take seconds. TablePoll picks up the result.
        TableStartAsmJob(e, on ? CtJob::On : CtJob::Off);
        e.status = on ? "Switching on..." : "Switching off...";
        return;
    case CtKind::Cpp:
    {
        if (!on)
        {
            if (!e.active) return;
            if (e.cpp && e.cpp->Loaded() && e.cpp->StartRun("@x90:disable", err)) e.busy = 2; // TablePoll finishes
            else
            {
                for (uint64_t h : e.hookEntries) m_detours.Remove(m_proc, h);
                e.hookEntries.clear();
                e.active = false;
            }
            return;
        }
        if (!e.cpp) e.cpp = std::make_shared<CppHook>((uint32_t)e.id);
        if (!e.cpp->Available(err)) { e.status = err; return; }
        if (!e.cpp->Attach(m_proc, err)) { e.status = err; return; }

        // Hook sites. A rebuild is needed whenever there are hooks (their thunks point into caves
        // that were freed when the script was last switched off) or the code changed.
        std::vector<uint64_t> tramps;
        std::stringstream ss(e.hooks);
        std::string item;
        while (std::getline(ss, item, ','))
        {
            item.erase(0, item.find_first_not_of(" \t"));
            item.erase(item.find_last_not_of(" \t") + 1);
            if (item.empty()) continue;
            uint64_t a = 0, tramp = 0;
            if (!EvaluateAddress(m_proc, item, a, &err) ||
                !m_detours.InstallHook(m_proc, a, 0, tramp, err, "Cheat table"))
            {
                for (uint64_t h : e.hookEntries) m_detours.Remove(m_proc, h);
                e.hookEntries.clear();
                e.status = "hook " + item + ": " + err;
                return;
            }
            e.hookEntries.push_back(a);
            const Detour* d = m_detours.Find(a);
            tramps.push_back(d && d->cave ? d->cave + 16 : 0);
        }
        if (tramps.empty() && e.cpp->Loaded() && e.builtSource == e.script)
        {
            if (!e.cpp->StartRun("@x90:enable", err)) { e.status = err; return; }
            e.active = true;
            e.busy = 3;
            return;
        }
        if (!e.cpp->StartApply(m_proc, tramps, e.script, err))
        {
            for (uint64_t h : e.hookEntries) m_detours.Remove(m_proc, h);
            e.hookEntries.clear();
            e.status = err;
            return;
        }
        e.busy = 1;
        e.status = "Building...";
        e.log += "[building]\n";
        return;
    }
    default: return;
    }
}

void App::TableStartAsmJob(CtEntry& e, int mode)
{
    auto job = std::make_shared<CtJob>();
    job->mode = (CtJob::Mode)mode;
    job->state = e.asmState;
    CtJob* j = job.get(); // the entry owns the job; ~CtJob joins, so the thread never outlives it
    const Process* proc = &m_proc;
    job->thread = std::thread([j, proc, script = e.script] {
        switch (j->mode)
        {
        case CtJob::On: j->ok = AsmEnable(*proc, script, j->state, j->err); break;
        case CtJob::Off: j->ok = AsmDisable(*proc, script, j->state, j->err); break;
        case CtJob::Check: j->ok = AsmCheck(*proc, script, j->listing, j->err); break;
        }
        j->done = true;
    });
    e.job = std::move(job);
    e.busy = 4;
}

void App::TableFinishAsmJob(CtEntry& e, bool wait)
{
    if (!e.job || (!wait && !e.job->done)) return;
    std::shared_ptr<CtJob> job = std::move(e.job);
    if (job->thread.joinable()) job->thread.join();
    e.busy = 0;
    if (job->mode == CtJob::Check)
    {
        m_tableListingFor = e.id;
        m_tableListing = job->ok ? job->listing : "error: " + job->err;
        e.status.clear();
        return;
    }
    e.asmState = std::move(job->state);
    const bool on = job->mode == CtJob::On;
    if (job->ok)
    {
        e.active = on;
        e.status.clear();
        Log(std::string("Table: ") + e.name + (on ? " on" : " off"));
    }
    else
    {
        e.status = job->err;
        Log("Table: " + e.name + ": " + job->err);
    }
}

void App::TablePoll()
{
    ForEachEntry(m_table.entries, [&](CtEntry& e, int) {
        if (e.job) TableFinishAsmJob(e, false);
        if (e.kind != CtKind::Cpp || !e.cpp) return;
        std::string err;
        if (e.busy == 1)
        {
            bool ok = false;
            std::string log;
            std::vector<uint64_t> thunks;
            if (e.cpp->FinishApply(ok, log, thunks))
            {
                if (!log.empty()) e.log += log;
                if (ok)
                {
                    for (size_t i = 0; i < e.hookEntries.size(); i++)
                    {
                        const Detour* d = m_detours.Find(e.hookEntries[i]);
                        if (!d) continue;
                        const uint64_t t = i < thunks.size() ? thunks[i] : 0;
                        m_detours.SetHookTarget(m_proc, e.hookEntries[i], t ? t : d->cave + 16);
                    }
                    e.builtSource = e.script;
                    if (e.cpp->StartRun("@x90:enable", err)) { e.busy = 3; e.active = true; e.status.clear(); }
                    else { e.busy = 0; e.status = err; }
                    Log("Table: " + e.name + " on");
                }
                else
                {
                    for (uint64_t h : e.hookEntries) m_detours.Remove(m_proc, h);
                    e.hookEntries.clear();
                    e.busy = 0;
                    e.status = "Build failed - see the output below.";
                    e.log += "[build failed]\n";
                    Log("Table: " + e.name + ": build failed");
                }
            }
        }
        else if (e.busy == 3 && !e.cpp->Running())
            e.busy = 0;
        else if (e.busy == 2 && !e.cpp->Running())
        {
            for (uint64_t h : e.hookEntries) m_detours.Remove(m_proc, h);
            e.hookEntries.clear();
            e.busy = 0;
            e.active = false;
            Log("Table: " + e.name + " off");
        }
        if (e.cpp->Attached()) e.cpp->DrainOutput(e.log);
        if (e.log.size() > (256u << 10)) e.log.erase(0, e.log.size() - (192u << 10));
    });
}

void App::TableDeactivateAll(bool processAlive)
{
    ForEachEntry(m_table.entries, [&](CtEntry& e, int) {
        std::string err;
        TableFinishAsmJob(e, true); // let a running switch finish, so what it wrote is undone below
        if (processAlive && e.active && e.kind == CtKind::Asm) AsmDisable(m_proc, e.script, e.asmState, err);
        if (processAlive && e.kind == CtKind::Cpp)
            for (uint64_t h : e.hookEntries) m_detours.Remove(m_proc, h);
        e.hookEntries.clear();
        e.cpp.reset();
        e.builtSource.clear();
        e.asmState = AsmState{}; // allocations belonged to that process
        e.active = false;
        e.busy = 0;
    });
}

// ---------------------------------------------------------------------------------------- files

void App::TableOpenFile()
{
    std::wstring path;
    if (!PickFile(m_hwnd, false, kOpenFilter, L"x90t", path)) return;
    std::ifstream f(path, std::ios::binary);
    std::stringstream ss;
    ss << f.rdbuf();
    CheatTable t;
    std::string err;
    const bool legacy = f && ParseAddressTableV1(ss.str(), t);
    if (!legacy && (!f || !ParseTable(ss.str(), t, err)))
    {
        Log("Could not open the cheat table: " + (err.empty() ? std::string("unreadable file") : err));
        return;
    }
    TableDeactivateAll(m_proc.IsOpen() && m_proc.IsAlive());
    if (legacy)
    {
        // Converted, not overwritten: Save asks where to put the .x90t.
        std::wstring stem = path.substr(path.find_last_of(L"\\/") + 1);
        stem = stem.substr(0, stem.find_last_of(L'.'));
        t.name = WideToUtf8(stem.c_str());
        if (m_proc.IsOpen()) t.game = m_proc.Name();
        t.dirty = true;
    }
    else
    {
        t.path = WideToUtf8(path.c_str());
        t.fromFile = true;
    }
    m_table = std::move(t);
    m_tableSel = 0;
    m_tableListing.clear();
    Log("Opened cheat table " + m_table.name);
}

void App::TableRequestOpen()
{
    OpenWindow(m_showTable, kWinTable);
    m_tableConfirm = m_table.dirty ? 2 : -2; // DrawTable asks first when there are unsaved changes
}

void App::TableAddWatches(bool selectedOnly)
{
    int n = 0;
    for (const auto& w : m_watches)
    {
        if (selectedOnly && !w.selected) continue;
        CtEntry e;
        e.id = m_table.nextId++;
        e.kind = CtKind::Value;
        e.name = w.description;
        e.address = w.expression;
        e.type = w.type;
        e.length = w.length;
        e.hex = w.hex;
        m_table.entries.push_back(std::move(e));
        n++;
    }
    if (!n) return;
    if (m_table.game.empty() && m_proc.IsOpen()) m_table.game = m_proc.Name();
    m_table.dirty = true;
    OpenWindow(m_showTable, kWinTable);
    Log("Added " + std::to_string(n) + (n == 1 ? " entry" : " entries") + " to cheat table " + m_table.name);
}

void App::TableCheckSignatures()
{
    if (!m_proc.IsOpen() || m_sigCheckJob.valid()) return;
    std::vector<ScriptRef> scripts;
    ForEachEntry(m_table.entries, [&](CtEntry& e, int) {
        if (e.kind == CtKind::Asm) scripts.push_back({ e.id, e.name, e.script });
    });
    m_sigCheckJob = std::async(std::launch::async, [this, scripts] { return CheckSignatures(m_proc, scripts); });
}

void App::DrawSignatureHealth()
{
    // A finished check: keep the details here and the summary in the table (saved with it).
    if (m_sigCheckJob.valid() && m_sigCheckJob.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
    {
        m_sigHealth = m_sigCheckJob.get();
        m_table.checked = SummarizeSignatures(m_proc, m_sigHealth);
        m_table.dirty = true;
        const SigCheck& k = m_table.checked;
        Log("Cheat table: " + std::to_string(k.ok) + " of " + std::to_string(k.total) + " signatures match " + k.module +
            (k.missing ? ", " + std::to_string(k.missing) + " missing" : "") +
            (k.ambiguous ? ", " + std::to_string(k.ambiguous) + " match more than once" : ""));
    }
    if (m_sigBuildPid != m_proc.Pid())
    {
        SigCheck now;
        m_sigBuildNow = m_proc.IsOpen() && GameBuild(m_proc, now) ? now.timestamp : 0;
        m_sigBuildPid = m_proc.Pid();
    }

    const SigCheck& k = m_table.checked;
    if (m_sigCheckJob.valid())
    {
        ImGui::TextDisabled(ICON_SHIELD "  Checking the signatures...");
        return;
    }
    if (k.module.empty()) return;
    const bool otherBuild = m_sigBuildNow && _stricmp(k.module.c_str(), m_proc.Name().c_str()) == 0 && k.timestamp != m_sigBuildNow;
    const ImVec4 col = k.missing ? kColErr : k.ambiguous || otherBuild ? kColChanged : kColOk;
    ImGui::TextColored(col, ICON_SHIELD "  Signatures: %d of %d match", k.ok, k.total);
    ImGui::SameLine();
    std::string issues;
    if (k.missing) issues += std::to_string(k.missing) + " missing  ";
    if (k.ambiguous) issues += std::to_string(k.ambiguous) + " match more than once  ";
    ImGui::TextDisabled("%s(checked %s against %s build %08X)", issues.c_str(), k.date.c_str(), k.module.c_str(), k.timestamp);
    if (otherBuild)
    {
        ImGui::TextColored(kColChanged, ICON_WARNING "  The attached %s is a different build (%08X). Check the signatures again.",
                           m_proc.Name().c_str(), m_sigBuildNow);
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("Details")) ImGui::OpenPopup("##sighealth");
    if (ImGui::BeginPopup("##sighealth"))
    {
        if (m_sigHealth.empty())
        {
            ImGui::TextDisabled("From the saved check:");
            for (const auto& d : k.details) ImGui::TextUnformatted(d.c_str());
            if (k.details.empty()) ImGui::TextDisabled("(details are listed after a check in this session)");
        }
        else if (ImGui::BeginTable("##sh", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_BordersInnerV))
        {
            ImGui::TableSetupColumn("Script");
            ImGui::TableSetupColumn("Symbol");
            ImGui::TableSetupColumn("State");
            ImGui::TableSetupColumn("Where");
            ImGui::TableHeadersRow();
            for (size_t i = 0; i < m_sigHealth.size(); i++)
            {
                const SigHealth& h = m_sigHealth[i];
                ImGui::PushID((int)i);
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(h.entry.c_str());
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(h.sig.name.c_str());
                ImGui::SetItemTooltip("%s", h.sig.pattern.c_str());
                ImGui::TableNextColumn();
                if (h.matches == 1) ImGui::TextColored(kColOk, "ok");
                else if (h.matches > 1) ImGui::TextColored(kColChanged, "more than one match");
                else
                {
                    ImGui::TextColored(kColErr, "missing");
                    ImGui::SameLine();
                    if (ImGui::TextLink("Re-find"))
                    {
                        OpenAobRefind(h.sig.pattern, h.sig.module, h.entryId, h.sig.name);
                        ImGui::CloseCurrentPopup();
                    }
                }
                ImGui::TableNextColumn();
                if (h.address)
                {
                    if (ImGui::TextLink(m_proc.Symbolize(h.address).c_str())) ShowDisasm(h.address);
                }
                else ImGui::TextDisabled("%s", h.error.c_str());
                ImGui::PopID();
            }
            ImGui::EndTable();
        }
        ImGui::Separator();
        if (ImGui::Button(ICON_COPY "  Copy report"))
        {
            std::string r = m_table.name + " - signatures checked " + k.date + " against " + k.module + " build " +
                            [&] { char b[16]; snprintf(b, sizeof(b), "%08X", k.timestamp); return std::string(b); }() + "\n";
            for (const auto& d : k.details) r += d + "\n";
            ImGui::SetClipboardText(r.c_str());
        }
        ImGui::SameLine();
        ImGui::TextDisabled("Saved with the table, so whoever opens it sees which build it was checked on.");
        ImGui::EndPopup();
    }
}

bool App::TableSave(bool saveAs)
{
    std::wstring path = Utf8ToWide(m_table.path);
    if (saveAs || path.empty())
    {
        if (path.empty()) path = Utf8ToWide(m_table.name);
        for (auto& c : path)
            if (wcschr(L"\\/:*?\"<>|", c)) c = L'_';
        if (!PickFile(m_hwnd, true, kTableFilter, L"x90t", path)) return false;
    }
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    f << SerializeTable(m_table);
    if (!f) { Log("Could not write the cheat table."); return false; }
    m_table.path = WideToUtf8(path.c_str());
    m_table.dirty = false;
    Log("Saved cheat table " + m_table.path);
    return true;
}

void App::TableAdd(CtKind kind, int nearId)
{
    CtEntry e;
    e.id = m_table.nextId++;
    e.kind = kind;
    switch (kind)
    {
    case CtKind::Group: e.name = "New group"; break;
    case CtKind::Value:
        e.name = "New value";
        e.address = m_proc.IsOpen() ? m_proc.Symbolize(m_hex.Cursor()) : "";
        break;
    case CtKind::Asm: e.name = "New asm script"; e.script = kAsmTemplate; break;
    case CtKind::Cpp: e.name = "New C++ script"; e.script = kCppTemplate; break;
    }
    std::vector<CtEntry>* parent = nullptr;
    size_t index = 0;
    if (nearId && Locate(m_table.entries, nearId, parent, index))
    {
        if ((*parent)[index].kind == CtKind::Group)
        {
            (*parent)[index].open = true;
            (*parent)[index].children.push_back(std::move(e));
        }
        else parent->insert(parent->begin() + index + 1, std::move(e));
    }
    else m_table.entries.push_back(std::move(e));
    m_tableSel = m_table.nextId - 1;
    m_table.dirty = true;
}

void App::TableAddDetourScript(uint64_t a)
{
    if (!m_proc.IsOpen()) return;
    const std::string sym = m_proc.Symbolize(a);

    // Instructions overwritten by the 5-byte jmp (whole instructions only).
    struct Stolen { AobInsn ins; std::vector<uint8_t> bytes; };
    std::vector<Stolen> stolen;
    int len = 0;
    while (len < 5)
    {
        AobInsn ins = AobDecode(m_proc, a + len);
        if (!ins.ok || ins.length <= 0 || ins.text.empty())
        {
            Log("Detour script: can't decode the instruction at " + m_proc.Symbolize(a + len));
            return;
        }
        Stolen s{ ins, std::vector<uint8_t>((size_t)ins.length) };
        m_proc.Read(a + len, s.bytes.data(), s.bytes.size());
        len += ins.length;
        stolen.push_back(std::move(s));
    }

    const std::string findLine = TableFindLine(a);

    // Copy the stolen instructions into the cave. Branch / RIP-relative targets become names relative
    // to INJECT (define), so they follow the game when it loads somewhere else next time.
    std::string defines, copied;
    int refs = 0;
    for (const Stolen& s : stolen)
    {
        std::string text = s.ins.text;
        if (s.ins.hasTarget)
        {
            // Replace the hex number Zydis printed for the target ("0x00007FF6A0001234") with refN.
            for (size_t p = text.find("0x"); p != std::string::npos; p = text.find("0x", p + 2))
            {
                size_t q = p + 2;
                while (q < text.size() && isxdigit((unsigned char)text[q])) q++;
                if (q == p + 2 || strtoull(text.substr(p + 2, q - p - 2).c_str(), nullptr, 16) != s.ins.target) continue;
                const std::string name = "ref" + std::to_string(++refs);
                const int64_t d = (int64_t)(s.ins.target - a);
                defines += "define(" + name + ", INJECT" + (d < 0 ? "-" : "+") + ToHex((uint64_t)(d < 0 ? -d : d)) + ")\n";
                text.replace(p, q - p, name);
                break;
            }
        }
        std::string line = "  " + text;
        if (line.size() < 40) line.resize(40, ' ');
        copied += line + "   // " + BytesToHex(s.bytes.data(), s.bytes.size()) + "\n";
    }

    std::string script;
    script += "// Detour at " + sym + " (" + std::to_string(len) + " bytes taken by the jump).\n";
    script += "// Switching off puts the original bytes back.\n";
    script += findLine;
    script += "alloc(newmem, 0x1000, INJECT)\n";
    script += defines;
    script += "\nnewmem:\n";
    script += "  // your code here\n\n";
    script += "  // original code:\n";
    script += copied;
    script += "  jmp return\n\n";
    script += "INJECT:\n";
    script += "  jmp newmem\n";
    if (len > 5) script += "  nop " + std::to_string(len - 5) + "\n";
    script += "return:\n";

    TableAddScript("Detour " + sym, std::move(script));
    Log("Added a detour script for " + sym + " to the cheat table");
}

std::string App::TableFindLine(uint64_t a)
{
    // Where the code is found: a signature (unique in its module) survives game updates. It is
    // searched for in all memory, not just that module: modules named with a build hash
    // ("game-image-b99f876b74d4a77f.dll") change name with every update, and the scan runs on a
    // worker thread anyway. Otherwise a fixed module+offset (or a raw address).
    std::string module;
    if (ModuleInfo mi; m_proc.ModuleFromAddress(a, mi)) module = mi.name; // plain name, never the quoted form
    if (!module.empty())
    {
        SigMakerResult sig = MakeSignature(m_proc, a, SigMakerOptions{});
        if (sig.ok && sig.unique && sig.pattern.resultOffset == 0)
            return "aobscan(INJECT, " + sig.pattern.ToIda() + ")   // in " + module + "\n";
    }
    return "define(INJECT, " + (module.empty() ? ToHex(a) : m_proc.Symbolize(a)) +
           ")   // fixed address: no unique signature here\n";
}

void App::TableAddScript(const std::string& name, std::string script)
{
    CtEntry e;
    e.id = m_table.nextId++;
    e.kind = CtKind::Asm;
    e.name = name;
    e.script = std::move(script);
    m_table.entries.push_back(std::move(e));
    if (m_table.game.empty()) m_table.game = m_proc.Name();
    m_tableSel = m_table.nextId - 1;
    m_table.dirty = true;
    OpenWindow(m_showTable, kWinTable);
}

void App::TableAddNopScript(uint64_t a)
{
    if (!m_proc.IsOpen()) return;
    AobInsn ins = AobDecode(m_proc, a);
    if (!ins.ok || ins.length <= 0)
    {
        Log("NOP script: can't decode the instruction at " + m_proc.Symbolize(a));
        return;
    }
    const std::string sym = m_proc.Symbolize(a);
    std::string script;
    script += "// Stops " + ins.text + " at " + sym + " from running (" + std::to_string(ins.length) + " bytes).\n";
    script += "// For a value it writes, that freezes it at whatever it is now. Switching off restores it.\n";
    script += TableFindLine(a);
    script += "\nINJECT:\n";
    script += "  nop " + std::to_string(ins.length) + "\n";
    TableAddScript("NOP " + ins.text, std::move(script));
    Log("Added a NOP script for " + sym + " to the cheat table");
}

// ---------------------------------------------------------------------------------------- UI

void App::TableRows(std::vector<CtEntry>& v, int depth)
{
    for (auto& e : v)
    {
        ImGui::PushID(e.id);
        ImGui::TableNextRow();

        // On / off
        ImGui::TableNextColumn();
        if (e.kind != CtKind::Group)
        {
            bool on = e.active;
            ImGui::BeginDisabled(e.busy != 0);
            if (ImGui::Checkbox("##on", &on)) TableSetActive(e, on);
            ImGui::EndDisabled();
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                ImGui::SetTooltip(e.kind == CtKind::Value ? "Freeze at the current value" : "Switch the script on / off");
        }

        // Name (tree)
        ImGui::TableNextColumn();
        ImGuiTreeNodeFlags tf = ImGuiTreeNodeFlags_SpanAvailWidth | ImGuiTreeNodeFlags_OpenOnArrow;
        if (e.kind != CtKind::Group) tf |= ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_NoTreePushOnOpen;
        if (m_tableSel == e.id) tf |= ImGuiTreeNodeFlags_Selected;
        if (e.kind == CtKind::Group) ImGui::SetNextItemOpen(e.open);
        const char* icon = e.kind == CtKind::Group ? ICON_LAYERS : e.kind == CtKind::Value ? ICON_STAR : e.kind == CtKind::Asm ? ICON_CHIP : ICON_CODE;
        bool open = ImGui::TreeNodeEx("##node", tf, "%s  %s", icon, e.name.c_str());
        if (e.kind == CtKind::Group) e.open = open;
        if (ImGui::IsItemClicked() && !ImGui::IsItemToggledOpen()) m_tableSel = e.id;
        if (ImGui::BeginPopupContextItem("##ctx"))
        {
            m_tableSel = e.id;
            if (ImGui::BeginMenu(ICON_ADD "  Add"))
            {
                for (CtKind k : { CtKind::Value, CtKind::Asm, CtKind::Cpp, CtKind::Group })
                    if (ImGui::MenuItem(KindName(k))) m_tableOp = { 4, e.id, k };
                ImGui::EndMenu();
            }
            if (ImGui::MenuItem(ICON_COPY "  Duplicate")) m_tableOp = { 3, e.id };
            uint64_t at = 0;
            if (e.kind == CtKind::Value && m_proc.IsOpen() && EvaluateAddress(m_proc, e.address, at))
            {
                ImGui::Separator();
                if (ImGui::MenuItem(ICON_ADD "  Add to address list")) AddWatch(at, e.type, e.length);
                DrawAddressTools(at, e.type, (int)EntrySize(e));
                if (IsCodeAddress(at)) DrawCodeTools(at);
                ImGui::Separator();
            }
            if (e.kind == CtKind::Asm)
            {
                const auto sigs = ScriptAobScans(e.script);
                if (ImGui::BeginMenu(ICON_SEARCH "  Re-find signature", m_proc.IsOpen() && !sigs.empty()))
                {
                    for (const auto& sig : sigs)
                        if (ImGui::MenuItem(sig.name.c_str(), sig.pattern.substr(0, 32).c_str()))
                            OpenAobRefind(sig.pattern, sig.module, e.id, sig.name);
                    ImGui::EndMenu();
                }
                ImGui::SetItemTooltip("For a script that stopped working after a game update: find where the\n"
                                      "signature's code went and put a new signature in the script.");
            }
            if (ImGui::MenuItem("Move up")) m_tableOp = { 1, e.id };
            if (ImGui::MenuItem("Move down")) m_tableOp = { 2, e.id };
            ImGui::Separator();
            if (ImGui::MenuItem(ICON_DELETE "  Delete")) m_tableOp = { 5, e.id };
            ImGui::EndPopup();
        }

        // Value / status
        ImGui::TableNextColumn();
        if (e.kind == CtKind::Cpp && e.status.rfind("No Visual C++ compiler", 0) == 0)
        {
            // The one error the user fixes outside x90: link straight to the installer.
            ImGui::TextLinkOpenURL(ICON_WARNING " Get Build Tools", CppHook::kBuildToolsUrl);
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", e.status.c_str());
        }
        else if (!e.status.empty())
        {
            // A signature that no longer matches: one click to look for where the code went.
            if (e.kind == CtKind::Asm && !e.busy && m_proc.IsOpen() && e.status.find("not found (game updated?)") != std::string::npos)
            {
                const size_t a = e.status.find("pattern for ") + 12, b = e.status.find(" not found");
                const std::string name = a >= 12 && b > a ? e.status.substr(a, b - a) : "";
                for (const auto& sig : ScriptAobScans(e.script))
                {
                    if (sig.name != name) continue;
                    if (ImGui::TextLink(ICON_SEARCH " Re-find")) OpenAobRefind(sig.pattern, sig.module, e.id, sig.name);
                    ImGui::SetItemTooltip("Look for where %s's code went after the update", name.c_str());
                    ImGui::SameLine();
                    break;
                }
            }
            ImGui::TextColored(e.busy ? kColAccent : kColErr, "%s", e.status.c_str());
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", e.status.c_str());
        }
        else if (e.kind == CtKind::Value)
        {
            uint64_t a = 0;
            std::vector<uint8_t> buf(EntrySize(e));
            if (m_proc.IsOpen() && EvaluateAddress(m_proc, e.address, a) && m_proc.ReadExact(a, buf.data(), buf.size()))
            {
                std::string text = FormatValue(e.type, buf.data(), buf.size(), e.hex);
                if (m_mono) ImGui::PushFont(m_mono);
                ImGui::Selectable((text + "##val").c_str(), false, ImGuiSelectableFlags_AllowDoubleClick);
                if (m_mono) ImGui::PopFont();
                if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(0))
                {
                    m_tableEditId = e.id;
                    snprintf(m_tableEditBuf, sizeof(m_tableEditBuf), "%s", text.c_str());
                    m_tableOpenEdit = true;
                }
                ImGui::SetItemTooltip("%s  (%s)\nDouble-click to change", AddrText(a).c_str(), ValueTypeName(e.type));
            }
            else
                ImGui::TextDisabled(m_proc.IsOpen() ? "??" : "-");
        }
        else if (e.kind != CtKind::Group)
            ImGui::TextDisabled("%s", e.busy == 2 ? "switching off..." : e.active ? "on" : KindName(e.kind));

        // Hotkey
        ImGui::TableNextColumn();
        if (m_tableCapture == e.id) ImGui::TextColored(kColAccent, "press keys...");
        else if (e.hotkey.vk) ImGui::TextDisabled("%s", HotkeyText(e.hotkey).c_str());

        if (e.kind == CtKind::Group && open)
        {
            TableRows(e.children, depth + 1);
            ImGui::TreePop();
        }
        ImGui::PopID();
    }
}

void App::TableEditor(CtEntry& e)
{
    const float labelW = Px(90);
    auto label = [&](const char* t) {
        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("%s", t);
        ImGui::SameLine(labelW);
    };
    label("Name");
    ImGui::SetNextItemWidth(Px(300));
    if (ImGui::InputText("##name", &e.name)) m_table.dirty = true;
    ImGui::SameLine();
    ImGui::TextDisabled("Hotkey");
    ImGui::SameLine();
    std::string hk = m_tableCapture == e.id ? "Press keys... (Esc)" : e.hotkey.vk ? HotkeyText(e.hotkey) : "(none)";
    if (ImGui::Button((hk + "##hk").c_str(), ImVec2(Px(150), 0)))
    {
        m_tableCapture = m_tableCapture == e.id ? 0 : e.id;
        m_hkCaptureArmed = false;
    }
    if (e.hotkey.vk)
    {
        ImGui::SameLine();
        if (ImGui::SmallButton(ICON_DELETE "##clearhk")) { e.hotkey = CtHotkey{}; m_table.dirty = true; }
        ImGui::SetItemTooltip("Remove the hotkey");
    }

    if (e.kind == CtKind::Value)
    {
        label("Address");
        ImGui::SetNextItemWidth(Px(420));
        if (ImGui::InputTextWithHint("##addr", "game.exe+1234  or  [[game.exe+1234]+10]+8", &e.address)) m_table.dirty = true;
        label("Type");
        ImGui::SetNextItemWidth(Px(150));
        if (ImGui::BeginCombo("##type", ValueTypeName(e.type)))
        {
            for (int i = 0; i < (int)ValueType::Count; i++)
                if (ImGui::Selectable(ValueTypeName((ValueType)i), (int)e.type == i))
                {
                    e.type = (ValueType)i;
                    e.active = false;
                    m_table.dirty = true;
                }
            ImGui::EndCombo();
        }
        ImGui::SameLine();
        if (ImGui::Checkbox("Hex", &e.hex)) m_table.dirty = true;
        if (e.type == ValueType::String || e.type == ValueType::WString || e.type == ValueType::ByteArray)
        {
            ImGui::SameLine();
            ImGui::SetNextItemWidth(Px(110));
            if (ImGui::InputInt("Length", &e.length)) { e.length = std::clamp(e.length, 1, 4096); m_table.dirty = true; }
        }
        return;
    }
    if (e.kind == CtKind::Group) return;

    if (e.kind == CtKind::Cpp)
    {
        label("Hooks");
        ImGui::SetNextItemWidth(-FLT_MIN);
        ImGui::BeginDisabled(e.active || e.busy);
        if (ImGui::InputTextWithHint("##hooks", "optional: game.exe+1A2B30, game.exe+1A2C00  (OnCall's site 0, 1, ...)", &e.hooks))
            m_table.dirty = true;
        ImGui::EndDisabled();
    }

    // Toolbar for the source.
    if (e.kind == CtKind::Asm)
    {
        ImGui::BeginDisabled(e.busy != 0);
        if (ImGui::Button(e.busy && e.job && e.job->mode == CtJob::Check ? ICON_PLAY "  Checking..." : ICON_PLAY "  Check"))
        {
            m_tableListingFor = e.id;
            if (!m_proc.IsOpen()) m_tableListing = "Attach to the game to check the script.";
            else
            {
                m_tableListing = "Checking (scanning for the AOB patterns)...";
                TableStartAsmJob(e, CtJob::Check);
            }
        }
        ImGui::EndDisabled();
        ImGui::SetItemTooltip("Assemble without writing anything and show the bytes");
        ImGui::SameLine();
        ImGui::TextDisabled("aobscanmodule  alloc  define  label  name:  [ENABLE]/[DISABLE] optional");
    }
    else
    {
        ImGui::TextDisabled(e.active ? "Switch it off to edit. Switching on rebuilds when the code changed."
                                     : "Needs Visual Studio's C++ compiler. Print() output shows below.");
        std::string whyNot;
        if (!e.active && !m_cpp.Available(whyNot) && !CppHook::Searching())
        {
            ImGui::SameLine();
            ImGui::TextLinkOpenURL(ICON_WARNING " Not installed - download Build Tools", CppHook::kBuildToolsUrl);
        }
    }

    if (e.kind == CtKind::Cpp && e.cpp) DrawCppWatches(*e.cpp);
    const bool showOut = (e.kind == CtKind::Asm && m_tableListingFor == e.id && !m_tableListing.empty()) ||
                         (e.kind == CtKind::Cpp && !e.log.empty());
    const float outH = showOut ? std::max(Px(90), ImGui::GetContentRegionAvail().y * 0.28f) : 0.0f;
    if (m_mono) ImGui::PushFont(m_mono);
    ImGui::BeginDisabled(e.kind == CtKind::Cpp && (e.active || e.busy));
    // Fill the rest of the editor. A height of exactly 0 means ImGui's default (~8 lines), which left a
    // short box and a big empty gap under it, so without the output pane use -FLT_MIN (all the space).
    const float srcH = showOut ? -(outH + ImGui::GetStyle().ItemSpacing.y) : -FLT_MIN;
    if (ImGui::InputTextMultiline("##src", &e.script, ImVec2(-FLT_MIN, srcH),
                                  ImGuiInputTextFlags_AllowTabInput))
        m_table.dirty = true;
    ImGui::EndDisabled();
    if (showOut)
    {
        std::string& out = e.kind == CtKind::Asm ? m_tableListing : e.log;
        ImGui::BeginChild("##out", ImVec2(0, 0), ImGuiChildFlags_Borders);
        ImGui::TextUnformatted(out.c_str());
        if (e.kind == CtKind::Cpp && ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 4) ImGui::SetScrollHereY(1.0f);
        ImGui::EndChild();
    }
    if (m_mono) ImGui::PopFont();
}

void App::DrawTable()
{
    Glass::PrepareWindow(kWinTable);
    ImGui::SetNextWindowSize(ImVec2(Px(900), Px(640)), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin(kWinTable, &m_showTable)) { ImGui::End(); return; }

    // Toolbar
    if (ImGui::Button(ICON_ADD "  New")) m_tableConfirm = m_table.dirty ? 1 : -1;
    ImGui::SameLine();
    if (ImGui::Button(ICON_OPEN "  Open...")) TableRequestOpen();
    ImGui::SameLine();
    if (ImGui::Button(ICON_SAVE "  Save")) TableSave(false);
    ImGui::SameLine();
    if (ImGui::Button("Save as...")) TableSave(true);
    ImGui::SameLine();
    ImGui::TextDisabled("|");
    ImGui::SameLine();
    if (ImGui::Button(ICON_ADD "  Add"))
        ImGui::OpenPopup("##addmenu");
    if (ImGui::BeginPopup("##addmenu"))
    {
        for (CtKind k : { CtKind::Value, CtKind::Asm, CtKind::Cpp, CtKind::Group })
            if (ImGui::MenuItem(KindName(k))) TableAdd(k, m_tableSel);
        ImGui::Separator();
        if (ImGui::MenuItem("Everything in the address list", nullptr, false, !m_watches.empty())) TableAddWatches(false);
        ImGui::EndPopup();
    }
    ImGui::SameLine();
    {
        int asmScripts = 0;
        ForEachEntry(m_table.entries, [&](CtEntry& e, int) { asmScripts += e.kind == CtKind::Asm && e.script.find("aobscan") != std::string::npos; });
        ImGui::BeginDisabled(!m_proc.IsOpen() || !asmScripts || m_sigCheckJob.valid());
        if (ImGui::Button(ICON_SHIELD "  Check signatures")) TableCheckSignatures();
        ImGui::EndDisabled();
        ImGui::SetItemTooltip("Scan the game for every aobscan in the table's scripts: which still match once, and\n"
                              "which broke with an update. The result is saved with the table.");
    }
    ImGui::SameLine();
    if (ImGui::Button(ICON_INFO "  Table info")) ImGui::OpenPopup("##info");
    if (ImGui::BeginPopup("##info"))
    {
        ImGui::TextDisabled("Shown to anyone who opens the table.");
        bool ch = false;
        ImGui::SetNextItemWidth(Px(360));
        ch |= ImGui::InputText("Name", &m_table.name);
        ImGui::SetNextItemWidth(Px(360));
        ch |= ImGui::InputText("Author", &m_table.author);
        ImGui::SetNextItemWidth(Px(360));
        ch |= ImGui::InputTextWithHint("Game", "game.exe", &m_table.game);
        if (m_proc.IsOpen() && m_table.game.empty() && ImGui::SmallButton(("Use " + m_proc.Name()).c_str()))
        {
            m_table.game = m_proc.Name();
            ch = true;
        }
        ch |= ImGui::InputTextMultiline("About", &m_table.about, ImVec2(Px(360), Px(90)));
        if (ch) m_table.dirty = true;
        ImGui::EndPopup();
    }

    // Header: name, file, warnings.
    ImGui::PushFont(Glass::GetFonts().bold ? Glass::GetFonts().bold : ImGui::GetFont());
    ImGui::TextUnformatted(m_table.name.c_str());
    ImGui::PopFont();
    ImGui::SameLine();
    std::string sub;
    if (!m_table.author.empty()) sub += "by " + m_table.author + "   ";
    if (!m_table.game.empty()) sub += "for " + m_table.game + "   ";
    sub += m_table.path.empty() ? "not saved" : m_table.path;
    if (m_table.dirty) sub += "  (unsaved changes)";
    ImGui::TextDisabled("%s", sub.c_str());
    if (!m_table.about.empty()) ImGui::TextWrapped("%s", m_table.about.c_str());
    if (m_proc.IsOpen() && !m_table.game.empty() && _stricmp(m_table.game.c_str(), m_proc.Name().c_str()) != 0)
        ImGui::TextColored(kColErr, ICON_WARNING "  Made for %s, but x90 is attached to %s.", m_table.game.c_str(), m_proc.Name().c_str());
    DrawSignatureHealth();
    if (m_table.fromFile)
    {
        int scripts = 0;
        ForEachEntry(m_table.entries, [&](CtEntry& e, int) { scripts += e.kind == CtKind::Asm || e.kind == CtKind::Cpp; });
        if (scripts)
        {
            ImGui::TextColored(kColErr, ICON_SHIELD "  This table has %d script%s that run code inside the game. "
                                                     "Read them before switching them on if you don't know who made it.",
                               scripts, scripts == 1 ? "" : "s");
            ImGui::SameLine();
            if (ImGui::SmallButton("Got it")) m_table.fromFile = false;
        }
    }

    // Entry tree (top) and the selected entry's editor (bottom).
    CtEntry* sel = m_tableSel ? FindEntry(m_table.entries, m_tableSel) : nullptr;
    if (!sel) m_tableSel = 0;
    const bool bigEditor = sel && (sel->kind == CtKind::Asm || sel->kind == CtKind::Cpp);
    const float avail = ImGui::GetContentRegionAvail().y;
    const float treeH = sel ? (bigEditor ? avail * 0.38f : avail - Px(150)) : 0.0f;
    if (m_table.entries.empty())
    {
        Glass::EmptyState(ICON_PIN, "Empty table",
                          "Add values to watch and freeze, and asm or C++ scripts to switch on and off. Give any of them "
                          "a hotkey, then save the table to share it.",
                          nullptr);
    }
    else if (ImGui::BeginTable("##ct", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_BordersInnerV |
                                             ImGuiTableFlags_Resizable,
                               ImVec2(0, treeH)))
    {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("On", ImGuiTableColumnFlags_WidthFixed, Px(34));
        ImGui::TableSetupColumn("Name", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthFixed, Px(220));
        ImGui::TableSetupColumn("Hotkey", ImGuiTableColumnFlags_WidthFixed, Px(110));
        ImGui::TableHeadersRow();
        TableRows(m_table.entries, 0);
        ImGui::EndTable();
    }
    if (sel)
    {
        ImGui::Separator();
        ImGui::BeginChild("##editor", ImVec2(0, 0));
        TableEditor(*sel);
        ImGui::EndChild();
    }

    // Deferred tree edits (safe now that nothing is iterating the entries).
    if (m_tableOp.op)
    {
        std::vector<CtEntry>* parent = nullptr;
        size_t i = 0;
        if (Locate(m_table.entries, m_tableOp.id, parent, i))
        {
            switch (m_tableOp.op)
            {
            case 1: if (i > 0) std::swap((*parent)[i], (*parent)[i - 1]); break;
            case 2: if (i + 1 < parent->size()) std::swap((*parent)[i], (*parent)[i + 1]); break;
            case 3:
            {
                CtEntry copy = (*parent)[i];
                std::vector<CtEntry> one{ copy };
                ForEachEntry(one, [](CtEntry& c, int) { c.active = false; c.busy = 0; c.cpp.reset(); c.job.reset(); c.asmState = AsmState{}; c.hookEntries.clear(); c.builtSource.clear(); });
                Renumber(one, m_table.nextId);
                one[0].name += " (copy)";
                parent->insert(parent->begin() + i + 1, std::move(one[0]));
                break;
            }
            case 4: TableAdd(m_tableOp.kind, m_tableOp.id); break;
            case 5:
            {
                // Switch it (and anything inside) off first, so nothing is left patched.
                std::vector<CtEntry> gone{ (*parent)[i] };
                parent->erase(parent->begin() + i);
                ForEachEntry(gone, [&](CtEntry& c, int) {
                    std::string err;
                    TableFinishAsmJob(c, true);
                    if (c.active && c.kind == CtKind::Asm) AsmDisable(m_proc, c.script, c.asmState, err);
                    if (c.kind == CtKind::Cpp)
                    {
                        if (c.active && c.cpp && c.cpp->Loaded()) c.cpp->StartRun("@x90:disable", err);
                        for (uint64_t h : c.hookEntries) m_detours.Remove(m_proc, h);
                    }
                });
                if (m_tableSel == m_tableOp.id) m_tableSel = 0;
                break;
            }
            }
            if (m_tableOp.op != 4) m_table.dirty = true;
        }
        m_tableOp = {};
    }

    // New / Open with unsaved changes.
    if (m_tableConfirm > 0) ImGui::OpenPopup("Discard changes?");
    if (ImGui::BeginPopupModal("Discard changes?", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
    {
        ImGui::Text("\"%s\" has unsaved changes.", m_table.name.c_str());
        if (ImGui::Button("Save first")) { if (TableSave(false)) m_tableConfirm = -m_tableConfirm; else m_tableConfirm = 0; ImGui::CloseCurrentPopup(); }
        ImGui::SameLine();
        if (ImGui::Button("Discard")) { m_tableConfirm = -m_tableConfirm; ImGui::CloseCurrentPopup(); }
        ImGui::SameLine();
        if (ImGui::Button("Cancel")) { m_tableConfirm = 0; ImGui::CloseCurrentPopup(); }
        ImGui::EndPopup();
    }
    if (m_tableConfirm == -1)
    {
        TableDeactivateAll(m_proc.IsOpen() && m_proc.IsAlive());
        m_table = CheatTable{};
        if (m_proc.IsOpen()) m_table.game = m_proc.Name();
        m_tableSel = 0;
        m_tableConfirm = 0;
    }
    else if (m_tableConfirm == -2)
    {
        m_tableConfirm = 0;
        TableOpenFile();
    }

    // Value edit popup.
    if (m_tableOpenEdit) { ImGui::OpenPopup("##tedit"); m_tableOpenEdit = false; }
    if (ImGui::BeginPopup("##tedit"))
    {
        CtEntry* e = FindEntry(m_table.entries, m_tableEditId);
        if (!e) ImGui::CloseCurrentPopup();
        else
        {
            if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
            ImGui::SetNextItemWidth(Px(220));
            bool enter = ImGui::InputText("##v", m_tableEditBuf, sizeof(m_tableEditBuf), ImGuiInputTextFlags_EnterReturnsTrue);
            ImGui::SameLine();
            if (ImGui::Button("Set") || enter)
            {
                ParsedValue v = ParseValue(e->type, m_tableEditBuf, e->hex);
                uint64_t a = 0;
                if (v.ok && (e->type == ValueType::String || e->type == ValueType::WString))
                {
                    v.bytes.push_back(0);
                    if (e->type == ValueType::WString) v.bytes.push_back(0);
                }
                if (!v.ok) Log(std::string("Not a valid ") + ValueTypeName(e->type));
                else if (!EvaluateAddress(m_proc, e->address, a) || !m_proc.Write(a, v.bytes.data(), v.bytes.size()))
                    Log("Could not write " + e->name);
                else if (e->active) e->frozenBytes = v.bytes;
                ImGui::CloseCurrentPopup();
            }
        }
        ImGui::EndPopup();
    }
    ImGui::End();
}
