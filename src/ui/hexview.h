#pragma once
#include "core/target.h"
#include "code/tracer.h"
#include "core/values.h"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

struct ImFont;

class HexView
{
public:
    void Draw(const char* title, bool* open, Process& proc);
    void GoTo(uint64_t address, bool pushHistory = true);
    void FocusEdit(uint64_t address, uint64_t selectLen); // byte-edit mode, cursor + region highlighted
    void FocusDisasm(uint64_t address);                   // instruction view at address (for assembling)
    uint64_t Cursor() const { return m_cursor; }
    // Instruction view: the instructions picked with click + shift-click. home is the first one clicked,
    // first / last the lowest and highest picked instruction starts. False when only one is picked.
    bool CodeRange(uint64_t& home, uint64_t& first, uint64_t& last) const
    {
        if (!m_disasm || m_cursor == m_selAnchor) return false;
        home = m_selAnchor;
        first = SelMin();
        last = SelMax();
        return true;
    }
    // Saved with the app's settings.
    bool* DisasmSetting() { return &m_disasm; }
    int* BytesPerRowSetting() { return &m_bytesPerRow; }
    int* WheelLinesSetting() { return &m_wheelLines; }     // rows / instructions per wheel notch
    int* ChangeFadeSetting() { return &m_changeFadeMs; }   // how long a changed byte stays lit

    // Callback the host app installs so "Add to address list" works from here.
    std::function<void(uint64_t, ValueType)> onAddToList;
    std::function<void(const std::string&)> onLog;
    std::function<void(uint64_t, int, TraceKind)> onFindAccess;
    std::function<void()> onRequestAttach; // the empty state's "Attach to process" button
    std::function<void(uint64_t, int)> drawToolsMenu; // data right-click items (dissect, graph, trace, ...)
    std::function<void(uint64_t, const char*)> drawCodeMenu;       // code right-click items (trace, decompile, hooks, detours...)
    // Install a larger assembled instruction via a trampoline cave (returns false + a reason on
    // failure, a short status on success). Set by the host; when unset, growth overwrites in place.
    std::function<bool(uint64_t, const std::vector<uint8_t>&, std::string&)> onAssembleHook;
    ImFont* monoFont = nullptr;

private:
    void DrawToolbar(Process& proc);
    void DrawBytes(Process& proc);
    void DrawDisasm(Process& proc);
    uint64_t PrevInstr(Process& proc, uint64_t addr);
    void DrawInspector(Process& proc);
    void DrawContextMenu(Process& proc);
    void HandleKeyboard(Process& proc, int visibleRows);
    void MoveCursor(int64_t delta, bool extend, int visibleRows);
    void EnsureVisible(int visibleRows);
    void WriteByte(Process& proc, uint64_t addr, uint8_t v);
    uint64_t SelMin() const { return m_selAnchor < m_cursor ? m_selAnchor : m_cursor; }
    uint64_t SelMax() const { return m_selAnchor < m_cursor ? m_cursor : m_selAnchor; }

    uint64_t m_top = 0;
    float m_wheel = 0.f; // fractional wheel movement (touchpads, smooth wheels) not yet applied
    uint64_t m_cursor = 0;
    uint64_t m_selAnchor = 0;
    int m_bytesPerRow = 16;
    bool m_disasm = false;
    int m_wheelLines = 3;
    int m_changeFadeMs = 1500;
    // Disassembly: m_top is the target instruction; back it up a few whole instructions for context
    // on the next draw (it needs the process, which GoTo doesn't have).
    bool m_syncTop = false;
    char m_asmInput[512] = "";
    std::string m_asmStatus;
    bool m_asmBig = false;          // the larger multi-line assembler editor is open
    std::string m_asmBigText;       // its contents (one instruction per line)
    bool m_refocusAsm = false; // keep the assembler box focused after an Enter
    struct AsmUndo
    {
        uint64_t address;
        std::vector<uint8_t> original; // bytes that were there before the write
        std::string what;
    };
    std::vector<AsmUndo> m_asmUndo;      // in-place writes, newest last
    std::vector<std::string> m_asmHistory; // assembled lines, newest last (Up/Down in the box)
    int m_asmHistPos = -1;
    int m_nibble = 0;
    bool m_asciiFocus = false;
    bool m_dragging = false;
    bool m_focusAddress = false;

    std::vector<uint64_t> m_back, m_fwd;
    char m_addrInput[256] = "";
    std::string m_addrError;

    // Data for the visible window and change highlighting.
    std::vector<uint8_t> m_data, m_valid, m_prev;
    std::vector<float> m_changeTime;
    uint64_t m_prevTop = ~0ull;
    size_t m_prevSize = 0;

    int m_inspectorEditRow = -1;
    char m_inspectorBuf[16][128] = {};
};
