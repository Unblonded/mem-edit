// Structures window: the UI over structs.h (layout guessing, RTTI names, export).
#include "app/app.h"
#include "core/paths.h"
#include "app/app_ui.h"
#include "ui/ui.h"
#include "imgui_internal.h"
#include "misc/cpp/imgui_stdlib.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <unordered_map>
#include <utility>

namespace
{
const std::wstring& StructFile()
{
    static const std::wstring path = DataPath(L"structs.txt", L"x90_structs.txt");
    return path;
}

std::string OffKey(const std::string& path, uint32_t off)
{
    char b[16];
    snprintf(b, sizeof(b), "%X", off);
    return path.empty() ? std::string(b) : path + "/" + b;
}

uint32_t Span(const std::vector<StructField>& f, bool is64)
{
    return f.empty() ? 0 : f.back().offset + FieldSize(f.back().kind, f.back().len, is64);
}

// Value type + hex flag used to parse an edited value for a field.
ValueType EditType(FieldKind k, bool is64, bool& hex)
{
    hex = false;
    switch (k)
    {
    case FieldKind::Hex8: hex = true; return ValueType::UInt8;
    case FieldKind::Hex16: hex = true; return ValueType::UInt16;
    case FieldKind::Hex32: hex = true; return ValueType::UInt32;
    case FieldKind::Hex64: hex = true; return ValueType::UInt64;
    case FieldKind::Int8: return ValueType::Int8;
    case FieldKind::UInt8: return ValueType::UInt8;
    case FieldKind::Int16: return ValueType::Int16;
    case FieldKind::UInt16: return ValueType::UInt16;
    case FieldKind::Int32: return ValueType::Int32;
    case FieldKind::UInt32: return ValueType::UInt32;
    case FieldKind::Int64: return ValueType::Int64;
    case FieldKind::UInt64: return ValueType::UInt64;
    case FieldKind::Float: return ValueType::Float;
    case FieldKind::Double: return ValueType::Double;
    case FieldKind::Pointer: hex = true; return is64 ? ValueType::UInt64 : ValueType::UInt32;
    case FieldKind::Ascii: return ValueType::String;
    case FieldKind::Utf16: return ValueType::WString;
    default: return ValueType::UInt8;
    }
}

// The address-list type closest to a field, for "Add to address list".
ValueType WatchType(FieldKind k, bool is64)
{
    bool hex;
    return EditType(k, is64, hex);
}

// Keys that set a hovered row's type, and how the Type menu groups the kinds.
struct KindKey
{
    FieldKind kind;
    ImGuiKey key;
    const char* label;
};
const KindKey kKindKeys[] = {
    { FieldKind::Hex8, ImGuiKey_1, "1" },      { FieldKind::Hex16, ImGuiKey_2, "2" },   { FieldKind::Hex32, ImGuiKey_4, "4" },
    { FieldKind::Hex64, ImGuiKey_8, "8" },     { FieldKind::Int32, ImGuiKey_I, "I" },   { FieldKind::UInt32, ImGuiKey_U, "U" },
    { FieldKind::Int64, ImGuiKey_Q, "Q" },     { FieldKind::Float, ImGuiKey_F, "F" },   { FieldKind::Double, ImGuiKey_D, "D" },
    { FieldKind::Pointer, ImGuiKey_P, "P" },   { FieldKind::Ascii, ImGuiKey_S, "S" },   { FieldKind::Utf16, ImGuiKey_W, "W" },
};
const char* KindShortcut(FieldKind k)
{
    for (const KindKey& kk : kKindKeys)
        if (kk.kind == k) return kk.label;
    return nullptr;
}
struct KindGroup
{
    const char* title;
    FieldKind kinds[4];
    int n;
};
const KindGroup kKindGroups[] = {
    { "Hex", { FieldKind::Hex8, FieldKind::Hex16, FieldKind::Hex32, FieldKind::Hex64 }, 4 },
    { "Signed", { FieldKind::Int8, FieldKind::Int16, FieldKind::Int32, FieldKind::Int64 }, 4 },
    { "Unsigned", { FieldKind::UInt8, FieldKind::UInt16, FieldKind::UInt32, FieldKind::UInt64 }, 4 },
    { "Real", { FieldKind::Float, FieldKind::Double }, 2 },
    { "Other", { FieldKind::Pointer, FieldKind::Ascii, FieldKind::Utf16 }, 3 },
};

bool IsIntKind(FieldKind k)
{
    return k >= FieldKind::Int8 && k <= FieldKind::UInt64;
}

// What a pointer points at, in a few characters: a string, another pointer, or its first value.
std::string PointeePreview(const Process& proc, uint64_t v)
{
    static std::unordered_map<uint64_t, std::string> cache;
    static double at = 0;
    const double now = ImGui::GetTime();
    if (now - at > 0.5) { cache.clear(); at = now; }
    if (auto it = cache.find(v); it != cache.end()) return it->second;

    uint8_t b[32] = {};
    std::string out;
    if (proc.Read(v, b, sizeof(b)) == sizeof(b))
    {
        uint32_t n = 0;
        while (n < 24 && b[n] >= 0x20 && b[n] < 0x7F) n++;
        uint32_t w = 0;
        while (w < 12 && b[w * 2] >= 0x20 && b[w * 2] < 0x7F && b[w * 2 + 1] == 0) w++;
        if (n >= 3 && (n == 24 || b[n] == 0)) out = "\"" + std::string((const char*)b, n) + (n == 24 ? "...\"" : "\"");
        else if (w >= 3)
        {
            std::string s;
            for (uint32_t i = 0; i < w; i++) s += (char)b[i * 2];
            out = "L\"" + s + (w == 12 ? "...\"" : "\"");
        }
        else
        {
            int32_t i;
            float f;
            memcpy(&i, b, 4);
            memcpy(&f, b, 4);
            char t[48];
            if (i > -1000000 && i < 1000000) snprintf(t, sizeof(t), "%d", i);
            else if (std::isfinite(f) && std::fabs(f) > 1e-4f && std::fabs(f) < 1e7f) snprintf(t, sizeof(t), "%gf", f);
            else
            {
                uint64_t q = 0;
                memcpy(&q, b, proc.Is64() ? 8 : 4);
                snprintf(t, sizeof(t), "%llX", (unsigned long long)q);
            }
            out = t;
        }
    }
    cache[v] = out;
    return out;
}

// Small disclosure triangle; returns true when clicked.
bool Disclosure(bool open)
{
    const float h = ImGui::GetTextLineHeight();
    ImVec2 p = ImGui::GetCursorScreenPos();
    bool clicked = ImGui::InvisibleButton("##disc", ImVec2(h, h));
    ImU32 col = ImGui::GetColorU32(ImGui::IsItemHovered() ? ImGuiCol_Text : ImGuiCol_TextDisabled);
    ImGui::RenderArrow(ImGui::GetWindowDrawList(), ImVec2(p.x + h * 0.15f, p.y + h * 0.1f), col,
                       open ? ImGuiDir_Down : ImGuiDir_Right, 0.7f);
    return clicked;
}
} // namespace

