// Value Graph window: samples addresses over time and plots them (one shared Y axis, crosshair).
#include "app/app.h"

#include <windows.h>
#include "app/app_ui.h"
#include "ui/ui.h"
#include "imgui_internal.h"

#include <algorithm>
#include <cfloat>
#include <cmath>

namespace
{
// Categorical series colours, fixed order (validated for the dark surface: lightness band, chroma,
// CVD and normal-vision separation, 3:1 contrast). A series keeps its slot for its whole life.
const ImU32 kSeries[8] = { IM_COL32(0x39, 0x87, 0xE5, 255), IM_COL32(0xD9, 0x59, 0x26, 255), IM_COL32(0x19, 0x9E, 0x70, 255),
                           IM_COL32(0xC9, 0x85, 0x00, 255), IM_COL32(0xD5, 0x51, 0x81, 255), IM_COL32(0x0C, 0xA3, 0x0C, 255),
                           IM_COL32(0x90, 0x85, 0xE9, 255), IM_COL32(0xE6, 0x67, 0x67, 255) };
constexpr size_t kMaxSeries = 8;
constexpr float kKeepSeconds = 300.0f;

std::string FmtNum(double v)
{
    char b[48];
    if (v == std::floor(v) && std::fabs(v) < 1e15) snprintf(b, sizeof(b), "%.0f", v);
    else snprintf(b, sizeof(b), "%.4g", v);
    return b;
}
} // namespace

void App::OpenGraph(uint64_t address, ValueType type)
{
    m_showGraph = true;
    ImGui::SetWindowFocus(kWinGraph);
    if (!address) return;
    if (!IsNumeric(type)) type = ValueType::Int32;
    for (auto& g : m_graphs)
        if (g.address == address && g.type == type) return;
    if (m_graphs.size() >= kMaxSeries)
    {
        Log("Value graph holds up to 8 values; remove one first.");
        return;
    }
    GraphSeries g;
    g.address = address;
    g.type = type;
    g.label = m_proc.Symbolize(address);
    // A free colour slot: the first one no current series uses.
    for (int c = 0; c < (int)kMaxSeries; c++)
    {
        bool used = false;
        for (auto& o : m_graphs) used |= o.color == c;
        if (!used) { g.color = c; break; }
    }
    m_graphs.push_back(g);
}

// Seconds on a steady clock. Not ImGui::GetTime(): that only advances while frames are drawn, and
// the graph keeps sampling while x90 is minimized or behind a fullscreen game.
static double GraphNow()
{
    static LARGE_INTEGER freq{}, start{};
    if (!freq.QuadPart) { QueryPerformanceFrequency(&freq); QueryPerformanceCounter(&start); }
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return (double)(t.QuadPart - start.QuadPart) / (double)freq.QuadPart;
}

void App::SampleGraphs()
{
    if (m_graphs.empty() || m_graphPaused || !m_proc.IsOpen()) return;
    const double now = GraphNow();
    if (now - m_graphLastSample < 1.0 / m_graphRate) return;
    m_graphLastSample = now;
    for (auto& g : m_graphs)
    {
        uint8_t buf[8] = {};
        size_t sz = ValueTypeSize(g.type);
        if (!sz || !m_proc.ReadExact(g.address, buf, sz)) continue;
        g.t.push_back((float)now);
        g.v.push_back((float)NumericAsDouble(g.type, buf));
        // Drop samples older than the longest window.
        size_t drop = 0;
        while (drop < g.t.size() && g.t[drop] < now - kKeepSeconds) drop++;
        if (drop > 512)
        {
            g.t.erase(g.t.begin(), g.t.begin() + drop);
            g.v.erase(g.v.begin(), g.v.begin() + drop);
        }
    }
}

