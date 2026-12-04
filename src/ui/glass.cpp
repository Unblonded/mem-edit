#include "ui/glass.h"

#include "ui/syntax.h"
#include "imgui_internal.h"
#include "misc/cpp/imgui_stdlib.h"
namespace ImStb
{
#include "imstb_textedit.h" // STB_TexteditState, for the double-click selection fix in CodeEditor
}

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <string>
#include <unordered_set>

namespace
{
ImU32 Col(ImVec4 c, float a) { c.w = a; return ImGui::ColorConvertFloat4ToU32(c); }

// Horizontal hairline that fades in from the left and out to the right.
void SpecularLine(ImDrawList* dl, float x0, float x1, float y, ImU32 mid)
{
    const ImU32 clear = mid & ~IM_COL32_A_MASK;
    float q = (x1 - x0) * 0.22f;
    dl->AddRectFilledMultiColor(ImVec2(x0, y), ImVec2(x0 + q, y + 1), clear, mid, mid, clear);
    dl->AddRectFilled(ImVec2(x0 + q, y), ImVec2(x1 - q, y + 1), mid);
    dl->AddRectFilledMultiColor(ImVec2(x1 - q, y), ImVec2(x1, y + 1), mid, clear, clear, mid);
}

// Light catching the top of the pane. Drawn as stacked bands rather than a
// multi-colour rect so it respects the window's rounded corners.
void Sheen(ImDrawList* dl, ImVec2 p0, ImVec2 p1, float rounding, float height, float alpha)
{
    const int bands = 10;
    height = ImMin(height, p1.y - p0.y);
    for (int i = 0; i < bands; i++)
    {
        float y = p0.y + height * i / bands;
        dl->AddRectFilled(ImVec2(p0.x, y), ImVec2(p1.x, p0.y + height), IM_COL32(255, 255, 255, (int)(255 * alpha / bands)),
                          rounding, ImDrawFlags_RoundCornersTop);
    }
}

// Soft outer halo around a rounded rect: concentric outlines fading out over `spread` pixels.
void Halo(ImDrawList* dl, ImVec2 p0, ImVec2 p1, float rounding, ImVec4 col, float spread)
{
    const int steps = 8;
    for (int i = 1; i <= steps; i++)
    {
        float t = (float)i / steps, d = spread * t;
        float a = col.w * (1.f - t) * (1.f - t);
        dl->AddRect(ImVec2(p0.x - d, p0.y - d), ImVec2(p1.x + d, p1.y + d), Col(col, a), rounding + d, 0,
                    spread / steps + 0.5f);
    }
}

void DecoratePane(ImDrawList* dl, ImVec2 p0, ImVec2 p1, float rounding, bool focused, bool drawBorder)
{
    dl->PushClipRect(p0, p1, false);
    Sheen(dl, p0, p1, rounding, ImGui::GetFontSize() * 2.4f, 0.025f);
    if (drawBorder)
        dl->AddRect(ImVec2(p0.x + 0.5f, p0.y + 0.5f), ImVec2(p1.x - 0.5f, p1.y - 0.5f), IM_COL32(255, 255, 255, 20), rounding);
    // Specular rim: brighter, accent-tinted on the focused pane.
    float inset = ImMax(rounding, 1.f);
    ImU32 rim = focused ? Col(Glass::kAccentHi, 0.55f) : IM_COL32(255, 255, 255, 34);
    SpecularLine(dl, p0.x + inset, p1.x - inset, p0.y + 0.5f, rim);
    // Faint secondary reflection along the bottom edge.
    SpecularLine(dl, p0.x + inset * 2, p1.x - inset * 2, p1.y - 1.5f, IM_COL32(255, 255, 255, 8));
    dl->PopClipRect();
}
} // namespace

