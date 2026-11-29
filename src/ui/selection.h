#pragma once
#include "imgui.h"

#include <algorithm>
#include <bit>
#include <cstdint>
#include <cstddef>
#include <vector>

// Explorer-style click handling shared by the lists: a click selects just that row, Ctrl+click
// toggles it, Shift+click selects the range from the last clicked row (Ctrl+Shift adds the range).
template <class IsSel, class SetSel>
void ClickSelect(int row, int count, int& anchor, IsSel isSel, SetSel setSel)
{
    const ImGuiIO& io = ImGui::GetIO();
    if (io.KeyShift && anchor >= 0 && anchor < count)
    {
        if (!io.KeyCtrl)
            for (int k = 0; k < count; k++) setSel(k, false);
        for (int k = std::min(anchor, row); k <= std::max(anchor, row); k++) setSel(k, true);
        return; // the anchor stays put so the range can be adjusted
    }
    if (io.KeyCtrl) setSel(row, !isSel(row));
    else
    {
        for (int k = 0; k < count; k++) setSel(k, false);
        setSel(row, true);
    }
    anchor = row;
}

// Per-row flags for a list that can hold millions of rows (scan results), one bit per row. Keeps a
// running count so "N selected" costs nothing per frame, and clears with a fill instead of a per-row loop.
class RowSelection
{
public:
    void Resize(size_t n)
    {
        if (m_rows == n) return;
        m_rows = n;
        m_bits.assign((n + 63) / 64, 0);
        m_bits.shrink_to_fit();
        m_count = 0;
        m_anchor = -1;
    }
    void Clear()
    {
        std::fill(m_bits.begin(), m_bits.end(), 0ull);
        m_count = 0;
        m_anchor = -1;
    }
    void SelectAll()
    {
        std::fill(m_bits.begin(), m_bits.end(), ~0ull);
        if (m_rows & 63) m_bits.back() = (1ull << (m_rows & 63)) - 1;
        m_count = m_rows;
    }
    bool Get(size_t i) const { return i < m_rows && (m_bits[i >> 6] >> (i & 63) & 1); }
    void Set(size_t i, bool on)
    {
        if (i >= m_rows || Get(i) == on) return;
        m_bits[i >> 6] ^= 1ull << (i & 63);
        if (on) m_count++;
        else m_count--;
    }
    // Same rules as ClickSelect.
    void Click(int row)
    {
        const ImGuiIO& io = ImGui::GetIO();
        if (io.KeyShift && m_anchor >= 0 && (size_t)m_anchor < m_rows)
        {
            const int anchor = m_anchor; // Clear() forgets it; the range keeps growing from the same row
            if (!io.KeyCtrl) Clear();
            for (int k = std::min(anchor, row); k <= std::max(anchor, row); k++) Set(k, true);
            m_anchor = anchor;
            return;
        }
        if (io.KeyCtrl) Set(row, !Get(row));
        else
        {
            Clear();
            Set(row, true);
        }
        m_anchor = row;
    }
    // Right-click on a row outside the selection makes it the selection, like Explorer.
    void SelectForContextMenu(int row)
    {
        if (Get(row)) return;
        Clear();
        Set(row, true);
        m_anchor = row;
    }
    size_t Count() const { return m_count; }
    template <class F> void ForEach(F f) const
    {
        if (!m_count) return;
        size_t seen = 0;
        for (size_t w = 0; w < m_bits.size() && seen < m_count; w++)
            for (uint64_t x = m_bits[w]; x; x &= x - 1, seen++) f(w * 64 + (size_t)std::countr_zero(x));
    }

private:
    std::vector<uint64_t> m_bits;
    size_t m_rows = 0;
    size_t m_count = 0;
    int m_anchor = -1;
};