void App::DrawGraph()
{
    Glass::PrepareWindow(kWinGraph);
    ImGui::SetNextWindowSize(ImVec2(Px(720), Px(420)), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin(kWinGraph, &m_showGraph)) { ImGui::End(); return; }

    // --- Controls (one row) ---
    if (ImGui::Button(m_graphPaused ? ICON_PLAY "  Resume" : ICON_PAUSE "  Pause")) m_graphPaused = !m_graphPaused;
    ImGui::SameLine();
    ImGui::SetNextItemWidth(Px(150));
    ImGui::SliderFloat("##win", &m_graphWindow, 2.0f, kKeepSeconds, "last %.0f s", ImGuiSliderFlags_Logarithmic);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(Px(130));
    ImGui::SliderFloat("##rate", &m_graphRate, 5.0f, 240.0f, "%.0f samples/s", ImGuiSliderFlags_Logarithmic);
    ImGui::SameLine();
    if (ImGui::Button(ICON_DELETE "  Clear samples"))
        for (auto& g : m_graphs) { g.t.clear(); g.v.clear(); }
    ImGui::SameLine();
    ImGui::SetNextItemWidth(Px(170));
    ImGui::InputTextWithHint("##gaddr", "address to add", m_graphAddr, sizeof(m_graphAddr));
    ImGui::SameLine();
    ImGui::SetNextItemWidth(Px(80));
    if (ImGui::BeginCombo("##gtype", ValueTypeName(m_graphType)))
    {
        for (int t = 0; t < (int)ValueType::Count; t++)
            if (IsNumeric((ValueType)t) && ImGui::Selectable(ValueTypeName((ValueType)t), m_graphType == (ValueType)t))
                m_graphType = (ValueType)t;
        ImGui::EndCombo();
    }
    ImGui::SameLine();
    uint64_t ga = 0;
    bool haveAddr = m_proc.IsOpen() && EvaluateAddress(m_proc, m_graphAddr, ga);
    ImGui::BeginDisabled(!haveAddr || m_graphs.size() >= kMaxSeries);
    if (ImGui::Button(ICON_ADD "  Add")) OpenGraph(ga, m_graphType);
    ImGui::EndDisabled();

    if (m_graphs.empty())
    {
        Glass::EmptyState(ICON_PULSE, "Nothing plotted",
                          "Right-click a value in the Address List, Scan Results, Memory View or a structure and\n"
                          "choose Graph this value - or type an address above. Up to 8 values share one axis.", nullptr);
        ImGui::End();
        return;
    }

    // --- Legend: identity never by colour alone (swatch + name + live numbers) ---
    const double now = GraphNow();
    const float tEnd = m_graphPaused && !m_graphs[0].t.empty() ? m_graphs[0].t.back() : (float)now;
    const float tStart = tEnd - m_graphWindow;
    double lo = DBL_MAX, hi = -DBL_MAX;
    for (auto& g : m_graphs)
    {
        if (!g.visible) continue;
        for (size_t i = 0; i < g.t.size(); i++)
            if (g.t[i] >= tStart) { lo = std::min(lo, (double)g.v[i]); hi = std::max(hi, (double)g.v[i]); }
    }
    if (lo > hi) { lo = 0; hi = 1; }
    if (hi - lo < 1e-9) { lo -= 1; hi += 1; }
    const double pad = (hi - lo) * 0.08;
    lo -= pad;
    hi += pad;

    int removeAt = -1;
    if (ImGui::BeginTable("##legend", 6, ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_RowBg))
    {
        for (size_t i = 0; i < m_graphs.size(); i++)
        {
            GraphSeries& g = m_graphs[i];
            ImGui::PushID((int)i);
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::Checkbox("##vis", &g.visible);
            ImGui::SameLine();
            ImVec2 p = ImGui::GetCursorScreenPos();
            const float h = ImGui::GetTextLineHeight();
            ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(p.x, p.y + h * 0.42f), ImVec2(p.x + h * 1.2f, p.y + h * 0.42f + 3),
                                                      kSeries[g.color], 1.5f);
            ImGui::Dummy(ImVec2(h * 1.2f, h));
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(g.label.c_str());
            ImGui::TableNextColumn();
            ImGui::TextDisabled("%s", ValueTypeName(g.type));
            double mn = DBL_MAX, mx = -DBL_MAX;
            for (size_t k = 0; k < g.t.size(); k++)
                if (g.t[k] >= tStart) { mn = std::min(mn, (double)g.v[k]); mx = std::max(mx, (double)g.v[k]); }
            ImGui::TableNextColumn();
            if (m_mono) ImGui::PushFont(m_mono);
            ImGui::Text("now %s", g.v.empty() ? "-" : FmtNum(g.v.back()).c_str());
            ImGui::TableNextColumn();
            if (mn <= mx) ImGui::TextDisabled("min %s  max %s", FmtNum(mn).c_str(), FmtNum(mx).c_str());
            if (m_mono) ImGui::PopFont();
            ImGui::TableNextColumn();
            if (ImGui::SmallButton(ICON_DELETE "##rm")) removeAt = (int)i;
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    if (removeAt >= 0) m_graphs.erase(m_graphs.begin() + removeAt);

    // --- Plot ---
    ImVec2 avail = ImGui::GetContentRegionAvail();
    if (avail.y < Px(80)) avail.y = Px(80);
    ImVec2 p0 = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton("##plot", avail);
    const bool hovered = ImGui::IsItemHovered();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float axisW = Px(64), axisH = ImGui::GetTextLineHeight() + Px(6);
    const ImVec2 a(p0.x + axisW, p0.y + Px(4)), b(p0.x + avail.x - Px(8), p0.y + avail.y - axisH);
    const ImU32 grid = ImGui::GetColorU32(ImGuiCol_Text, 0.07f), axisText = ImGui::GetColorU32(ImGuiCol_TextDisabled);
    auto X = [&](float t) { return a.x + (t - tStart) / (tEnd - tStart) * (b.x - a.x); };
    auto Y = [&](double v) { return (float)(b.y - (v - lo) / (hi - lo) * (b.y - a.y)); };

    // Recessive grid + axis labels.
    for (int k = 0; k <= 4; k++)
    {
        double v = lo + (hi - lo) * k / 4.0;
        float y = Y(v);
        dl->AddLine(ImVec2(a.x, y), ImVec2(b.x, y), grid);
        std::string s = FmtNum(v);
        ImVec2 ts = ImGui::CalcTextSize(s.c_str());
        dl->AddText(ImVec2(a.x - ts.x - Px(6), y - ts.y * 0.5f), axisText, s.c_str());
    }
    for (int k = 0; k <= 4; k++)
    {
        float t = tStart + (tEnd - tStart) * k / 4.0f;
        char s[32];
        snprintf(s, sizeof(s), k == 4 ? (m_graphPaused ? "paused" : "now") : "-%.0fs", tEnd - t);
        ImVec2 ts = ImGui::CalcTextSize(s);
        float x = X(t);
        dl->AddText(ImVec2(std::clamp(x - ts.x * 0.5f, a.x, b.x - ts.x), b.y + Px(4)), axisText, s);
    }

    dl->PushClipRect(a, b, true);
    std::vector<ImVec2> pts;
    for (auto& g : m_graphs)
    {
        if (!g.visible || g.t.empty()) continue;
        pts.clear();
        size_t first = std::lower_bound(g.t.begin(), g.t.end(), tStart) - g.t.begin();
        if (first > 0) first--;
        // Thin dense series to about one point per pixel.
        size_t count = g.t.size() - first;
        size_t stride = std::max<size_t>(1, count / (size_t)std::max(1.0f, b.x - a.x));
        for (size_t k = first; k < g.t.size(); k += stride) pts.push_back(ImVec2(X(g.t[k]), Y(g.v[k])));
        pts.push_back(ImVec2(X(g.t.back()), Y(g.v.back())));
        if (pts.size() >= 2) dl->AddPolyline(pts.data(), (int)pts.size(), kSeries[g.color], ImDrawFlags_None, 2.0f);
        // Latest value: a dot with a surface ring so overlapping ends stay legible.
        ImVec2 e = pts.back();
        dl->AddCircleFilled(e, 4.5f, ImGui::GetColorU32(ImGuiCol_WindowBg));
        dl->AddCircleFilled(e, 3.0f, kSeries[g.color]);
    }
    dl->PopClipRect();

    // Crosshair + tooltip with every visible series at that moment.
    if (hovered)
    {
        ImVec2 m = ImGui::GetIO().MousePos;
        if (m.x >= a.x && m.x <= b.x)
        {
            float t = tStart + (m.x - a.x) / (b.x - a.x) * (tEnd - tStart);
            dl->AddLine(ImVec2(m.x, a.y), ImVec2(m.x, b.y), ImGui::GetColorU32(ImGuiCol_Text, 0.35f));
            ImGui::BeginTooltip();
            ImGui::TextDisabled("%.2f s ago", tEnd - t);
            for (auto& g : m_graphs)
            {
                if (!g.visible || g.t.empty()) continue;
                size_t k = std::lower_bound(g.t.begin(), g.t.end(), t) - g.t.begin();
                if (k >= g.t.size()) k = g.t.size() - 1;
                ImVec2 p = ImGui::GetCursorScreenPos();
                const float h = ImGui::GetTextLineHeight();
                ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(p.x, p.y + h * 0.42f), ImVec2(p.x + h, p.y + h * 0.42f + 3), kSeries[g.color], 1.5f);
                ImGui::Dummy(ImVec2(h, h));
                ImGui::SameLine();
                ImGui::Text("%s  %s", g.label.c_str(), FmtNum(g.v[k]).c_str());
                dl->AddCircleFilled(ImVec2(X(g.t[k]), Y(g.v[k])), 4.0f, kSeries[g.color]);
            }
            ImGui::EndTooltip();
        }
    }
    ImGui::End();
}