namespace Glass
{
void Glow(ImDrawList* dl, ImVec2 center, float radius, ImVec4 col)
{
    // A centre vertex plus concentric rings; alpha follows an inverted smoothstep.
    const int seg = 64, rings = 6;
    const int vtxCount = 1 + rings * seg;
    const int idxCount = seg * 3 + (rings - 1) * seg * 6;
    dl->PrimReserve(idxCount, vtxCount);
    const ImVec2 uv = dl->_Data->TexUvWhitePixel;
    const ImDrawIdx base = (ImDrawIdx)dl->_VtxCurrentIdx;

    dl->PrimWriteVtx(center, uv, ImGui::ColorConvertFloat4ToU32(col));
    for (int r = 1; r <= rings; r++)
    {
        float t = (float)r / rings;
        float a = col.w * (1.f - t * t * (3.f - 2.f * t));
        ImU32 c = Col(col, a);
        for (int i = 0; i < seg; i++)
        {
            float ang = IM_PI * 2.f * i / seg;
            dl->PrimWriteVtx(ImVec2(center.x + cosf(ang) * radius * t, center.y + sinf(ang) * radius * t), uv, c);
        }
    }
    for (int i = 0; i < seg; i++)
    {
        int j = (i + 1) % seg;
        dl->PrimWriteIdx(base);
        dl->PrimWriteIdx((ImDrawIdx)(base + 1 + i));
        dl->PrimWriteIdx((ImDrawIdx)(base + 1 + j));
    }
    for (int r = 0; r < rings - 1; r++)
    {
        ImDrawIdx in = (ImDrawIdx)(base + 1 + r * seg), out = (ImDrawIdx)(in + seg);
        for (int i = 0; i < seg; i++)
        {
            int j = (i + 1) % seg;
            dl->PrimWriteIdx((ImDrawIdx)(in + i));
            dl->PrimWriteIdx((ImDrawIdx)(out + i));
            dl->PrimWriteIdx((ImDrawIdx)(out + j));
            dl->PrimWriteIdx((ImDrawIdx)(in + i));
            dl->PrimWriteIdx((ImDrawIdx)(out + j));
            dl->PrimWriteIdx((ImDrawIdx)(in + j));
        }
    }
}

static void DrawBackdrop(ImGuiViewport* vp)
{
    ImDrawList* dl = ImGui::GetBackgroundDrawList(vp);
    const ImVec2 p0 = vp->Pos, sz = vp->Size;

    // Base wash: near-black, lifting slightly toward grey at the top-left. Static: no moving shapes.
    dl->AddRectFilledMultiColor(p0, ImVec2(p0.x + sz.x, p0.y + sz.y), IM_COL32(34, 34, 36, 90), IM_COL32(18, 18, 20, 80),
                                IM_COL32(8, 8, 9, 90), IM_COL32(18, 18, 20, 80));
}

void DrawBackdrop()
{
    // Every viewport, so panels dragged out into their own OS windows keep the look.
    for (ImGuiViewport* vp : ImGui::GetPlatformIO().Viewports) DrawBackdrop(vp);
}

void DecorateWindows()
{
    ImGuiContext& g = *GImGui;
    ImGuiWindow* focusedRoot = g.NavWindow ? g.NavWindow->RootWindowDockTree : nullptr;
    for (ImGuiWindow* w : g.Windows)
    {
        if (!w->Active || w->Hidden || (w->Flags & ImGuiWindowFlags_NoBackground)) continue;
        if (w->Flags & ImGuiWindowFlags_Tooltip) continue;
        if (strncmp(w->Name, "WindowOverViewport_", 19) == 0) continue; // the transparent dockspace host

        if (w->DockIsActive && w->DockNode)
        {
            // A docked window and its tab bar form one pane: decorate the node once.
            ImGuiDockNode* n = w->DockNode;
            if (n->VisibleWindow != w) continue;
            bool focused = g.NavWindow && g.NavWindow->RootWindow == w;
            DecoratePane(w->DrawList, n->Pos, ImVec2(n->Pos.x + n->Size.x, n->Pos.y + n->Size.y), 0.f, focused, true);
        }
        else if (!(w->Flags & ImGuiWindowFlags_ChildWindow))
        {
            bool focused = w == focusedRoot && !(w->Flags & (ImGuiWindowFlags_MenuBar | ImGuiWindowFlags_Popup));
            DecoratePane(w->DrawList, w->Pos, ImVec2(w->Pos.x + w->Size.x, w->Pos.y + w->Size.y), w->WindowRounding, focused,
                         false);
        }
    }
}

namespace
{
ImGuiStyle g_baseStyle;     // the theme at the main window's DPI
float g_mainDpi = 1.f;      // DPI the style was built for
float g_fontBase = 1.f;     // FontGlobalScale that shows fonts at g_mainDpi (mainDpi / atlasDpi)
float g_scale = 1.f;        // scale currently applied, relative to g_mainDpi
float g_userZoom = 1.f;     // the user's zoom (Settings > Appearance)
bool g_dpiReady = false;

void ApplyScale(float s)
{
    s *= g_userZoom;
    if (!g_dpiReady || fabsf(s - g_scale) < 0.01f) return;
    g_scale = s;
    ImGuiStyle& st = ImGui::GetStyle();
    st = g_baseStyle;
    if (s != 1.f) st.ScaleAllSizes(s);
    ImGui::GetIO().FontGlobalScale = g_fontBase * s;
    ImGui::SetCurrentFont(ImGui::GetFont()); // recompute the current font size with the new scale
}

float ViewportScale(const ImGuiViewport* vp)
{
    return vp && vp->DpiScale > 0.f ? vp->DpiScale / g_mainDpi : 1.f;
}
} // namespace

void InitDpi(float mainDpi, float atlasDpi)
{
    g_baseStyle = ImGui::GetStyle();
    g_mainDpi = mainDpi > 0.f ? mainDpi : 1.f;
    g_fontBase = atlasDpi > 0.f ? mainDpi / atlasDpi : 1.f;
    g_scale = 1.f;
    ImGui::GetIO().FontGlobalScale = g_fontBase;
    g_dpiReady = true;
}

bool BeginPanel(const char* name, bool* open, const ImVec2& firstSize, ImGuiWindowFlags flags)
{
    PrepareWindow(name);
    if (firstSize.x > 0.f) ImGui::SetNextWindowSize(firstSize, ImGuiCond_FirstUseEver);
    if (ImGui::Begin(name, open, flags)) return true;
    ImGui::End();
    return false;
}

UnsavedChoice UnsavedButtons(const char* saveLabel, const char* discardLabel)
{
    UnsavedChoice c = UnsavedChoice::None;
    if (AccentButton(saveLabel)) c = UnsavedChoice::Save;
    ImGui::SameLine();
    if (ImGui::Button(discardLabel)) c = UnsavedChoice::Discard;
    ImGui::SameLine();
    if (ImGui::Button("Cancel") || ImGui::IsKeyPressed(ImGuiKey_Escape, false)) c = UnsavedChoice::Cancel;
    if (c != UnsavedChoice::None) ImGui::CloseCurrentPopup();
    return c;
}

void PrepareWindow(const char* name)
{
    // Last frame's viewport and dock state; a window not created yet takes the main window's.
    ImGuiWindow* w = ImGui::FindWindowByName(name);
    ApplyScale(ViewportScale(w && w->Viewport ? w->Viewport : ImGui::GetMainViewport()));
    if (!w || !w->DockIsActive) ImGui::SetNextWindowBgAlpha(0.99f);
}

void SetUserZoom(float zoom)
{
    g_userZoom = zoom < 0.5f ? 0.5f : zoom > 3.f ? 3.f : zoom;
}

void PrepareMain()
{
    ApplyScale(ViewportScale(ImGui::GetMainViewport()));
}

float FontPx(const ImFont* font)
{
    return font->FontSize * ImGui::GetIO().FontGlobalScale;
}

Fonts& GetFonts()
{
    static Fonts fonts;
    return fonts;
}

void AsmLogo(ImDrawList* dl, ImVec2 p0, float s, ImFont* mono)
{
    const ImVec2 p1(p0.x + s, p0.y + s);
    const float r = s * 0.22f;
    dl->AddRectFilled(p0, p1, IM_COL32(22, 22, 24, 255), r);
    dl->AddRect(p0, p1, IM_COL32(255, 255, 255, 60), r);

    // "90" - the x86 NOP - with a block caret, centred.
    ImFont* font = mono ? mono : ImGui::GetFont();
    const float fs = IM_ROUND(s * 0.56f);
    const char* text = "90";
    ImVec2 ts = font->CalcTextSizeA(fs, FLT_MAX, 0.f, text);
    const float caretW = ImMax(2.f, IM_ROUND(s * 0.11f)), gap = ImMax(1.f, IM_ROUND(s * 0.04f));
    const float x = IM_ROUND(p0.x + (s - (ts.x + gap + caretW)) * 0.5f);
    const float y = IM_ROUND(p0.y + (s - ts.y) * 0.5f);
    dl->AddText(font, fs, ImVec2(x, y), IM_COL32(238, 238, 238, 255), text);
    // The caret spans the digits' cap height (about 60% of the line, centred).
    const float capH = ts.y * 0.62f, cy = IM_ROUND(y + (ts.y - capH) * 0.5f);
    dl->AddRectFilled(ImVec2(x + ts.x + gap, cy), ImVec2(x + ts.x + gap + caretW, cy + IM_ROUND(capH)),
                      IM_COL32(238, 238, 238, 170));
}

bool AccentButton(const char* label, const ImVec2& sizeArg)
{
    ImGuiContext& g = *GImGui;
    const ImGuiStyle& st = ImGui::GetStyle();
    ImFont* bold = GetFonts().bold;
    if (bold) ImGui::PushFont(bold);

    // The fill is drawn under the button, so work out its rect and state up front.
    ImVec2 labelSize = ImGui::CalcTextSize(label, nullptr, true);
    ImVec2 size = ImGui::CalcItemSize(sizeArg, labelSize.x + st.FramePadding.x * 2, labelSize.y + st.FramePadding.y * 2);
    ImVec2 p0 = ImGui::GetCursorScreenPos(), p1(p0.x + size.x, p0.y + size.y);
    const bool disabled = (g.CurrentItemFlags & ImGuiItemFlags_Disabled) != 0;
    const bool hovered = !disabled && ImGui::IsWindowHovered() && ImGui::IsMouseHoveringRect(p0, p1);
    const bool held = hovered && ImGui::IsMouseDown(ImGuiMouseButton_Left);

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float r = st.FrameRounding;
    if (hovered) Halo(dl, p0, p1, r, ImVec4(kAccent.x, kAccent.y, kAccent.z, 0.12f), ImGui::GetFontSize() * 0.4f);
    ImVec4 fill = held ? kAccentDeep : hovered ? kAccentHi : kAccent;
    dl->AddRectFilled(p0, p1, ImGui::GetColorU32(fill), r);
    // Glassy highlight over the upper half, and a crisp light rim.
    // Flat fill: no glare, just a crisp rim.
    dl->AddRect(p0, p1, ImGui::GetColorU32(ImVec4(1, 1, 1, 0.18f)), r);

    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_Text, kInk);
    bool pressed = ImGui::Button(label, size);
    ImGui::PopStyleColor(5);
    if (bold) ImGui::PopFont();
    return pressed;
}