void App::LoadStructsOnce()
{
    if (m_structsLoaded) return;
    m_structs = LoadStructs(StructFile().c_str());
    for (auto& s : m_structs) m_structNextId = std::max(m_structNextId, s.id + 1);
    m_structsLoaded = true;
}

void App::OpenStructure(uint64_t address)
{
    if (m_structDrawing) { m_structOpenQueue.push_back({ address, false }); return; }
    LoadStructsOnce(); // loading later would replace the tab made here
    m_showStructs = true;
    // Reuse an empty tab, otherwise open a new one.
    StructDef* target = nullptr;
    for (auto& s : m_structs)
        if (s.instances.size() == 1 && s.instances[0].empty() && s.fields.empty()) { target = &s; break; }
    if (!target)
    {
        m_structs.push_back(StructDef{});
        target = &m_structs.back();
        target->id = m_structNextId++;
        target->name = "Struct" + std::to_string(target->id);
    }
    target->instances = { AddrText(address) };
    target->groups = { 0 };
    target->fields.clear();
    target->expanded.clear();
    target->guessed = false;
    m_structFocus = target->id;
    ImGui::SetWindowFocus(kWinStruct);
    m_structSaveAt = ImGui::GetTime() + 1.0;
}

void App::StructFlushSave()
{
    if (m_structSaveAt == 0 || !m_structsLoaded) return;
    SaveStructs(m_structs, StructFile().c_str());
    m_structSaveAt = 0;
}

void App::NewStructTab(uint64_t address)
{
    if (m_structDrawing) { m_structOpenQueue.push_back({ address, true }); return; }
    LoadStructsOnce();
    m_structs.push_back(StructDef{});
    StructDef& d = m_structs.back();
    d.id = m_structNextId++;
    d.name = "Struct" + std::to_string(d.id);
    d.instances = { AddrText(address) };
    d.groups = { 0 };
    m_structFocus = d.id;
    m_structSaveAt = ImGui::GetTime() + 1.0;
}

