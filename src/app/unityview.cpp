// Unity Classes window: dump a Unity game's classes (IL2CPP or Mono) through its own runtime, browse
// fields and methods, find live instances and dissect them with the real field names.
#include "app/app.h"
#include "app/app_ui.h"
#include "ui/ui.h"

#include <algorithm>
#include <cctype>

namespace
{
bool ContainsNoCase(const std::string& hay, const char* needle)
{
    if (!*needle) return true;
    auto it = std::search(hay.begin(), hay.end(), needle, needle + strlen(needle),
                          [](char a, char b) { return tolower((unsigned char)a) == tolower((unsigned char)b); });
    return it != hay.end();
}

// C# type names are long; show the last part of System.* names.
std::string ShortType(const std::string& t)
{
    if (t.rfind("System.", 0) == 0 && t.find('.', 7) == std::string::npos) return t.substr(7);
    return t;
}

std::string CIdent(const std::string& s)
{
    std::string o;
    for (char c : s) o += isalnum((unsigned char)c) ? c : '_';
    if (o.empty() || isdigit((unsigned char)o[0])) o = "_" + o;
    return o;
}

// A packed C struct of the class's instance layout, gaps as padding.
std::string ExportUnityClass(const UnityClass& c, bool is64)
{
    auto fields = UnityClassLayout(c, is64);
    std::string out = "// " + c.FullName() + (c.parent.empty() ? "" : " : " + c.parent) + "  (" + c.assembly + ")\n";
    out += "#pragma pack(push, 1)\nstruct " + CIdent(c.name) + "\n{\n";
    uint32_t at = 0;
    char line[256];
    for (const auto& f : fields)
    {
        if (f.offset > at)
        {
            snprintf(line, sizeof(line), "    uint8_t _pad%04X[0x%X];\n", at, f.offset - at);
            out += line;
        }
        snprintf(line, sizeof(line), "    %-10s %s; // 0x%X\n", FieldKindCType(f.kind), CIdent(f.name).c_str(), f.offset);
        out += line;
        at = f.offset + FieldSize(f.kind, f.len, is64);
    }
    if ((int)at < c.size)
    {
        snprintf(line, sizeof(line), "    uint8_t _pad%04X[0x%X];\n", at, c.size - at);
        out += line;
        at = c.size;
    }
    out += "};\n#pragma pack(pop)\n";
    snprintf(line, sizeof(line), "static_assert(sizeof(%s) == 0x%X);\n", CIdent(c.name).c_str(), at);
    out += line;
    return out;
}
} // namespace

void App::DissectUnityInstance(const UnityClass& c, uint64_t address)
{
    OpenStructure(address);
    for (auto& s : m_structs)
        if (s.id == m_structFocus)
        {
            s.name = c.name;
            uint32_t size = (uint32_t)std::max(c.size, 16);
            s.size = (size + 7) & ~7u;
            s.fields = UnityClassLayout(c, m_proc.Is64());
            s.guessed = false; // the view fills the gaps between the named fields
        }
}

void App::StopUnityFind()
{
    m_unityFindCancel = true;
    if (m_unityFind.valid()) m_unityFind.wait();
    m_unityFind = {};
    m_unityFindCancel = false;
}