bool EmptyState(const char* icon, const char* title, const char* hint, const char* action)
{
    const Fonts& f = GetFonts();
    ImFont* titleFont = f.title ? f.title : ImGui::GetFont();
    ImFont* iconFont = f.iconLarge ? f.iconLarge : ImGui::GetFont();
    const float em = ImGui::GetFontSize();
    const ImVec2 avail = ImGui::GetContentRegionAvail();
    const ImVec2 origin = ImGui::GetCursorScreenPos();

    const float badge = em * 4.6f;
    const float wrap = ImMin(avail.x - em * 2, em * 26);
    ImVec2 titleSize = titleFont->CalcTextSizeA(FontPx(titleFont), FLT_MAX, 0, title);
    ImVec2 hintSize = ImGui::CalcTextSize(hint, nullptr, false, wrap);
    float actionH = action ? ImGui::GetFrameHeight() + em * 1.2f : 0.f;
    float total = badge + em * 1.3f + titleSize.y + em * 0.5f + hintSize.y + actionH;
    float y = origin.y + ImMax(em, (avail.y - total) * 0.45f);
    const float cx = origin.x + avail.x * 0.5f;

    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 c(cx, y + badge * 0.5f);
    ImVec2 iconSize = iconFont->CalcTextSizeA(FontPx(iconFont), FLT_MAX, 0, icon);
    dl->AddText(iconFont, FontPx(iconFont), ImVec2(c.x - iconSize.x * 0.5f, c.y - iconSize.y * 0.5f), Col(kAccentHi, 1.f),
                icon);
    y += badge + em * 1.3f;

    dl->AddText(titleFont, FontPx(titleFont), ImVec2(cx - titleSize.x * 0.5f, y), ImGui::GetColorU32(ImGuiCol_Text), title);
    y += titleSize.y + em * 0.5f;

    // Hint lines centred individually.
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
    ImGui::SetCursorScreenPos(ImVec2(cx - hintSize.x * 0.5f, y));
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + wrap);
    ImGui::TextUnformatted(hint);
    ImGui::PopTextWrapPos();
    ImGui::PopStyleColor();
    y += hintSize.y;

    bool clicked = false;
    if (action)
    {
        y += em * 1.2f;
        ImFont* bold = f.bold ? f.bold : ImGui::GetFont();
        float w = bold->CalcTextSizeA(em, FLT_MAX, 0, action).x + ImGui::GetStyle().FramePadding.x * 4;
        ImGui::SetCursorScreenPos(ImVec2(cx - w * 0.5f, y));
        clicked = AccentButton(action, ImVec2(w, 0));
    }
    // Claim the rest of the region so the window's content size stays put.
    ImGui::SetCursorScreenPos(origin);
    ImGui::Dummy(ImVec2(avail.x, ImMax(avail.y, total)));
    return clicked;
}

Caption& GetCaption()
{
    static Caption caption;
    return caption;
}

int HitTestCaption(float x, float y)
{
    const Caption& c = GetCaption();
    if (x < c.barMin.x || x >= c.barMax.x || y < c.barMin.y || y >= c.barMax.y) return 0;
    if (x >= c.maxMin.x && x < c.maxMax.x && y >= c.maxMin.y && y < c.maxMax.y) return 2;
    if (c.blocked) return 0;
    for (const ImVec4& r : c.solid)
        if (x >= r.x && x < r.z && y >= r.y && y < r.w) return 0;
    return 1;
}

