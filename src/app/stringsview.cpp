// String References window: list a module's strings and the code that uses each one.
#include "app/app.h"
#include "app/app_ui.h"
#include "ui/ui.h"

#include <algorithm>
#include <cctype>

namespace
{
bool ContainsText(const std::string& hay, const char* needle, bool matchCase)
{
    if (!*needle) return true;
    if (matchCase) return hay.find(needle) != std::string::npos;
    auto it = std::search(hay.begin(), hay.end(), needle, needle + strlen(needle),
                          [](char a, char b) { return tolower((unsigned char)a) == tolower((unsigned char)b); });
    return it != hay.end();
}

// One line for the table: control characters shown as escapes.
std::string Escaped(const std::string& s, size_t max = 300)
{
    std::string o;
    for (char c : s)
    {
        if (o.size() >= max) { o += "..."; break; }
        if (c == '\n') o += "\\n";
        else if (c == '\r') o += "\\r";
        else if (c == '\t') o += "\\t";
        else o += c;
    }
    return o;
}
} // namespace

void App::OpenStrings(const std::string& module)
{
    m_showStrings = true;
    if (!module.empty()) m_strModule = module;
    ImGui::SetWindowFocus(kWinStrings);
}

void App::DrawStrings()
{
    Glass::PrepareWindow(kWinStrings);
    ImGui::SetNextWindowSize(ImVec2(Px(900), Px(600)), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin(kWinStrings, &m_showStrings)) { ImGui::End(); return; }
    if (!m_proc.IsOpen())
    {
        Glass::EmptyState(ICON_DOC, "No process", "Attach to a process to find the code that uses its strings.", nullptr);
        ImGui::End();
        return;
    }

    // Module picker (the main module by default).
    auto mods = m_proc.Modules();
    if (mods.empty()) { ImGui::TextDisabled("No modules."); ImGui::End(); return; }
    const ModuleInfo* mod = nullptr;
    for (const auto& m : mods)
        if (m.name == m_strModule) mod = &m;
    if (!mod) { mod = &mods.front(); m_strModule = mod->name; }

    const bool busy = m_strScan.Busy();
    ImGui::BeginDisabled(busy);
    ImGui::SetNextItemWidth(Px(220));
    if (ImGui::BeginCombo("##smod", m_strModule.c_str(), ImGuiComboFlags_HeightLarge))
    {
        for (const auto& m : mods)
            if (ImGui::Selectable(m.name.c_str(), m.name == m_strModule)) m_strModule = m.name;
        ImGui::EndCombo();
    }
    ImGui::SameLine();
    ImGui::SetNextItemWidth(Px(90));
    ImGui::InputInt("Min length", &m_strOpts.minLength);
    m_strOpts.minLength = std::clamp(m_strOpts.minLength, 2, 64);
    ImGui::SameLine();
    ImGui::Checkbox("ASCII", &m_strOpts.ascii);
    ImGui::SameLine();
    ImGui::Checkbox("UTF-16", &m_strOpts.utf16);
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (busy)
    {
        ImGui::ProgressBar(m_strScan.Progress(), ImVec2(Px(160), 0));
        ImGui::SameLine();
        if (ImGui::Button(ICON_STOP "  Cancel")) m_strScan.Cancel();
    }
    else if (ImGui::Button(ICON_SEARCH "  Scan"))
    {
        m_strSel = -1;
        m_strScan.Start(m_proc, *mod, m_strOpts);
    }

    auto res = m_strScan.Result();
    const std::string status = m_strScan.Status();
    if (!res)
    {
        if (!busy)
            Glass::EmptyState(ICON_DOC, "Find string references",
                              status.empty() ? "Lists the module's text strings and every instruction that loads one. "
                                               "Search for a message you see in the game, then jump to the code."
                                             : status.c_str(),
                              nullptr);
        ImGui::End();
        return;
    }

    // Filter row.
    ImGui::SetNextItemWidth(Px(320));
    bool changed = ImGui::InputTextWithHint("##sfilter", "Filter strings", m_strFilter, sizeof(m_strFilter));
    ImGui::SameLine();
    changed |= ImGui::Checkbox("Match case", &m_strMatchCase);
    ImGui::SameLine();
    changed |= ImGui::Checkbox("Only used by code", &m_strOnlyRefs);
    if (changed || m_strViewFor != res.get())
    {
        if (m_strViewFor != res.get()) m_strSel = -1;
        m_strViewFor = res.get();
        m_strView.clear();
        for (int i = 0; i < (int)res->strings.size(); i++)
        {
            const auto& e = res->strings[i];
            if (m_strOnlyRefs && e.refs.empty()) continue;
            if (ContainsText(e.text, m_strFilter, m_strMatchCase)) m_strView.push_back(i);
        }
    }
    ImGui::SameLine();
    ImGui::TextDisabled("%zu shown  |  %s  %s", m_strView.size(), res->module.c_str(), status.c_str());

    const ImGuiTableFlags tf = ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_BordersInnerV |
                               ImGuiTableFlags_Resizable;
    const bool haveSel = m_strSel >= 0 && m_strSel < (int)res->strings.size();
    const float refsH = haveSel ? std::max(Px(140), ImGui::GetContentRegionAvail().y * 0.38f) : 0.0f;
    if (ImGui::BeginTable("##strs", 3, tf, ImVec2(0, haveSel ? -refsH : 0)))
    {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("Address", ImGuiTableColumnFlags_WidthFixed, Px(170));
        ImGui::TableSetupColumn("Refs", ImGuiTableColumnFlags_WidthFixed, Px(50));
        ImGui::TableSetupColumn("String", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableHeadersRow();
        ImGuiListClipper clip;
        clip.Begin((int)m_strView.size());
        while (clip.Step())
            for (int r = clip.DisplayStart; r < clip.DisplayEnd; r++)
            {
                const int idx = m_strView[r];
                const auto& e = res->strings[idx];
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                ImGui::PushID(idx);
                if (ImGui::Selectable(AddrText(e.address).c_str(), m_strSel == idx, ImGuiSelectableFlags_SpanAllColumns))
                    m_strSel = idx;
                if (ImGui::BeginPopupContextItem("##sctx"))
                {
                    m_strSel = idx;
                    if (ImGui::MenuItem(ICON_COPY "  Copy string")) ImGui::SetClipboardText(e.text.c_str());
                    if (ImGui::MenuItem(ICON_COPY "  Copy address")) ImGui::SetClipboardText(AddrText(e.address).c_str());
                    if (ImGui::MenuItem(ICON_CHIP "  Browse memory here")) { m_hex.GoTo(e.address); m_showHex = true; ImGui::SetWindowFocus(kWinHex); }
                    ImGui::EndPopup();
                }
                ImGui::TableNextColumn();
                if (e.refs.empty()) ImGui::TextDisabled("0");
                else ImGui::Text("%zu", e.refs.size());
                ImGui::TableNextColumn();
                if (e.wide) { ImGui::TextDisabled("L"); ImGui::SameLine(0, Px(4)); }
                ImGui::TextUnformatted(Escaped(e.text).c_str());
                ImGui::PopID();
            }
        ImGui::EndTable();
    }

    if (haveSel)
    {
        const auto& e = res->strings[m_strSel];
        ImGui::TextDisabled("Used by %zu instruction%s:", e.refs.size(), e.refs.size() == 1 ? "" : "s");
        ImGui::SameLine();
        ImGui::TextUnformatted(Escaped(e.text, 80).c_str());
        if (ImGui::BeginTable("##srefs", 3, tf))
        {
            ImGui::TableSetupScrollFreeze(0, 1);
            ImGui::TableSetupColumn("Address", ImGuiTableColumnFlags_WidthFixed, Px(220));
            ImGui::TableSetupColumn("Function", ImGuiTableColumnFlags_WidthFixed, Px(220));
            ImGui::TableSetupColumn("Instruction", ImGuiTableColumnFlags_WidthStretch);
            ImGui::TableHeadersRow();
            ImGuiListClipper clip;
            clip.Begin((int)e.refs.size());
            while (clip.Step())
                for (int r = clip.DisplayStart; r < clip.DisplayEnd; r++)
                {
                    const StrRef& ref = e.refs[r];
                    ImGui::TableNextRow();
                    ImGui::TableNextColumn();
                    ImGui::PushID(r);
                    ImGui::Selectable(m_proc.Symbolize(ref.address).c_str(), false,
                                      ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowDoubleClick);
                    if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(0)) StartDecompile(ref.address);
                    if (ImGui::BeginPopupContextItem("##rctx"))
                    {
                        if (ImGui::MenuItem(ICON_CODE "  Decompile")) StartDecompile(ref.address);
                        if (ref.function && ImGui::MenuItem(ICON_FLASH "  Hook this function with C++")) OpenCppHooks(ref.function);
                        if (ImGui::MenuItem(ICON_CHIP "  Browse memory here")) { m_hex.GoTo(ref.address); m_showHex = true; ImGui::SetWindowFocus(kWinHex); }
                        if (ImGui::MenuItem(ICON_COPY "  Copy address")) ImGui::SetClipboardText(AddrText(ref.address).c_str());
                        ImGui::EndPopup();
                    }
                    ImGui::TableNextColumn();
                    if (ref.function)
                    {
                        char fn[64];
                        snprintf(fn, sizeof(fn), "+0x%llX", (unsigned long long)(ref.address - ref.function));
                        ImGui::TextDisabled("%s %s", m_proc.Symbolize(ref.function).c_str(), fn);
                    }
                    else
                        ImGui::TextDisabled("-");
                    ImGui::TableNextColumn();
                    std::vector<uint8_t> bytes(16);
                    bytes.resize(m_proc.Read(ref.address, bytes.data(), bytes.size()));
                    std::vector<InstructionRow> rows;
                    DisassembleBytes(bytes, ref.address, m_proc.Is64(), rows);
                    ImGui::TextUnformatted(rows.empty() ? "?" : rows.front().text.c_str());
                    ImGui::PopID();
                }
            ImGui::EndTable();
        }
    }
    ImGui::End();
}