void App::DrawUnity()
{
    Glass::PrepareWindow(kWinUnity);
    ImGui::SetNextWindowSize(ImVec2(Px(980), Px(620)), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin(kWinUnity, &m_showUnity)) { ImGui::End(); return; }

    if (!m_proc.IsOpen())
    {
        Glass::EmptyState(ICON_PUZZLE, "No process", "Attach to a Unity game to list its classes.", nullptr);
        ImGui::End();
        return;
    }
    const std::string runtime = DetectUnityRuntime(m_proc);
    auto dump = m_unity.Result();
    const auto state = m_unity.GetState();
    if (!dump && state != UnityDumper::State::Working)
    {
        if (runtime.empty())
        {
            Glass::EmptyState(ICON_PUZZLE, "Not a Unity game",
                              "No GameAssembly.dll (IL2CPP) or mono DLL is loaded in this process. If the game is still "
                              "starting, wait for its first scene.",
                              nullptr);
            ImGui::End();
            return;
        }
        if (!m_proc.Is64())
        {
            Glass::EmptyState(ICON_PUZZLE, "64-bit only", "The class dumper supports 64-bit Unity games.", nullptr);
            ImGui::End();
            return;
        }
        std::string hint = "This is a " + runtime +
                           " game. x90 loads a small agent into it that asks the runtime for every class, field and "
                           "method. The game keeps running; anti-cheat may object.";
        if (state == UnityDumper::State::Failed) hint = m_unity.Status();
        if (Glass::EmptyState(ICON_PUZZLE, state == UnityDumper::State::Failed ? "Dump failed" : "Dump Unity classes",
                              hint.c_str(), state == UnityDumper::State::Failed ? "Try again" : "Dump classes"))
            m_unity.Start(m_proc.Pid());
        ImGui::End();
        return;
    }

    // Toolbar: status / progress, re-dump, filter.
    if (state == UnityDumper::State::Working)
    {
        uint32_t done, total;
        m_unity.Progress(done, total);
        char txt[96];
        if (total) snprintf(txt, sizeof(txt), "%u / %u classes", done, total);
        else snprintf(txt, sizeof(txt), "%s", m_unity.Status().c_str());
        ImGui::ProgressBar(total ? (float)done / total : -1.0f * (float)ImGui::GetTime(), ImVec2(Px(320), 0), txt);
        ImGui::SameLine();
        if (ImGui::Button(ICON_STOP "  Cancel")) m_unity.Cancel();
    }
    else
    {
        if (ImGui::Button(ICON_REFRESH "  Dump again")) { StopUnityFind(); m_unityInstances.clear(); m_unity.Start(m_proc.Pid()); }
        ImGui::SameLine();
        ImGui::TextColored(state == UnityDumper::State::Failed ? kColErr : kColOk, "%s", m_unity.Status().c_str());
        if (dump && !dump->errors.empty())
        {
            ImGui::SameLine();
            ImGui::TextColored(kColErr, ICON_WARNING " %zu unreadable", dump->errors.size());
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", dump->errors.front().c_str());
        }
    }
    if (!dump) { ImGui::End(); return; }

    ImGui::SetNextItemWidth(Px(300));
    bool filterChanged = ImGui::InputTextWithHint("##ufilter", "Filter classes (name or namespace)", m_unityFilter, sizeof(m_unityFilter));
    ImGui::SameLine();
    filterChanged |= ImGui::Checkbox("Fields too", &m_unityFilterFields);
    if (filterChanged || m_unityViewDump != dump.get())
    {
        if (m_unityViewDump != dump.get()) { m_unitySel = -1; m_unityInstances.clear(); }
        m_unityViewDump = dump.get();
        m_unityView.clear();
        for (int i = 0; i < (int)dump->classes.size(); i++)
        {
            const auto& c = dump->classes[i];
            bool hit = ContainsNoCase(c.FullName(), m_unityFilter);
            if (!hit && m_unityFilterFields)
                for (const auto& f : c.fields)
                    if ((hit = ContainsNoCase(f.name, m_unityFilter))) break;
            if (hit) m_unityView.push_back(i);
        }
        std::sort(m_unityView.begin(), m_unityView.end(), [&](int a, int b) {
            return dump->classes[a].FullName() < dump->classes[b].FullName();
        });
    }
    ImGui::SameLine();
    ImGui::TextDisabled("%zu of %zu classes", m_unityView.size(), dump->classes.size());

    // Left: class list.
    const float listW = Px(340);
    ImGuiTableFlags tf = ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_BordersInnerV;
    if (ImGui::BeginTable("##uclasses", 2, tf, ImVec2(listW, 0)))
    {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("Class", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("Assembly", ImGuiTableColumnFlags_WidthFixed, Px(110));
        ImGui::TableHeadersRow();
        ImGuiListClipper clip;
        clip.Begin((int)m_unityView.size());
        while (clip.Step())
            for (int r = clip.DisplayStart; r < clip.DisplayEnd; r++)
            {
                const int idx = m_unityView[r];
                const auto& c = dump->classes[idx];
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                ImGui::PushID(idx);
                const char* tag = (c.flags & 2) ? "enum " : (c.flags & 4) ? "interface " : (c.flags & 1) ? "struct " : "";
                std::string label = std::string(tag) + c.FullName();
                if (ImGui::Selectable(label.c_str(), m_unitySel == idx, ImGuiSelectableFlags_SpanAllColumns))
                {
                    if (m_unitySel != idx) { StopUnityFind(); m_unityInstances.clear(); }
                    m_unitySel = idx;
                }
                ImGui::TableNextColumn();
                ImGui::TextDisabled("%s", c.assembly.c_str());
                ImGui::PopID();
            }
        ImGui::EndTable();
    }

    ImGui::SameLine();
    ImGui::BeginChild("##udetail", ImVec2(0, 0), ImGuiChildFlags_None);
    if (m_unitySel < 0 || m_unitySel >= (int)dump->classes.size())
    {
        Glass::EmptyState(ICON_LIST, "Pick a class", "Its fields, methods and live instances show here.", nullptr);
        ImGui::EndChild();
        ImGui::End();
        return;
    }
    const UnityClass& c = dump->classes[m_unitySel];
    const bool is64 = m_proc.Is64();

    ImGui::PushFont(Glass::GetFonts().title ? Glass::GetFonts().title : ImGui::GetFont());
    ImGui::TextUnformatted(c.name.c_str());
    ImGui::PopFont();
    ImGui::TextDisabled("%s%s%s   size 0x%X   class %s", c.ns.empty() ? "" : (c.ns + "   ").c_str(),
                        c.parent.empty() ? "" : ": ", c.parent.c_str(), c.size, AddrText(c.klass).c_str());

    if (ImGui::Button(ICON_COPY "  Copy as C struct"))
    {
        ImGui::SetClipboardText(ExportUnityClass(c, is64).c_str());
        Log("Copied " + c.FullName() + " as a C struct");
    }
    ImGui::SameLine();
    const bool finding = m_unityFind.valid();
    if (finding)
    {
        if (m_unityFind.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
        {
            m_unityInstances = m_unityFind.get();
            m_unityInstFor = c.klass;
            m_unityFind = {};
        }
        else
        {
            if (ImGui::Button(ICON_STOP "  Stop searching")) StopUnityFind();
            ImGui::SameLine();
            ImGui::TextDisabled("Searching the heap...");
        }
    }
    else if (!(c.flags & (1 | 4)) && ImGui::Button(ICON_SEARCH "  Find instances"))
    {
        m_unityInstances.clear();
        m_unityFindCancel = false;
        auto keep = dump; // keep the dump alive while the search runs
        const uint64_t klass = c.klass;
        m_unityFind = std::async(std::launch::async, [this, keep, klass]() {
            return UnityDumper::FindInstances(m_proc, *keep, klass, 500, &m_unityFindCancel);
        });
    }

    if (ImGui::BeginTabBar("##utabs"))
    {
        char title[64];
        int nf = 0;
        for (const auto& f : c.fields) nf += !f.IsConst();
        snprintf(title, sizeof(title), "Fields (%d)###f", nf);
        if (ImGui::BeginTabItem(title))
        {
            if (ImGui::BeginTable("##ufields", 3, tf))
            {
                ImGui::TableSetupScrollFreeze(0, 1);
                ImGui::TableSetupColumn("Offset", ImGuiTableColumnFlags_WidthFixed, Px(70));
                ImGui::TableSetupColumn("Type", ImGuiTableColumnFlags_WidthFixed, Px(220));
                ImGui::TableSetupColumn("Name", ImGuiTableColumnFlags_WidthStretch);
                ImGui::TableHeadersRow();
                for (const auto& f : c.fields)
                {
                    if (f.IsConst()) continue;
                    ImGui::TableNextRow();
                    ImGui::TableNextColumn();
                    if (f.IsStatic()) ImGui::TextDisabled("static");
                    else ImGui::Text("0x%X", f.offset);
                    ImGui::TableNextColumn();
                    std::string t = ShortType(f.type);
                    if (f.kind == 'e') t = "enum : " + t;
                    ImGui::TextUnformatted(t.c_str());
                    ImGui::TableNextColumn();
                    ImGui::TextUnformatted(f.name.c_str());
                }
                ImGui::EndTable();
            }
            ImGui::EndTabItem();
        }
        snprintf(title, sizeof(title), "Methods (%zu)###m", c.methods.size());
        if (ImGui::BeginTabItem(title))
        {
            if (dump->runtime == "mono")
                ImGui::TextDisabled("Mono compiles methods when they first run, so there are no addresses to hook here.");
            if (ImGui::BeginTable("##umethods", 2, tf))
            {
                ImGui::TableSetupScrollFreeze(0, 1);
                ImGui::TableSetupColumn("Method", ImGuiTableColumnFlags_WidthStretch);
                ImGui::TableSetupColumn("Address", ImGuiTableColumnFlags_WidthFixed, Px(200));
                ImGui::TableHeadersRow();
                int i = 0;
                for (const auto& m : c.methods)
                {
                    ImGui::TableNextRow();
                    ImGui::TableNextColumn();
                    ImGui::PushID(i++);
                    char sig[512];
                    snprintf(sig, sizeof(sig), "%s%s %s(%u arg%s)", (m.flags & 0x10) ? "static " : "", ShortType(m.ret).c_str(),
                             m.name.c_str(), m.params, m.params == 1 ? "" : "s");
                    ImGui::Selectable(sig, false, ImGuiSelectableFlags_SpanAllColumns);
                    if (m.address && ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(0)) StartDecompile(m.address);
                    if (m.address && ImGui::BeginPopupContextItem("##mctx"))
                    {
                        if (ImGui::MenuItem(ICON_CODE "  Decompile")) StartDecompile(m.address);
                        if (ImGui::MenuItem(ICON_FLASH "  Hook with C++")) OpenCppHooks(m.address);
                        if (ImGui::MenuItem(ICON_CHIP "  Browse memory here")) { m_hex.GoTo(m.address); m_showHex = true; ImGui::SetWindowFocus(kWinHex); }
                        if (ImGui::MenuItem(ICON_COPY "  Copy address")) ImGui::SetClipboardText(AddrText(m.address).c_str());
                        ImGui::EndPopup();
                    }
                    ImGui::TableNextColumn();
                    if (m.address) ImGui::TextUnformatted(AddrText(m.address).c_str());
                    else ImGui::TextDisabled((m.flags & 0x400) ? "abstract" : "-");
                    ImGui::PopID();
                }
                ImGui::EndTable();
            }
            ImGui::EndTabItem();
        }
        if (!(c.flags & (1 | 4)))
        {
            const bool have = m_unityInstFor == c.klass;
            snprintf(title, sizeof(title), "Instances (%zu)###i", have ? m_unityInstances.size() : (size_t)0);
            if (ImGui::BeginTabItem(title))
            {
                if (!have || m_unityInstances.empty())
                    ImGui::TextDisabled(finding ? "Searching..." : have ? "No live instances found." : "Press Find instances to search the heap.");
                else if (ImGui::BeginTable("##uinst", 2, tf))
                {
                    ImGui::TableSetupScrollFreeze(0, 1);
                    ImGui::TableSetupColumn("Object", ImGuiTableColumnFlags_WidthStretch);
                    ImGui::TableSetupColumn("##act", ImGuiTableColumnFlags_WidthFixed, Px(200));
                    ImGui::TableHeadersRow();
                    for (size_t i = 0; i < m_unityInstances.size(); i++)
                    {
                        const uint64_t a = m_unityInstances[i];
                        ImGui::TableNextRow();
                        ImGui::TableNextColumn();
                        ImGui::PushID((int)i);
                        ImGui::TextUnformatted(AddrText(a).c_str());
                        ImGui::TableNextColumn();
                        if (ImGui::SmallButton(ICON_LAYERS " Dissect")) DissectUnityInstance(c, a);
                        ImGui::SameLine();
                        if (ImGui::SmallButton(ICON_CHIP " Memory")) { m_hex.GoTo(a); m_showHex = true; ImGui::SetWindowFocus(kWinHex); }
                        ImGui::PopID();
                    }
                    ImGui::EndTable();
                }
                ImGui::EndTabItem();
            }
        }
        ImGui::EndTabBar();
    }
    ImGui::EndChild();
    ImGui::End();
}