namespace
{
bool IsWordChar(char c) { return isalnum((unsigned char)c) || c == '_'; }

// The completion list. Only one editor has the keyboard at a time, so one list is enough.
struct Completion
{
    ImGuiID id = 0;       // editor it belongs to
    bool open = false;
    int sel = 0;
    int wordStart = -1;   // start of the word being completed
    int dismissedAt = -1; // Esc closed the list for the word starting here
    int cur = -1;         // caret when the list was last updated: moving it closes the list
    std::vector<Syntax::CodeWord> items;
};
Completion g_comp;

// What can complete the word text[wordStart, cur).
// A header / code symbol as a completion entry.
Syntax::CodeWord WordOf(const HeaderIndex::Symbol& s)
{
    using K = HeaderIndex::Kind;
    Syntax::CodeWord w{ s.name, s.name, s.detail, Syntax::WordKind::Name, s.file };
    switch (s.kind)
    {
    case K::Function:
    case K::Method: w.kind = Syntax::WordKind::Function; w.insert += "("; break;
    case K::Macro:
        if (s.detail.size() > 8 + s.name.size() && s.detail[8 + s.name.size()] == '(')
        {
            w.kind = Syntax::WordKind::Function;
            w.insert += "(";
        }
        break;
    case K::Type: w.kind = Syntax::WordKind::Type; break;
    case K::Field: w.kind = Syntax::WordKind::Member; break;
    default: break;
    }
    return w;
}

// What the code being edited declares itself (its structs' members, typedefs), re-read when it changes.
const HeaderIndex::FileResult& ParsedCode(const std::string& text)
{
    static std::string last;
    static HeaderIndex::FileResult parsed;
    static bool once = false;
    if (!once || text != last)
    {
        parsed = HeaderIndex::FileResult{};
        HeaderIndex::ParseSource(text, parsed, false, "");
        last = text;
        once = true;
    }
    return parsed;
}

std::vector<Syntax::CodeWord> Candidates(const std::string& text, int wordStart, int cur, const CodeAssist* assist)
{
    std::vector<Syntax::CodeWord> out;
    std::unordered_set<std::string> have;
    const std::string prefix = text.substr(wordStart, cur - wordStart);
    auto consider = [&](const Syntax::CodeWord& w) {
        if (w.text.size() <= prefix.size() || _strnicmp(w.text.c_str(), prefix.c_str(), prefix.size()) != 0) return;
        if (!have.insert(w.text).second) return;
        out.push_back(w);
    };
    auto finish = [&](size_t cap) {
        // Exact-case matches first, then the rest, each in the order found.
        std::stable_sort(out.begin(), out.end(), [&](const Syntax::CodeWord& x, const Syntax::CodeWord& y) {
            const bool ex = x.text.compare(0, prefix.size(), prefix) == 0, ey = y.text.compare(0, prefix.size(), prefix) == 0;
            return ex && !ey;
        });
        if (out.size() > cap) out.resize(cap);
        return out;
    };
    // After `ctx.`: the registers and what a HOOK can do with them.
    const bool afterCtx = wordStart >= 4 && text.compare(wordStart - 4, 4, "ctx.") == 0 &&
                          (wordStart == 4 || !IsWordChar(text[wordStart - 5]));
    if (afterCtx)
    {
        for (const auto& w : Syntax::CtxMembers()) consider(w);
        return out;
    }
    if (!prefix.empty() && isdigit((unsigned char)prefix[0])) return out;
    const HeaderIndex::Data* headers = assist ? assist->headers.get() : nullptr;

    // After `.` / `->`: the members of what's before it, when its type can be worked out
    // ("POINT p; p." / "auto* e = (Entity*)base; e->"), from the headers and the code's own structs.
    int dot = wordStart;
    while (dot > 0 && (text[dot - 1] == ' ' || text[dot - 1] == '\t')) dot--;
    const bool member = dot > 0 && (text[dot - 1] == '.' || (dot > 1 && text[dot - 1] == '>' && text[dot - 2] == '-'));
    const bool scope = dot > 1 && text[dot - 1] == ':' && text[dot - 2] == ':';
    if (member || scope)
    {
        const HeaderIndex::FileResult& code = ParsedCode(text);
        const int end = dot - (text[dot - 1] == '.' ? 1 : 2);
        std::string type;
        if (member) type = HeaderIndex::ExpressionType(text, end, headers, &code);
        else
        {
            int a = end;
            while (a > 0 && IsWordChar(text[a - 1])) a--;
            type = text.substr(a, end - a); // Enum:: / Struct::
        }
        if (const std::vector<HeaderIndex::Symbol>* ms = type.empty() ? nullptr : HeaderIndex::MembersOf(type, headers, &code))
        {
            for (const HeaderIndex::Symbol& s : *ms)
                if (!scope || s.kind == HeaderIndex::Kind::Constant || s.kind == HeaderIndex::Kind::Method) consider(WordOf(s));
            return finish(400);
        }
        if (member) return out; // a member of something we know nothing about
        // std:: and other namespaces: the names themselves (the scanner doesn't track namespaces)
        if (prefix.empty()) return out;
    }
    else if (prefix.size() < 2) return out;

    for (const auto& w : Syntax::CppWords()) consider(w);
    if (assist)
        for (const auto& n : assist->names) consider({ n, n, "module", Syntax::WordKind::Name });
    // The code's own functions, types and globals, with their signatures.
    for (const HeaderIndex::Symbol& s : ParsedCode(text).symbols)
    {
        Syntax::CodeWord w = WordOf(s);
        w.source.clear();
        consider(w);
    }
    // Names already in the code.
    for (size_t i = 0; i < text.size();)
    {
        if (!IsWordChar(text[i]) || isdigit((unsigned char)text[i]) || (i > 0 && IsWordChar(text[i - 1]))) { i++; continue; }
        size_t j = i;
        while (j < text.size() && IsWordChar(text[j])) j++;
        if ((int)i != wordStart && j - i >= 3)
        {
            const std::string w = text.substr(i, j - i);
            consider({ w, w, "", Syntax::WordKind::Name });
        }
        i = j;
    }
    // Everything the #included headers declare (<windows.h>, your own .h files ...).
    if (headers)
    {
        const auto range = headers->PrefixRange(prefix);
        for (size_t k = range.first, n = 0; k < range.second && n < 400; k++, n++) consider(WordOf(headers->symbols[k]));
    }
    return finish(400);
}

// Line commands, like other code editors. They work on every line the selection touches (or the caret's).
enum LineOp { OpNone, OpCopyLine, OpCutLine, OpDuplicate, OpDeleteLine, OpMoveUp, OpMoveDown, OpComment };

void ApplyLineOp(ImGuiInputTextCallbackData* d, int op)
{
    const int len = d->BufTextLen;
    const char* b = d->Buf;
    const int s0 = d->HasSelection() ? ImMin(d->SelectionStart, d->SelectionEnd) : d->CursorPos;
    const int s1 = d->HasSelection() ? ImMax(d->SelectionStart, d->SelectionEnd) : d->CursorPos;
    auto lineStart = [&](int i) { while (i > 0 && b[i - 1] != '\n') i--; return i; };
    auto lineEnd = [&](int i) { while (i < len && b[i] != '\n') i++; return i; };
    const int bs = lineStart(s0);
    // A selection that ends at the start of a line doesn't take that line along.
    const int be = lineEnd(s1 > s0 && b[s1 - 1] == '\n' ? s1 - 1 : s1);
    const std::string block(b + bs, b + be);
    // Caret and selection relative to the block, to put them back after it moves.
    const int rc = d->CursorPos - bs, ra = d->SelectionStart - bs, rb = d->SelectionEnd - bs;
    auto replace = [&](int at, int n, const std::string& with) {
        if (n > 0) d->DeleteChars(at, n);
        if (!with.empty()) d->InsertChars(at, with.c_str());
    };
    auto place = [&](int base) {
        d->CursorPos = base + rc;
        d->SelectionStart = base + ra;
        d->SelectionEnd = base + rb;
    };
    switch (op)
    {
    case OpCopyLine:
        ImGui::SetClipboardText((block + "\n").c_str());
        break;
    case OpCutLine:
    case OpDeleteLine:
    {
        if (op == OpCutLine) ImGui::SetClipboardText((block + "\n").c_str());
        int caret = bs;
        if (be < len) replace(bs, be + 1 - bs, "");      // the lines and their newline
        else if (bs > 0)
        {
            caret = lineStart(bs - 1);                       // the last line: take the newline before it
            replace(bs - 1, be - bs + 1, "");
        }
        else replace(bs, be - bs, "");
        d->CursorPos = d->SelectionStart = d->SelectionEnd = caret;
        break;
    }
    case OpDuplicate:
        replace(be, 0, "\n" + block);
        place(be + 1);                                       // onto the copy, like other editors
        break;
    case OpMoveUp:
    {
        if (bs == 0) break;
        const int ps = lineStart(bs - 1);
        const std::string prev(b + ps, b + bs - 1);
        replace(ps, be - ps, block + "\n" + prev);
        place(ps);
        break;
    }
    case OpMoveDown:
    {
        if (be >= len) break;
        const int ne = lineEnd(be + 1);
        const std::string next(b + be + 1, b + ne);
        replace(bs, ne - bs, next + "\n" + block);
        place(bs + (int)next.size() + 1);
        break;
    }
    case OpComment:
    {
        // Comment out every line with `// ` at the smallest indent, or take it off if they all have it.
        std::vector<std::string> lines;
        for (size_t i = 0, j; i <= block.size(); i = j + 1)
        {
            j = block.find('\n', i);
            if (j == std::string::npos) j = block.size();
            lines.push_back(block.substr(i, j - i));
        }
        size_t indent = std::string::npos;
        bool all = true, any = false;
        for (const std::string& l : lines)
        {
            const size_t t = l.find_first_not_of(" \t");
            if (t == std::string::npos) continue;
            any = true;
            indent = ImMin(indent, t);
            all &= l.compare(t, 2, "//") == 0;
        }
        if (!any) break;
        std::string out;
        for (size_t k = 0; k < lines.size(); k++)
        {
            std::string l = lines[k];
            const size_t t = l.find_first_not_of(" \t");
            if (t != std::string::npos)
            {
                if (all) l.erase(t, l.compare(t, 3, "// ") == 0 ? 3 : 2);
                else l.insert(indent, "// ");
            }
            out += l;
            if (k + 1 < lines.size()) out += '\n';
        }
        replace(bs, be - bs, out);
        const int delta = (int)out.size() - (int)block.size();
        if (s1 > s0) // a selection: keep the whole block selected
        {
            d->SelectionStart = bs;
            d->SelectionEnd = d->CursorPos = bs + (int)out.size();
        }
        else d->CursorPos = d->SelectionStart = d->SelectionEnd = ImClamp(bs + rc + delta, bs, bs + (int)out.size());
        break;
    }
    default: break;
    }
}

// A right-click menu choice, carried out once the editor has the keyboard again (the menu took it).
enum MenuAct { ActNone, ActUndo, ActRedo, ActCut, ActCopy, ActPaste, ActDelete, ActSelectAll, ActLine };
struct MenuRequest
{
    ImGuiID id = 0;
    int act = ActNone;
    int lineOp = OpNone;
    int frames = 0;
};
MenuRequest g_menuReq;

// The bracket at or just before `cur` and its partner (by counting; strings aren't skipped).
bool MatchBracket(const std::string& t, int cur, int& a, int& b)
{
    auto opening = [](char c) { return c == '(' || c == '[' || c == '{'; };
    auto closing = [](char c) { return c == ')' || c == ']' || c == '}'; };
    int at = -1;
    if (cur < (int)t.size() && (opening(t[cur]) || closing(t[cur]))) at = cur;
    else if (cur > 0 && (opening(t[cur - 1]) || closing(t[cur - 1]))) at = cur - 1;
    if (at < 0) return false;
    const char c = t[at];
    const char want = c == '(' ? ')' : c == '[' ? ']' : c == '{' ? '}' : c == ')' ? '(' : c == ']' ? '[' : '{';
    const int dir = opening(c) ? 1 : -1;
    int depth = 0;
    for (int i = at, n = 0; i >= 0 && i < (int)t.size() && n < 200000; i += dir, n++)
    {
        if (t[i] == c) depth++;
        else if (t[i] == want && --depth == 0)
        {
            a = at;
            b = i;
            return true;
        }
    }
    return false;
}

// Row and x offset of byte `pos` (x measured exactly, like the text box lays it out).
void PosOf(const std::string& text, int pos, int& row, float& x)
{
    row = 0;
    int lineStart = 0;
    for (int i = 0; i < pos; i++)
        if (text[i] == '\n')
        {
            row++;
            lineStart = i + 1;
        }
    x = ImGui::GetFont()->CalcTextSizeA(ImGui::GetFontSize(), FLT_MAX, 0.f, text.c_str() + lineStart, text.c_str() + pos).x;
}
} // namespace