void App::StructRows(StructDef& s, std::vector<StructField>& fields, const std::vector<uint64_t>& bases, int depth,
                     const std::string& path)
{
    const bool is64 = m_proc.Is64();
    const uint32_t span = Span(fields, is64);
    const size_t n = bases.size();
    std::vector<std::vector<uint8_t>> mem(n, std::vector<uint8_t>(span));
    std::vector<char> ok(n, 0);
    for (size_t i = 0; i < n; i++)
        ok[i] = bases[i] && span && m_proc.Read(bases[i], mem[i].data(), span) == span;

    // Change tracking (top level): remember when each byte last changed, to flash the value.
    const float now = (float)ImGui::GetTime();
    if (depth == 0)
    {
        s.last.resize(n);
        s.changedAt.resize(n);
        for (size_t i = 0; i < n; i++)
        {
            if (!ok[i]) continue;
            if (s.last[i].size() == span)
            {
                for (uint32_t b = 0; b < span; b++)
                    if (s.last[i][b] != mem[i][b]) s.changedAt[i][b] = now;
            }
            else s.changedAt[i].assign(span, -100.0f);
            s.last[i] = mem[i];
        }
    }

    s.groups.resize(s.instances.size(), 0);
    const bool haveB = std::any_of(s.groups.begin(), s.groups.end(), [](uint8_t g) { return g != 0; });
    if (depth == 0) s.differCount = s.splitCount = 0;
    for (size_t fi = 0; fi < fields.size(); fi++)
    {
        StructField& f = fields[fi];
        const uint32_t fs = FieldSize(f.kind, f.len, is64);
        const std::string key = OffKey(path, f.offset);
        const bool isPtr = f.kind == FieldKind::Pointer;
        const bool open = isPtr && s.expanded.count(key);

        // Compare the instances: list only what the filter asks for.
        FieldCompare cmp;
        if (n > 1)
        {
            std::vector<const uint8_t*> vals(n);
            for (size_t i = 0; i < n; i++) vals[i] = ok[i] && f.offset + fs <= span ? mem[i].data() + f.offset : nullptr;
            cmp = CompareField(vals, s.groups, fs);
            if (depth == 0)
            {
                s.differCount += !cmp.allSame;
                s.splitCount += cmp.splitsGroups;
            }
            if (!FieldShown(s.filter, cmp)) continue;
        }

        ImGui::TableNextRow();
        ImGui::PushID(key.c_str());
        ImGui::TableNextColumn();
        ImGui::Selectable("##row", false,
                          ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowOverlap |
                              ImGuiSelectableFlags_AllowDoubleClick);
        const int col = ImGui::TableGetHoveredColumn();
        const int inst = col >= 3 ? std::min<int>(col - 3, (int)n - 1) : 0;
        // A key over a row sets its type (1 2 4 8 hex, I int, F float, P pointer, S text, ...).
        if (ImGui::IsItemHovered() && !ImGui::GetIO().WantTextInput && !ImGui::GetIO().KeyCtrl &&
            !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId))
            for (const KindKey& kk : kKindKeys)
                if (ImGui::IsKeyPressed(kk.key, false) && kk.kind != f.kind) m_structPending = { s.id, path, f.offset, kk.kind, true };
        if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
        {
            if (col == 2)
            {
                m_structEdit = { s.id, path, f.offset, 0, 2 };
                snprintf(m_structBuf, sizeof(m_structBuf), "%s", f.name.c_str());
                m_structOpenEdit = true;
            }
            else if (col >= 3 && ok[inst])
            {
                m_structEdit = { s.id, path, f.offset, inst, 1 };
                std::string v = FormatField(m_proc, f, mem[inst].data() + f.offset, is64);
                if (f.kind == FieldKind::Ascii || f.kind == FieldKind::Utf16)
                    v = v.substr(v.find('"') + 1, v.size() - v.find('"') - 2);
                if (isPtr) v = v == "null" ? "0" : v.substr(0, v.find(' '));
                snprintf(m_structBuf, sizeof(m_structBuf), "%s", v.c_str());
                m_structOpenEdit = true;
            }
        }
        if (ImGui::BeginPopupContextItem("##sctx"))
        {
            const uint64_t a = bases[inst] ? bases[inst] + f.offset : 0;
            if (ImGui::BeginMenu("Type"))
            {
                for (const KindGroup& g : kKindGroups)
                {
                    ImGui::SeparatorText(g.title);
                    for (int k = 0; k < g.n; k++)
                        if (ImGui::MenuItem(FieldKindName(g.kinds[k]), KindShortcut(g.kinds[k]), f.kind == g.kinds[k]))
                            m_structPending = { s.id, path, f.offset, g.kinds[k], true };
                }
                ImGui::EndMenu();
            }
            if (ImGui::MenuItem(ICON_EDIT "  Rename...", "double-click"))
            {
                m_structEdit = { s.id, path, f.offset, 0, 2 };
                snprintf(m_structBuf, sizeof(m_structBuf), "%s", f.name.c_str());
                m_structOpenEdit = true;
            }
            ImGui::Separator();
            if (n > 1) ImGui::TextDisabled("Instance #%d", inst + 1);
            ImGui::BeginDisabled(!a);
            if (ImGui::MenuItem(ICON_ADD "  Add to address list")) AddWatch(a, WatchType(f.kind, is64), (int)fs);
            DrawAddressTools(a, WatchType(f.kind, is64), (int)fs);
            if (ImGui::MenuItem(ICON_COPY "  Copy address")) ImGui::SetClipboardText(AddrText(a).c_str());
            ImGui::EndDisabled();
            char offText[32];
            snprintf(offText, sizeof(offText), "0x%X", f.offset);
            if (ImGui::MenuItem(ICON_COPY "  Copy offset")) ImGui::SetClipboardText(offText);
            if (isPtr && ok[inst])
            {
                uint64_t target = 0;
                memcpy(&target, mem[inst].data() + f.offset, is64 ? 8 : 4);
                ImGui::Separator();
                if (ImGui::MenuItem(ICON_LAYERS "  Dissect target in a new tab", nullptr, false, target != 0))
                    NewStructTab(target);
            }
            ImGui::EndPopup();
        }

        // Offset column: indent + disclosure for pointers.
        ImGui::SameLine(0, 0);
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + depth * Px(14));
        if (isPtr)
        {
            if (Disclosure(open)) m_structToggle = { s.id, key, path, f.offset };
        }
        else ImGui::Dummy(ImVec2(ImGui::GetTextLineHeight(), ImGui::GetTextLineHeight()));
        ImGui::SameLine(0, Px(2));
        if (m_mono) ImGui::PushFont(m_mono);
        ImGui::TextDisabled("%04X", f.offset);
        if (m_mono) ImGui::PopFont();

        ImGui::TableNextColumn();
        ImGui::TextColored(f.user ? kColAccent : ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled), "%s", FieldKindName(f.kind));
        if (f.kind == FieldKind::Ascii || f.kind == FieldKind::Utf16)
        {
            ImGui::SameLine(0, 0);
            ImGui::TextDisabled("[%u]", f.len);
        }

        ImGui::TableNextColumn();
        if (f.name.empty()) ImGui::TextDisabled("field_%03X", f.offset);
        else ImGui::TextUnformatted(f.name.c_str());

        if (m_mono) ImGui::PushFont(m_mono);
        for (size_t i = 0; i < n; i++)
        {
            ImGui::TableNextColumn();
            if (!ok[i]) { ImGui::TextDisabled("??"); continue; }
            const uint8_t* p = mem[i].data() + f.offset;
            std::string text = FormatField(m_proc, f, p, is64);
            if (s.hexInts && IsIntKind(f.kind))
            {
                uint64_t v = 0;
                memcpy(&v, p, fs);
                char hb[24];
                snprintf(hb, sizeof(hb), "0x%llX", (unsigned long long)v);
                text = hb;
            }
            ImVec4 colr = ImGui::GetStyleColorVec4(ImGuiCol_Text);
            if (haveB && cmp.splitsGroups) colr = kColAccent; // tells group A from group B
            else if (n > 1 && i > 0 && ok[0] && memcmp(p, mem[0].data() + f.offset, fs) != 0) colr = kColOk;
            if (depth == 0 && i < s.changedAt.size() && s.changedAt[i].size() >= f.offset + fs)
            {
                float t = -100.0f;
                for (uint32_t b = 0; b < fs; b++) t = std::max(t, s.changedAt[i][f.offset + b]);
                float age = now - t;
                if (age < 1.5f)
                {
                    float k = 1.0f - age / 1.5f;
                    colr = ImLerp(colr, kColChanged, k);
                }
            }
            if (isPtr)
            {
                uint64_t v = 0;
                memcpy(&v, p, is64 ? 8 : 4);
                std::string cls = v ? CachedRtti(v) : std::string();
                if (!cls.empty()) text += "  -> " + cls;
                else if (v)
                {
                    const std::string pv = PointeePreview(m_proc, v);
                    if (!pv.empty()) text += "  -> " + pv;
                }
            }
            ImGui::TextColored(colr, "%s", text.c_str());
        }
        if (m_mono) ImGui::PopFont();
        ImGui::PopID();

        if (open && depth < 8)
        {
            std::vector<uint64_t> child(n, 0);
            for (size_t i = 0; i < n; i++)
                if (ok[i]) memcpy(&child[i], mem[i].data() + f.offset, is64 ? 8 : 4);
            StructRows(s, s.expanded[key], child, depth + 1, key);
        }
    }
}

