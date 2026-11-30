// Code Filter window: narrow a module's functions down to the ones an in-game action runs.
#include "app/app.h"
#include "app/app_ui.h"
#include "ui/ui.h"

#include <algorithm>

void App::DrawCodeFilter()
{
    Glass::PrepareWindow(kWinCodeFilter);
    ImGui::SetNextWindowSize(ImVec2(Px(620), Px(560)), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin(kWinCodeFilter, &m_showCodeFilter)) { ImGui::End(); return; }
    if (!m_proc.IsOpen())
    {
        Glass::EmptyState(ICON_FLASH, "No process", "Attach to a process to find the code behind an action.", nullptr);
        ImGui::End();
        return;
    }
    if (!m_proc.Is64())
    {
        Glass::EmptyState(ICON_FLASH, "64-bit only", "The code filter runs through the injected agent, which supports 64-bit games.", nullptr);
        ImGui::End();
        return;
    }

    CodeFilter& cf = m_codeFilter;
    const bool busy = cf.Busy();
    if (!cf.Active())
    {
        auto mods = m_proc.Modules();
        if (mods.empty()) { ImGui::TextDisabled("No modules."); ImGui::End(); return; }
        if (std::none_of(mods.begin(), mods.end(), [&](const ModuleInfo& m) { return m.name == m_cfModule; }))
            m_cfModule = mods.front().name;
        ImGui::SetNextItemWidth(Px(240));
        if (ImGui::BeginCombo("##cfmod", m_cfModule.c_str(), ImGuiComboFlags_HeightLarge))
        {
            for (const auto& m : mods)
                if (ImGui::Selectable(m.name.c_str(), m.name == m_cfModule)) m_cfModule = m.name;
            ImGui::EndCombo();
        }
        ImGui::SameLine();
        if (ImGui::Button(ICON_PLAY "  Start"))
        {
            ModuleInfo mod;
            std::string err;
            if (!m_proc.FindModule(m_cfModule, mod)) Log("Code filter: module not found");
            else if (!cf.Start(m_proc.Pid(), mod.name, mod.base, err)) Log("Code filter: " + err);
            else Log("Code filter: watching " + std::to_string(cf.Total()) + " functions of " + mod.name);
        }
        ImGui::Spacing();
        ImGui::TextWrapped("Finds the functions behind something you do in the game, e.g. the code that runs when you "
                           "jump, shoot or take damage.");
        ImGui::Spacing();
        ImGui::TextDisabled("1.  Start, then let the game idle for a moment and press \"Remove what ran\".");
        ImGui::TextDisabled("    Repeat while moving around without doing the action.");
        ImGui::TextDisabled("2.  Do the action, then press \"Keep what ran\".");
        ImGui::TextDisabled("3.  Alternate until a handful of functions is left.");
        ImGui::Spacing();
        ImGui::TextDisabled("Every function start gets a one-shot int3, planted and caught by the injected agent\n"
                            "(no debugger attached). Games that check their own code may notice. Tiny leaf\n"
                            "functions have no unwind entry and aren't covered.");
        ImGui::End();
        return;
    }

    const auto ran = cf.RanSinceStep();
    ImGui::Text("%s", cf.Module().c_str());
    ImGui::SameLine();
    if (busy) ImGui::TextDisabled("arming...");
    else
        ImGui::TextDisabled("step %d  |  %zu of %zu functions left  |  %zu ran since last step", cf.Step(), cf.Candidates(),
                            cf.Total(), ran.size());

    ImGui::BeginDisabled(busy);
    if (ImGui::Button(ICON_DELETE "  Remove what ran")) cf.RemoveRan();
    ImGui::SetItemTooltip("Drop every function that ran since the last step. Use while NOT doing the action.");
    ImGui::SameLine();
    if (ImGui::Button(ICON_PIN "  Keep what ran")) cf.KeepRan();
    ImGui::SetItemTooltip("Keep only the functions that ran since the last step. Use right after doing the action.");
    ImGui::SameLine();
    if (ImGui::Button(ICON_UNDO "  Reset")) cf.Reset();
    ImGui::SetItemTooltip("Every function of the module is a candidate again.");
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button(ICON_STOP "  Stop")) cf.Stop();
    ImGui::SetItemTooltip("Remove every breakpoint and put the code back as it was.");

    if (cf.Active() && !busy && cf.Candidates() > 0 && cf.Armed() < cf.Candidates())
        ImGui::TextDisabled("%zu function starts could not be patched (read-only or already an int3).", cf.Candidates() - cf.Armed());

    const size_t kMaxList = 2000;
    if (cf.Active() && cf.Candidates() > kMaxList)
    {
        ImGui::Spacing();
        ImGui::TextDisabled("The list shows up once fewer than %zu functions are left.", kMaxList);
    }
    else if (cf.Active())
    {
        const auto& list = cf.CandidateList();
        const ImGuiTableFlags tf = ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_BordersInnerV;
        if (ImGui::BeginTable("##cf", 2, tf))
        {
            ImGui::TableSetupScrollFreeze(0, 1);
            ImGui::TableSetupColumn("Function", ImGuiTableColumnFlags_WidthStretch);
            ImGui::TableSetupColumn("Ran", ImGuiTableColumnFlags_WidthFixed, Px(50));
            ImGui::TableHeadersRow();
            ImGuiListClipper clip;
            clip.Begin((int)list.size());
            while (clip.Step())
                for (int r = clip.DisplayStart; r < clip.DisplayEnd; r++)
                {
                    const uint64_t a = list[r];
                    ImGui::TableNextRow();
                    ImGui::TableNextColumn();
                    ImGui::PushID(r);
                    ImGui::Selectable(m_proc.Symbolize(a).c_str(), false,
                                      ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowDoubleClick);
                    if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(0)) ShowDisasm(a);
                    if (ImGui::BeginPopupContextItem("##cfctx"))
                    {
                        DrawCodeTools(a, nullptr, a);
                        ImGui::EndPopup();
                    }
                    ImGui::TableNextColumn();
                    if (std::binary_search(ran.begin(), ran.end(), a)) ImGui::TextUnformatted(ICON_FLASH);
                    ImGui::PopID();
                }
            ImGui::EndTable();
        }
    }
    ImGui::End();
}