bool CodeEditor(const char* id, std::string& text, const ImVec2& size, int lang, ImFont* mono, int markLine,
                bool scrollToMark, const CodeAssist* assist)
{
    bool changed = false;
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(6, 4));
    ImGui::BeginChild(id, size, ImGuiChildFlags_Borders, ImGuiWindowFlags_HorizontalScrollbar);
    if (mono) ImGui::PushFont(mono);

    const float lh = ImGui::GetTextLineHeight();
    const float digitW = ImGui::GetFont()->CalcTextSizeA(ImGui::GetFontSize(), FLT_MAX, 0.f, "0").x;
    int lineCount = 1;
    for (char c : text) lineCount += c == '\n';
    int digits = 1;
    for (int n = lineCount; n >= 10; n /= 10) digits++;
    const float gutterW = digitW * (float)(digits < 3 ? 3 : digits) + digitW * 2.f; // line numbers + a gap

    ImVec2 origin = ImGui::GetCursorScreenPos();
    origin.x += gutterW;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImGuiID editId = ImGui::GetID("##edit");
    const bool wasActive = ImGui::GetActiveID() == editId;
    int curBefore = -1;
    if (wasActive)
        if (ImGuiInputTextState* st = ImGui::GetInputTextState(editId))
            curBefore = ImClamp(st->GetCursorPos(), 0, (int)text.size());

    const float x0 = ImGui::GetWindowPos().x, x1 = x0 + ImGui::GetWindowWidth() + ImGui::GetScrollMaxX();
    // The line being edited, faintly.
    if (wasActive && curBefore >= 0)
    {
        int row;
        float cx;
        PosOf(text, curBefore, row, cx);
        dl->AddRectFilled(ImVec2(x0, origin.y + row * lh), ImVec2(x1, origin.y + (row + 1) * lh), IM_COL32(255, 255, 255, 10));
    }
    if (markLine > 0)
    {
        const float y = origin.y + (markLine - 1) * lh;
        dl->AddRectFilled(ImVec2(x0, y), ImVec2(x1, y + lh), IM_COL32(220, 80, 80, 48));
        dl->AddRectFilled(ImVec2(x0, y), ImVec2(x0 + 3, y + lh), IM_COL32(235, 110, 110, 220));
        if (scrollToMark)
        {
            const float rel = (markLine - 1) * lh;
            ImGui::SetScrollY(ImMax(0.0f, rel - ImGui::GetWindowHeight() * 0.35f));
        }
    }
    ImVec2 content = (lang == 1) ? Syntax::DrawAsmCode(dl, origin, text.c_str())
                                 : Syntax::DrawCppCode(dl, origin, text.c_str());

    float availX = ImGui::GetContentRegionAvail().x - gutterW;
    float availY = ImGui::GetContentRegionAvail().y;
    float w = ImMax(content.x + 24.0f, availX);
    float h = ImMax(content.y, availY);

    // Keys the completion list and Esc take before the text box sees them. Esc would otherwise
    // revert everything typed since the editor was clicked: it closes the list, or leaves the editor.
    // Only the editor being typed in owns the list (another one drawn the same frame leaves it alone).
    if (wasActive && g_comp.id != editId)
    {
        g_comp = Completion{};
        g_comp.id = editId;
    }
    const bool listOpen = lang == 0 && wasActive && g_comp.id == editId && g_comp.open && !g_comp.items.empty();
    bool escPressed = false, accept = false, nav = false;
    if (wasActive && ImGui::IsKeyPressed(ImGuiKey_Escape, false))
    {
        escPressed = true;
        ImGui::SetKeyOwner(ImGuiKey_Escape, ImGuiKeyOwner_Any, ImGuiInputFlags_LockThisFrame);
    }
    if (listOpen)
    {
        const int n = (int)g_comp.items.size();
        if (ImGui::IsKeyPressed(ImGuiKey_Tab, false))
        {
            accept = true;
            ImGui::SetKeyOwner(ImGuiKey_Tab, ImGuiKeyOwner_Any, ImGuiInputFlags_LockThisFrame);
        }
        if (ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false)) accept = true;
        if (ImGui::IsKeyPressed(ImGuiKey_UpArrow)) { g_comp.sel = (g_comp.sel + n - 1) % n; nav = true; }
        if (ImGui::IsKeyPressed(ImGuiKey_DownArrow)) { g_comp.sel = (g_comp.sel + 1) % n; nav = true; }
    }
    // Editor keys ImGui's text box doesn't have (or does differently): Ctrl+X / Ctrl+C with nothing selected
    // cut / copy the line instead of the whole text, Ctrl+D duplicates, Ctrl+Shift+K deletes, Alt+Up/Down
    // move, Ctrl+/ comments. The key is taken from the text box so it doesn't act on it as well.
    int lineOp = OpNone;
    const ImGuiIO& kio = ImGui::GetIO();
    const ImGuiInputTextState* pre = wasActive ? ImGui::GetInputTextState(editId) : nullptr;
    const bool preSel = pre && pre->HasSelection();
    // The text box still sees some keys (it re-claims Up / Down every frame), so a line command puts the
    // caret and selection back to where they were before it runs.
    int preCur = -1, preA = -1, preB = -1;
    if (pre)
    {
        preCur = ImClamp(pre->Stb->cursor, 0, (int)text.size());
        preA = ImClamp(pre->Stb->select_start, 0, (int)text.size());
        preB = ImClamp(pre->Stb->select_end, 0, (int)text.size());
    }
    auto take = [&](ImGuiKey k, bool repeat, int op) {
        if (lineOp == OpNone && ImGui::IsKeyPressed(k, repeat))
        {
            lineOp = op;
            ImGui::SetKeyOwner(k, ImGuiKeyOwner_Any, ImGuiInputFlags_LockThisFrame);
        }
    };
    if (wasActive)
    {
        // Alt belongs to the editor while typing (Alt+Up/Down), not to ImGui's Alt-to-menu navigation, which
        // could otherwise take the keyboard away after an Alt combo.
        ImGui::SetKeyOwner(ImGuiMod_Alt, editId);
        if (kio.KeyCtrl && !kio.KeyShift && !kio.KeyAlt)
        {
            if (!preSel) take(ImGuiKey_X, false, OpCutLine);
            if (!preSel) take(ImGuiKey_C, false, OpCopyLine);
            take(ImGuiKey_D, true, OpDuplicate);
            take(ImGuiKey_Slash, false, OpComment);
            take(ImGuiKey_KeypadDivide, false, OpComment);
        }
        if (kio.KeyCtrl && kio.KeyShift && !kio.KeyAlt) take(ImGuiKey_K, false, OpDeleteLine);
        if (kio.KeyAlt && !kio.KeyCtrl && !kio.KeyShift)
        {
            take(ImGuiKey_UpArrow, true, OpMoveUp);
            take(ImGuiKey_DownArrow, true, OpMoveDown);
        }
    }
    // A right-click menu choice: get the keyboard back first, then do it like the key would.
    if (g_menuReq.id == editId && g_menuReq.act != ActNone)
    {
        if (!wasActive)
        {
            if (g_menuReq.frames++ == 0)
            {
                ImGui::FocusWindow(ImGui::GetCurrentWindow());
                GImGui->NavNextActivateId = editId;
                GImGui->NavNextActivateFlags = ImGuiActivateFlags_PreferInput | ImGuiActivateFlags_TryToPreserveState;
            }
            else if (g_menuReq.frames > 10) g_menuReq = MenuRequest{}; // it didn't come back: drop it
        }
        else
        {
            ImGuiIO& io = ImGui::GetIO();
            auto press = [&](ImGuiKey k, bool ctrl) {
                if (ctrl) io.AddKeyEvent(ImGuiMod_Ctrl, true);
                io.AddKeyEvent(k, true);
                io.AddKeyEvent(k, false);
                if (ctrl) io.AddKeyEvent(ImGuiMod_Ctrl, false);
            };
            switch (g_menuReq.act)
            {
            case ActUndo: press(ImGuiKey_Z, true); break;
            case ActRedo: press(ImGuiKey_Y, true); break;
            case ActCut: if (preSel) press(ImGuiKey_X, true); else lineOp = OpCutLine; break;
            case ActCopy: if (preSel) press(ImGuiKey_C, true); else lineOp = OpCopyLine; break;
            case ActPaste: press(ImGuiKey_V, true); break;
            case ActDelete: press(ImGuiKey_Delete, false); break;
            case ActSelectAll: press(ImGuiKey_A, true); break;
            case ActLine: lineOp = g_menuReq.lineOp; break;
            default: break;
            }
            g_menuReq = MenuRequest{};
        }
    }
    bool typedWord = false, typedDot = false;
    for (ImWchar c : ImGui::GetIO().InputQueueCharacters)
    {
        typedWord |= c < 128 && IsWordChar((char)c);
        typedDot |= c == '.' || c == '>' || c == ':'; // member / scope access (Candidates checks for -> and ::)
    }

    // Transparent text box over the coloured text: editing happens here, the glyphs are invisible.
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
    ImGui::SetCursorScreenPos(origin);
    // Auto-indent: Enter keeps the line's indentation (one level more after a `{` in C++), and a `}`
    // typed at the start of a line steps back a level. Also applies an accepted completion.
    struct Edit
    {
        bool enter, brace;
        int lang;
        bool accept, nav; // completion: insert the selected word / keep the caret while choosing
        int curBefore, wordStart;
        const std::string* insert;
        bool done;
        int lineOp;
        int preCur, preA, preB;
    } ed{ ImGui::IsKeyPressed(ImGuiKey_Enter) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter), false, lang, accept, nav,
          curBefore, g_comp.wordStart, listOpen ? &g_comp.items[ImClamp(g_comp.sel, 0, (int)g_comp.items.size() - 1)].insert : nullptr,
          false, lineOp, preCur, preA, preB };
    for (ImWchar c : ImGui::GetIO().InputQueueCharacters) ed.brace |= c == '}';
    auto editCb = [](ImGuiInputTextCallbackData* d) -> int {
        Edit& in = *(Edit*)d->UserData;
        if (d->EventFlag != ImGuiInputTextFlags_CallbackAlways) return 0;
        if (in.lineOp != OpNone)
        {
            if (in.preCur >= 0 && in.preCur <= d->BufTextLen && in.preA <= d->BufTextLen && in.preB <= d->BufTextLen)
            {
                d->CursorPos = in.preCur;
                d->SelectionStart = in.preA;
                d->SelectionEnd = in.preB;
            }
            ApplyLineOp(d, in.lineOp);
            in.lineOp = OpNone; // once: the callback can run again this frame
            in.done = true;     // and the completion list closes
            return 0;
        }
        if (in.accept && in.insert && in.curBefore >= in.wordStart && in.wordStart >= 0)
        {
            // Enter already typed a newline at the caret: take it back, then swap the word for the choice.
            if (d->CursorPos > in.curBefore) d->DeleteChars(in.curBefore, d->CursorPos - in.curBefore);
            if (in.curBefore > in.wordStart) d->DeleteChars(in.wordStart, in.curBefore - in.wordStart);
            d->InsertChars(in.wordStart, in.insert->c_str());
            d->CursorPos = d->SelectionStart = d->SelectionEnd = in.wordStart + (int)in.insert->size();
            in.done = true;
            return 0;
        }
        if (in.nav && in.curBefore >= 0)
        {
            // Up / Down moved through the list, not the text.
            d->CursorPos = d->SelectionStart = d->SelectionEnd = in.curBefore;
            return 0;
        }
        if (d->HasSelection()) return 0;
        const int cur = d->CursorPos;
        auto lineStart = [&](int i) { while (i > 0 && d->Buf[i - 1] != '\n') i--; return i; };
        if (in.enter && cur > 0 && d->Buf[cur - 1] == '\n')
        {
            // Copy the previous line's leading whitespace.
            const int prev = lineStart(cur - 1);
            int e = prev;
            while (e < cur - 1 && (d->Buf[e] == ' ' || d->Buf[e] == '\t')) e++;
            std::string ws(d->Buf + prev, d->Buf + e);
            int last = cur - 2; // last non-space character of that line
            while (last >= prev && (d->Buf[last] == ' ' || d->Buf[last] == '\t' || d->Buf[last] == '\r')) last--;
            if (in.lang != 1 && last >= prev && d->Buf[last] == '{') ws += ws.find('\t') != std::string::npos ? "\t" : "    ";
            if (!ws.empty()) d->InsertChars(cur, ws.c_str());
            // Enter between `{` and `}`: put the `}` on its own line at the outer indentation.
            const int at = d->CursorPos;
            if (in.lang != 1 && last >= prev && d->Buf[last] == '{' && at < d->BufTextLen && d->Buf[at] == '}')
            {
                const std::string outer = "\n" + std::string(d->Buf + prev, d->Buf + e);
                d->InsertChars(at, outer.c_str());
                d->CursorPos = at;
                d->SelectionStart = d->SelectionEnd = at;
            }
        }
        else if (in.brace && in.lang != 1 && cur > 0 && d->Buf[cur - 1] == '}')
        {
            // `}` typed after only whitespace: take one indent level off.
            const int ls = lineStart(cur - 1);
            bool onlyWs = true;
            for (int i = ls; i < cur - 1; i++) onlyWs &= d->Buf[i] == ' ' || d->Buf[i] == '\t';
            const int ws = cur - 1 - ls;
            if (onlyWs && ws > 0)
            {
                const int n = d->Buf[cur - 2] == '\t' ? 1 : ImMin(4, ws);
                d->DeleteChars(cur - 1 - n, n);
            }
        }
        return 0;
    };
    if (ImGui::InputTextMultiline("##edit", &text, ImVec2(w, h),
                                  ImGuiInputTextFlags_AllowTabInput | ImGuiInputTextFlags_CallbackAlways, editCb, &ed))
        changed = true;
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor(2);

    // Right-click menu, like other editors.
    if (ImGui::BeginPopupContextItem("##codectx"))
    {
        const ImGuiInputTextState* s = ImGui::GetInputTextState(editId);
        const bool sel = s && s->HasSelection();
        auto item = [&](const char* label, const char* keys, int act, int op = OpNone, bool enabled = true) {
            if (ImGui::MenuItem(label, keys, false, enabled))
            {
                g_menuReq = MenuRequest{};
                g_menuReq.id = editId;
                g_menuReq.act = act;
                g_menuReq.lineOp = op;
            }
        };
        item("Undo", "Ctrl+Z", ActUndo);
        item("Redo", "Ctrl+Y", ActRedo);
        ImGui::Separator();
        item(sel ? "Cut" : "Cut line", "Ctrl+X", ActCut);
        item(sel ? "Copy" : "Copy line", "Ctrl+C", ActCopy);
        const char* clip = ImGui::GetClipboardText();
        item("Paste", "Ctrl+V", ActPaste, OpNone, clip && *clip);
        item("Delete", "Del", ActDelete, OpNone, sel);
        item("Select all", "Ctrl+A", ActSelectAll);
        ImGui::Separator();
        item("Duplicate line", "Ctrl+D", ActLine, OpDuplicate);
        item("Delete line", "Ctrl+Shift+K", ActLine, OpDeleteLine);
        item("Move line up", "Alt+Up", ActLine, OpMoveUp);
        item("Move line down", "Alt+Down", ActLine, OpMoveDown);
        item("Toggle comment", "Ctrl+/", ActLine, OpComment);
        ImGui::EndPopup();
    }

    // ImGui's double-click selects up to the next space, so `500;` or `(200)` came with their punctuation.
    // Select just the name or number under the mouse instead, like other editors.
    if (ImGui::IsItemActive() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
        if (ImGuiInputTextState* st = ImGui::GetInputTextState(ImGui::GetItemID()))
        {
            const ImVec2 m = ImGui::GetIO().MousePos;
            const int row = (int)((m.y - origin.y) / lh);
            int at = 0;
            for (int r = 0; r < row && at < (int)text.size(); at++)
                if (text[at] == '\n') r++;
            float x = origin.x;
            while (at < (int)text.size() && text[at] != '\n')
            {
                x += ImGui::GetFont()->CalcTextSizeA(ImGui::GetFontSize(), FLT_MAX, 0.f, text.c_str() + at, text.c_str() + at + 1).x;
                if (m.x < x) break;
                at++;
            }
            auto word = [&](int i) { return i >= 0 && i < (int)text.size() && IsWordChar(text[i]); };
            if (word(at))
            {
                int a = at, b = at;
                while (word(a - 1)) a--;
                while (word(b)) b++;
                st->Stb->select_start = a;
                st->Stb->select_end = st->Stb->cursor = b;
            }
        }

    const bool active = ImGui::GetActiveID() == editId;
    ImGuiInputTextState* st = active ? ImGui::GetInputTextState(editId) : nullptr;
    const int cur = st ? ImClamp(st->GetCursorPos(), 0, (int)text.size()) : -1;

    // Completion list: opens while a name is being typed, follows the word, closes when the caret leaves it.
    if (lang == 0 && st)
    {
        if (g_comp.id != editId) // just clicked into this editor
        {
            g_comp = Completion{};
            g_comp.id = editId;
        }
        int ws = cur;
        while (ws > 0 && IsWordChar(text[ws - 1])) ws--;
        if (ed.done) g_comp.open = false;
        else if (escPressed && g_comp.open)
        {
            g_comp.open = false;
            g_comp.dismissedAt = ws;
        }
        else if (ws != g_comp.dismissedAt && ((changed && (typedWord || typedDot)) || (g_comp.open && changed)))
        {
            if (ws != g_comp.wordStart || typedWord) g_comp.sel = 0;
            g_comp.items = Candidates(text, ws, cur, assist);
            g_comp.open = !g_comp.items.empty();
        }
        else if (g_comp.open && (ws != g_comp.wordStart || (!changed && cur != g_comp.cur))) g_comp.open = false;
        if (ws != g_comp.dismissedAt) g_comp.dismissedAt = -1;
        g_comp.wordStart = ws;
        g_comp.cur = cur;
        if (g_comp.open) g_comp.sel = ImClamp(g_comp.sel, 0, (int)g_comp.items.size() - 1);
    }
    else if (!active && g_comp.id == editId) g_comp.open = false;
    // Esc with no list open: leave the editor, keeping the text as it is.
    if (escPressed && !listOpen && active) ImGui::ClearActiveID();

    // Matching bracket next to the caret: box both.
    if (st)
    {
        int a, b;
        if (MatchBracket(text, cur, a, b))
            for (int at : { a, b })
            {
                int row;
                float x;
                PosOf(text, at, row, x);
                const float cw = ImGui::GetFont()->CalcTextSizeA(ImGui::GetFontSize(), FLT_MAX, 0.f, text.c_str() + at, text.c_str() + at + 1).x;
                const ImVec2 p0(origin.x + x - 1.f, origin.y + row * lh), p1(origin.x + x + cw + 1.f, origin.y + (row + 1) * lh);
                dl->AddRectFilled(p0, p1, IM_COL32(255, 255, 255, 22));
                dl->AddRect(p0, p1, IM_COL32(255, 255, 255, 90));
            }
    }

    // Line numbers in a gutter that stays put when scrolling sideways.
    int caretRow = -1;
    float caretX = 0.f;
    if (st) PosOf(text, cur, caretRow, caretX);
    {
        const ImVec2 wp = ImGui::GetWindowPos();
        const float gx0 = wp.x, gx1 = wp.x + ImGui::GetStyle().WindowPadding.x + gutterW - digitW;
        dl->AddRectFilled(ImVec2(gx0, wp.y), ImVec2(gx1, wp.y + ImGui::GetWindowHeight()),
                          ImGui::GetColorU32(ImGuiCol_WindowBg, 0.97f));
        const int first = ImMax(0, (int)((wp.y - origin.y) / lh));
        const int last = ImMin(lineCount - 1, (int)((wp.y + ImGui::GetWindowHeight() - origin.y) / lh) + 1);
        char num[16];
        for (int i = first; i <= last; i++)
        {
            snprintf(num, sizeof(num), "%d", i + 1);
            const float nw = ImGui::GetFont()->CalcTextSizeA(ImGui::GetFontSize(), FLT_MAX, 0.f, num).x;
            const bool here = i == caretRow || i + 1 == markLine;
            const ImU32 col = i + 1 == markLine ? IM_COL32(235, 120, 120, 255)
                              : here           ? ImGui::GetColorU32(ImGuiCol_Text, 0.85f)
                                               : ImGui::GetColorU32(ImGuiCol_TextDisabled, 0.75f);
            dl->AddText(ImVec2(gx1 - digitW * 0.75f - nw, origin.y + i * lh), col, num);
        }
    }

    // Draw our own caret where the cursor is (the transparent text hides ImGui's).
    const ImVec2 caret(origin.x + caretX, origin.y + caretRow * lh);
    if (st && fmodf((float)ImGui::GetTime(), 1.0f) < 0.6f)
        dl->AddLine(caret, ImVec2(caret.x, caret.y + lh), ImGui::GetColorU32(ImGuiCol_Text));

    // The list itself, under the caret.
    if (st && g_comp.id == editId && g_comp.open && lang == 0)
    {
        ImGui::SetNextWindowPos(ImVec2(caret.x, caret.y + lh + 2.f));
        if (ImGui::BeginTooltip())
        {
            const int n = (int)g_comp.items.size();
            const int shown = ImMin(n, 9);
            const int firstItem = ImClamp(g_comp.sel - shown / 2, 0, n - shown);
            for (int i = firstItem; i < firstItem + shown; i++)
            {
                const Syntax::CodeWord& it = g_comp.items[i];
                if (i == g_comp.sel)
                {
                    const ImVec2 p = ImGui::GetCursorScreenPos();
                    ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(p.x - 4.f, p.y), ImVec2(p.x + 4000.f, p.y + lh),
                                                              ImGui::GetColorU32(ImGuiCol_Header));
                }
                ImGui::TextColored(Syntax::WordColor(it.kind), "%s", it.text.c_str());
                if (!it.detail.empty())
                {
                    ImGui::SameLine(0.f, digitW * 2.f);
                    ImGui::TextDisabled("%s", it.detail.c_str());
                }
            }
            const std::string& from = g_comp.items[g_comp.sel].source;
            if (n > shown || !from.empty())
            {
                std::string line = n > shown ? std::to_string(n - shown) + " more" : "";
                if (!from.empty()) line += (line.empty() ? "" : "   ") + std::string("from ") + from;
                ImGui::TextDisabled("%s", line.c_str());
            }
            ImGui::TextDisabled("Tab / Enter insert   Up / Down choose   Esc close");
            if (assist && !assist->headerStatus.empty()) ImGui::TextDisabled("#includes: %s", assist->headerStatus.c_str());
            ImGui::EndTooltip();
        }
    }
    // Hover help for the line under the mouse (e.g. what a HOOK's address disassembles to).
    else if (assist && assist->hover && ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows) && !ImGui::IsMouseDown(0))
    {
        const ImVec2 m = ImGui::GetIO().MousePos;
        const int row = (int)floorf((m.y - origin.y) / lh);
        if (m.x >= origin.x && row >= 0 && row < lineCount)
        {
            size_t at = 0;
            for (int r = 0; r < row; r++) at = text.find('\n', at) + 1;
            const size_t end = text.find('\n', at);
            const std::string line = text.substr(at, end == std::string::npos ? std::string::npos : end - at);
            const std::string tip = assist->hover(line);
            if (!tip.empty())
            {
                ImGui::BeginTooltip();
                ImGui::TextUnformatted(tip.c_str());
                ImGui::EndTooltip();
            }
        }
    }

    // The content-sized InputTextMultiline has no scroll of its own and swallows the wheel, so drive
    // this child's scroll ourselves when the pointer is over the editor.
    if (ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows))
    {
        float wheelY = ImGui::GetIO().MouseWheel;
        float wheelX = ImGui::GetIO().MouseWheelH;
        if (wheelY != 0.0f && ImGui::GetScrollMaxY() > 0.0f)
            ImGui::SetScrollY(ImClamp(ImGui::GetScrollY() - wheelY * lh * 3.0f, 0.0f, ImGui::GetScrollMaxY()));
        if (wheelX != 0.0f && ImGui::GetScrollMaxX() > 0.0f)
            ImGui::SetScrollX(ImClamp(ImGui::GetScrollX() - wheelX * lh * 3.0f, 0.0f, ImGui::GetScrollMaxX()));
    }

    if (mono) ImGui::PopFont();
    ImGui::EndChild();
    ImGui::PopStyleVar();
    return changed;
}
} // namespace Glass