std::string App::CachedRtti(uint64_t obj)
{
    const double now = ImGui::GetTime();
    if (now - m_rttiCacheTime > 1.0) { m_rttiCache.clear(); m_rttiCacheTime = now; }
    auto it = m_rttiCache.find(obj);
    if (it != m_rttiCache.end()) return it->second;
    std::string n = RttiClassName(m_proc, obj);
    m_rttiCache[obj] = n;
    return n;
}

void App::DrawStructures()
{
    LoadStructsOnce();

    if (!Glass::BeginPanel(kWinStruct, &m_showStructs, ImVec2(Px(760), Px(560)))) return;

    if (EndIfNoProcess(ICON_LAYERS, "Attach to a process, then right-click any address and choose Dissect structure here.")) return;
    const bool is64 = m_proc.Is64();

    if (ImGui::BeginTabBar("##structs", ImGuiTabBarFlags_Reorderable | ImGuiTabBarFlags_FittingPolicyScroll |
                                            ImGuiTabBarFlags_TabListPopupButton | ImGuiTabBarFlags_AutoSelectNewTabs))
    {
        if (ImGui::TabItemButton("+", ImGuiTabItemFlags_Trailing | ImGuiTabItemFlags_NoTooltip))
        {
            m_structs.push_back(StructDef{});
            m_structs.back().id = m_structNextId++;
            m_structs.back().name = "Struct" + std::to_string(m_structs.back().id);
            m_structFocus = m_structs.back().id;
        }
        ImGui::SetItemTooltip("New structure");

        m_structDrawing = true;
        for (size_t si = 0; si < m_structs.size(); si++)
        {
            StructDef& s = m_structs[si];
            bool keep = true;
            std::string label = s.name + "###st" + std::to_string(s.id);
            ImGuiTabItemFlags tf = m_structFocus == s.id ? ImGuiTabItemFlags_SetSelected : 0;
            if (ImGui::BeginTabItem(label.c_str(), &keep, tf))
            {
                ImGui::PushID(s.id);
                // Resolve instance addresses.
                std::vector<uint64_t> bases(s.instances.size(), 0);
                for (size_t i = 0; i < s.instances.size(); i++)
                    if (!s.instances[i].empty()) EvaluateAddress(m_proc, s.instances[i], bases[i]);

                // --- Header: name, size, actions ---
                ImGui::AlignTextToFramePadding();
                ImGui::TextUnformatted("Name");
                ImGui::SameLine();
                ImGui::SetNextItemWidth(Px(160));
                if (ImGui::InputText("##name", &s.name)) m_structSaveAt = ImGui::GetTime() + 1.0;
                ImGui::SameLine();
                ImGui::TextUnformatted("Size");
                ImGui::SameLine();
                ImGui::SetNextItemWidth(Px(110));
                uint32_t size = s.size, step = 0x40;
                if (ImGui::InputScalar("##size", ImGuiDataType_U32, &size, &step, &step, "%X", ImGuiInputTextFlags_CharsHexadecimal))
                {
                    s.size = std::clamp<uint32_t>(size, 4, 0x4000);
                    s.guessed = false;
                    m_structSaveAt = ImGui::GetTime() + 1.0;
                }
                ImGui::SameLine();
                if (ImGui::Button(ICON_REFRESH "  Re-guess")) s.guessed = false;
                ImGui::SetItemTooltip("Guess the types again from the current memory (fields you typed by hand stay).");
                ImGui::SameLine();
                if (ImGui::Button(ICON_COPY "  Copy as C struct")) ImGui::SetClipboardText(ExportStruct(s, is64).c_str());
                ImGui::SameLine();
                if (ImGui::Button(ICON_CODE "  Send to Scripts"))
                {
                    CppLoadSource();
                    std::string code = ExportStruct(s, is64);
                    // Replace an earlier export of the same struct, otherwise insert after the using line.
                    const std::string head = "#pragma pack(push, 1)\nstruct " + code.substr(code.find("struct ") + 7, code.find(" {") - code.find("struct ") - 7) + " {";
                    size_t at = m_cppSource.find(head);
                    if (at != std::string::npos)
                    {
                        size_t end = m_cppSource.find("layout\");\n", at);
                        if (end != std::string::npos) m_cppSource.replace(at, end + 10 - at, code);
                    }
                    else
                    {
                        size_t ins = m_cppSource.find("using namespace memhook;\n");
                        ins = ins == std::string::npos ? 0 : ins + 25;
                        m_cppSource.insert(ins, "\n" + code);
                    }
                    m_cppSaveAt = ImGui::GetTime() + 0.5;
                    OpenWindow(m_showCppHook, kWinCppHook);
                    Log("Sent struct " + s.name + " to Scripts");
                }

                // --- Instances ---
                for (size_t i = 0; i < s.instances.size(); i++)
                {
                    ImGui::PushID((int)i);
                    ImGui::AlignTextToFramePadding();
                    ImGui::TextDisabled("#%d", (int)i + 1);
                    ImGui::SameLine();
                    ImGui::SetNextItemWidth(Px(220));
                    if (ImGui::InputTextWithHint("##addr", "address, e.g. game.exe+1F0 or [[game.exe+10]+8]", &s.instances[i]))
                        m_structSaveAt = ImGui::GetTime() + 1.0;
                    ImGui::SameLine();
                    if (s.instances[i].empty()) ImGui::TextDisabled("enter an address");
                    else if (!bases[i]) ImGui::TextColored(kColErr, "not a valid address");
                    else
                    {
                        std::string cls = CachedRtti(bases[i]);
                        if (m_mono) ImGui::PushFont(m_mono);
                        ImGui::TextUnformatted(AddrText(bases[i]).c_str());
                        if (m_mono) ImGui::PopFont();
                        if (!cls.empty())
                        {
                            ImGui::SameLine();
                            ImGui::TextColored(kColOk, "class %s", cls.c_str());
                            // Name a fresh struct after its class.
                            if (i == 0 && s.name == "Struct" + std::to_string(s.id)) { s.name = cls; m_structSaveAt = ImGui::GetTime() + 1.0; }
                        }
                    }
                    if (s.instances.size() > 1)
                    {
                        s.groups.resize(s.instances.size(), 0);
                        ImGui::SameLine();
                        if (ImGui::SmallButton(s.groups[i] ? "B##grp" : "A##grp")) s.groups[i] ^= 1, m_structSaveAt = ImGui::GetTime() + 1.0;
                        ImGui::SetItemTooltip("Compare group. Put e.g. your own player in A and enemies in B, then show\n"
                                              "fields that are the same within each group but differ between them.");
                    }
                    if (i > 0)
                    {
                        ImGui::SameLine();
                        if (ImGui::SmallButton(ICON_DELETE "##rm"))
                        {
                            s.instances.erase(s.instances.begin() + i);
                            if (i < s.groups.size()) s.groups.erase(s.groups.begin() + i);
                            s.last.clear();
                            s.changedAt.clear();
                            ImGui::PopID();
                            break;
                        }
                    }
                    ImGui::PopID();
                }
                if (s.instances.size() < kMaxStructInstances)
                {
                    if (ImGui::SmallButton(ICON_ADD "  Compare with another instance"))
                    {
                        s.instances.push_back("");
                        s.groups.resize(s.instances.size(), 0);
                        s.groups.back() = s.instances.size() > 2 ? s.groups[s.instances.size() - 2] : 1;
                        s.last.clear();
                        s.changedAt.clear();
                        m_structSaveAt = ImGui::GetTime() + 1.0;
                    }
                    ImGui::SameLine();
                }
                if (s.instances.size() > 1)
                {
                    static const char* const kFilters[] = { "All fields", "Fields that differ", "Same in each group, A != B",
                                                            "Fields that are the same" };
                    ImGui::SetNextItemWidth(Px(210));
                    int fsel = (int)s.filter;
                    if (ImGui::Combo("##sfilter", &fsel, kFilters, IM_ARRAYSIZE(kFilters))) s.filter = (StructFilter)fsel;
                    ImGui::SameLine();
                    ImGui::TextDisabled("%d differ, %d split A/B", s.differCount, s.splitCount);
                }
                else
                    ImGui::TextDisabled("Changes flash.");
                ImGui::SameLine();
                ImGui::Checkbox("Hex##ints", &s.hexInts);
                ImGui::SetItemTooltip("Show integer fields in hex");
                ImGui::TextDisabled("Hover a row and press 1 2 4 8 hex, I int, U unsigned, Q int64, F float, D double, P pointer,\n"
                                    "S text, W UTF-16. Double-click a value to change it, a name to rename it.");

                // (Re)guess the layout from instance #1 when needed.
                if (bases[0] && (!s.guessed || s.guessedFor != s.instances[0]))
                {
                    std::vector<uint8_t> mem(s.size);
                    if (m_proc.Read(bases[0], mem.data(), s.size) > 0)
                    {
                        s.fields = GuessLayout(m_proc, bases[0], mem.data(), s.size, s.fields);
                        s.expanded.clear();
                        s.guessed = true;
                        s.guessedFor = s.instances[0];
                        s.last.clear();
                        s.changedAt.clear();
                    }
                }

                ImGui::Separator();
                if (s.fields.empty())
                {
                    ImGui::TextDisabled("Enter an address above (or right-click an address anywhere and choose Dissect structure here).");
                }
                else
                {
                    const int cols = 3 + (int)s.instances.size();
                    if (ImGui::BeginTable("##fields", cols, ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_Resizable |
                                                                ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_SizingFixedFit))
                    {
                        ImGui::TableSetupScrollFreeze(0, 1);
                        ImGui::TableSetupColumn("Offset", ImGuiTableColumnFlags_WidthFixed, Px(90));
                        ImGui::TableSetupColumn("Type", ImGuiTableColumnFlags_WidthFixed, Px(70));
                        ImGui::TableSetupColumn("Name", ImGuiTableColumnFlags_WidthFixed, Px(110));
                        for (size_t i = 0; i < s.instances.size(); i++)
                            ImGui::TableSetupColumn(("#" + std::to_string(i + 1) +
                                                     (s.instances.size() > 1 ? (i < s.groups.size() && s.groups[i] ? " B" : " A") : ""))
                                                        .c_str(),
                                                    ImGuiTableColumnFlags_WidthStretch);
                        ImGui::TableHeadersRow();
                        StructRows(s, s.fields, bases, 0, "");
                        ImGui::EndTable();
                    }
                }
                ImGui::PopID();
                ImGui::EndTabItem();
            }
            if (!keep)
            {
                m_structs.erase(m_structs.begin() + si);
                m_structSaveAt = ImGui::GetTime() + 0.2;
                break;
            }
        }
        m_structDrawing = false;
        ImGui::EndTabBar();
    }
    m_structFocus = 0;
    for (const auto& [address, newTab] : std::exchange(m_structOpenQueue, {}))
        newTab ? NewStructTab(address) : OpenStructure(address); // sets m_structFocus for next frame

    // Deferred edits (the row loop holds references into the field vectors).
    auto fieldsAt = [&](StructDef& s, const std::string& path) -> std::vector<StructField>* {
        if (path.empty()) return &s.fields;
        auto it = s.expanded.find(path);
        return it == s.expanded.end() ? nullptr : &it->second;
    };
    auto findDef = [&](int id) -> StructDef* {
        for (auto& s : m_structs) if (s.id == id) return &s;
        return nullptr;
    };
    if (m_structToggle.id)
    {
        if (StructDef* s = findDef(m_structToggle.id))
        {
            if (s->expanded.count(m_structToggle.key))
            {
                // Collapse it and everything below it.
                for (auto it = s->expanded.begin(); it != s->expanded.end();)
                    if (it->first == m_structToggle.key || it->first.rfind(m_structToggle.key + "/", 0) == 0) it = s->expanded.erase(it);
                    else ++it;
            }
            else if (std::vector<StructField>* parent = fieldsAt(*s, m_structToggle.path))
            {
                // Guess the target's layout from instance #1's pointer.
                uint64_t base0 = 0;
                std::vector<std::string> parts;
                EvaluateAddress(m_proc, s->instances[0], base0);
                // Walk the path from the top to find the pointer's own address.
                uint64_t at = base0;
                std::string walked;
                size_t pos = 0;
                std::string full = m_structToggle.path;
                bool okWalk = at != 0;
                while (okWalk && !full.empty() && pos <= full.size())
                {
                    size_t slash = full.find('/', pos);
                    uint32_t off = (uint32_t)strtoul(full.substr(pos, slash == std::string::npos ? std::string::npos : slash - pos).c_str(), nullptr, 16);
                    uint64_t next = 0;
                    okWalk = m_proc.ReadPointer(at + off, next) && next;
                    at = next;
                    if (slash == std::string::npos) break;
                    pos = slash + 1;
                }
                uint64_t target = 0;
                if (okWalk && m_proc.ReadPointer(at + m_structToggle.offset, target) && target)
                {
                    std::vector<uint8_t> mem(0x80);
                    if (m_proc.Read(target, mem.data(), mem.size()) > 0)
                        s->expanded[m_structToggle.key] = GuessLayout(m_proc, target, mem.data(), (uint32_t)mem.size(), {});
                }
                (void)parent;
            }
        }
        m_structToggle = {};
    }
    if (m_structPending.id)
    {
        if (StructDef* s = findDef(m_structPending.id))
            if (std::vector<StructField>* fields = fieldsAt(*s, m_structPending.path))
            {
                for (auto& f : *fields)
                    if (f.offset == m_structPending.offset)
                    {
                        f.kind = m_structPending.kind;
                        f.user = true;
                        if ((f.kind == FieldKind::Ascii || f.kind == FieldKind::Utf16) && f.len == 0) f.len = 16;
                    }
                // Re-flow the fields after it around the new size (guesses only; typed fields stay).
                uint64_t base = 0;
                if (m_structPending.path.empty() && EvaluateAddress(m_proc, s->instances[0], base))
                {
                    std::vector<uint8_t> mem(s->size);
                    m_proc.Read(base, mem.data(), s->size);
                    s->fields = GuessLayout(m_proc, base, mem.data(), s->size, s->fields);
                }
                else
                {
                    // Nested: keep it simple and drop overlapped neighbours.
                    std::vector<StructField> out;
                    uint32_t end = 0;
                    for (auto& f : *fields)
                    {
                        if (f.offset < end) continue;
                        out.push_back(f);
                        end = f.offset + FieldSize(f.kind, f.len, is64);
                    }
                    *fields = out;
                }
                m_structSaveAt = ImGui::GetTime() + 1.0;
            }
        m_structPending = {};
    }

    // Rename / edit-value popup.
    if (m_structOpenEdit)
    {
        ImGui::OpenPopup("##structedit");
        m_structOpenEdit = false;
    }
    if (ImGui::BeginPopup("##structedit"))
    {
        StructDef* s = findDef(m_structEdit.id);
        std::vector<StructField>* fields = s ? fieldsAt(*s, m_structEdit.path) : nullptr;
        StructField* f = nullptr;
        if (fields)
            for (auto& x : *fields) if (x.offset == m_structEdit.offset) f = &x;
        if (!f) ImGui::CloseCurrentPopup();
        else
        {
            ImGui::TextDisabled(m_structEdit.mode == 2 ? "Rename field %04X" : "New value for field %04X (Enter to write)", f->offset);
            if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
            ImGui::SetNextItemWidth(Px(240));
            bool enter = ImGui::InputText("##v", m_structBuf, sizeof(m_structBuf), ImGuiInputTextFlags_EnterReturnsTrue);
            if (enter)
            {
                if (m_structEdit.mode == 2)
                {
                    f->name = m_structBuf;
                    f->user = true; // a named field keeps its type when re-guessing
                    m_structSaveAt = ImGui::GetTime() + 1.0;
                }
                else
                {
                    // Address of the field in the chosen instance (walk the pointer path for nested fields).
                    uint64_t at = 0;
                    bool okAddr = EvaluateAddress(m_proc, s->instances[m_structEdit.inst], at) && at;
                    size_t pos = 0;
                    const std::string& full = m_structEdit.path;
                    while (okAddr && !full.empty())
                    {
                        size_t slash = full.find('/', pos);
                        uint32_t off = (uint32_t)strtoul(full.substr(pos, slash == std::string::npos ? std::string::npos : slash - pos).c_str(), nullptr, 16);
                        uint64_t next = 0;
                        okAddr = m_proc.ReadPointer(at + off, next) && next;
                        at = next;
                        if (slash == std::string::npos) break;
                        pos = slash + 1;
                    }
                    bool hex;
                    ValueType vt = EditType(f->kind, is64, hex);
                    ParsedValue pv = ParseValue(vt, m_structBuf, hex);
                    const uint32_t room = FieldSize(f->kind, f->len, is64);
                    if (okAddr && pv.ok)
                    {
                        std::vector<uint8_t> bytes = pv.bytes;
                        if (bytes.size() > room) bytes.resize(room);
                        if ((vt == ValueType::String || vt == ValueType::WString) && bytes.size() < room) bytes.resize(bytes.size() + (vt == ValueType::WString ? 2 : 1), 0);
                        if (!m_proc.Write(at + f->offset, bytes.data(), bytes.size())) Log("Write failed at " + AddrText(at + f->offset));
                    }
                    else Log(pv.ok ? "Could not resolve the field's address" : std::string("Not a valid ") + ValueTypeName(vt) + " value");
                }
                ImGui::CloseCurrentPopup();
            }
        }
        ImGui::EndPopup();
    }

    if (m_structSaveAt != 0 && ImGui::GetTime() >= m_structSaveAt) StructFlushSave();
    ImGui::End();
}
