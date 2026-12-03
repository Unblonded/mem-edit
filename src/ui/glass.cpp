#include "ui/glass.h"

#include "ui/syntax.h"
#include "imgui_internal.h"
#include "misc/cpp/imgui_stdlib.h"
namespace ImStb
{
#include "imstb_textedit.h" // STB_TexteditState, for the double-click selection fix in CodeEditor
}

#include <cctype>
#include <cmath>
#include <cstring>
#include <string>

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

bool CodeEditor(const char* id, std::string& text, const ImVec2& size, int lang, ImFont* mono, int markLine,
                bool scrollToMark)
{
    bool changed = false;
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(6, 4));
    ImGui::BeginChild(id, size, ImGuiChildFlags_Borders, ImGuiWindowFlags_HorizontalScrollbar);
    if (mono) ImGui::PushFont(mono);

    ImVec2 origin = ImGui::GetCursorScreenPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (markLine > 0)
    {
        const float lh = ImGui::GetTextLineHeight();
        const float y = origin.y + (markLine - 1) * lh;
        const float x0 = ImGui::GetWindowPos().x, x1 = x0 + ImGui::GetWindowWidth() + ImGui::GetScrollMaxX();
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

    float availX = ImGui::GetContentRegionAvail().x;
    float availY = ImGui::GetContentRegionAvail().y;
    float w = ImMax(content.x + 24.0f, availX);
    float h = ImMax(content.y, availY);

    // Transparent text box over the coloured text: editing happens here, the glyphs are invisible.
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
    ImGui::SetCursorScreenPos(origin);
    // Auto-indent: Enter keeps the line's indentation (one level more after a `{` in C++), and a `}`
    // typed at the start of a line steps back a level.
    struct Indent
    {
        bool enter, brace;
        int lang;
    } ind{ ImGui::IsKeyPressed(ImGuiKey_Enter) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter), false, lang };
    for (ImWchar c : ImGui::GetIO().InputQueueCharacters) ind.brace |= c == '}';
    auto indentCb = [](ImGuiInputTextCallbackData* d) -> int {
        const Indent& in = *(const Indent*)d->UserData;
        if (d->EventFlag != ImGuiInputTextFlags_CallbackAlways || d->HasSelection()) return 0;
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
                                  ImGuiInputTextFlags_AllowTabInput | ImGuiInputTextFlags_CallbackAlways, indentCb, &ind))
        changed = true;
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor(2);

    // ImGui's double-click selects up to the next space, so `500;` or `(200)` came with their punctuation.
    // Select just the name or number under the mouse instead, like other editors.
    if (ImGui::IsItemActive() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
        if (ImGuiInputTextState* st = ImGui::GetInputTextState(ImGui::GetItemID()))
        {
            const ImVec2 m = ImGui::GetIO().MousePos;
            const int row = (int)((m.y - origin.y) / ImGui::GetTextLineHeight());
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
            auto word = [&](int i) { return i >= 0 && i < (int)text.size() && (isalnum((unsigned char)text[i]) || text[i] == '_'); };
            if (word(at))
            {
                int a = at, b = at;
                while (word(a - 1)) a--;
                while (word(b)) b++;
                st->Stb->select_start = a;
                st->Stb->select_end = st->Stb->cursor = b;
            }
        }

    // Draw our own caret where the cursor is (the transparent text hides ImGui's).
    if (ImGuiInputTextState* st = ImGui::GetInputTextState(ImGui::GetItemID()))
    {
        int cur = st->GetCursorPos();
        if (cur < 0) cur = 0;
        if (cur > (int)text.size()) cur = (int)text.size();
        int row = 0, lineStart = 0;
        for (int i = 0; i < cur; i++) if (text[i] == '\n') { row++; lineStart = i + 1; }
        float cx = origin.x + ImGui::GetFont()->CalcTextSizeA(ImGui::GetFontSize(), FLT_MAX, 0.f, text.c_str() + lineStart,
                                                            text.c_str() + cur).x;
        float cy = origin.y + row * ImGui::GetTextLineHeight();
        if (fmodf((float)ImGui::GetTime(), 1.0f) < 0.6f)
            dl->AddLine(ImVec2(cx, cy), ImVec2(cx, cy + ImGui::GetTextLineHeight()),
                        ImGui::GetColorU32(ImGuiCol_Text));
    }

    // The content-sized InputTextMultiline has no scroll of its own and swallows the wheel, so drive
    // this child's scroll ourselves when the pointer is over the editor.
    if (ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows))
    {
        float wheelY = ImGui::GetIO().MouseWheel;
        float wheelX = ImGui::GetIO().MouseWheelH;
        if (wheelY != 0.0f && ImGui::GetScrollMaxY() > 0.0f)
            ImGui::SetScrollY(ImClamp(ImGui::GetScrollY() - wheelY * ImGui::GetTextLineHeight() * 3.0f,
                                      0.0f, ImGui::GetScrollMaxY()));
        if (wheelX != 0.0f && ImGui::GetScrollMaxX() > 0.0f)
            ImGui::SetScrollX(ImClamp(ImGui::GetScrollX() - wheelX * ImGui::GetTextLineHeight() * 3.0f,
                                      0.0f, ImGui::GetScrollMaxX()));
    }

    if (mono) ImGui::PopFont();
    ImGui::EndChild();
    ImGui::PopStyleVar();
    return changed;
}
} // namespace Glass
