#pragma once
// save_screen_slots_policy.h
// BZR Open Shim - pure model behind the scrollable slot list on the stock
// Save Game screen (cUI_Save, shell screen 0x11; src/patches/save_screen_slots.cpp).
//
// The stock screen builds ten fixed slot rows (game1.sav .. game10.sav) at
// x=135, y=400+60*i, 1100x55 in the 1440x1080 design space - ten rows is all
// that fits above the screen's bottom frame (it starts at ~1013). The shim
// keeps those ten row widgets and scrolls a window of virtual save slots over
// them: slot numbers 1..TotalSlots, existing saves first and the empty slots
// after them, so scrolling down reaches empty slots to save into (game11.sav
// and up - the engine slot helpers are widened to 127).
//
// Header-only so the mapping can be tested without the game.

#include <string>
#include <vector>

namespace BZROpenShim::SaveSlotsPolicy
{
    // Stock row grid: 10 rows, y = 400 + 60*r, h 55 -> row 9 ends at 995.
    inline constexpr int kVisibleSaveRows = 10;

    // Virtual slots the list spans at least: existing saves (gameN.sav) plus
    // empty slots below them.
    inline constexpr int kMinSaveSlots = 40;

    // The engine's slot range check (SaveSlotGame 0x004FDC80 and
    // DeleteSaveSlot 0x004FDF00, `cmp [ebp+8], 10`) is widened from 10 to 127
    // (imm8 0x0A -> 0x7F), which is the highest slot number a save can take.
    inline constexpr int kMaxSaveSlots = 127;

    // gameN stem -> slot number N, or 0 for any other *.sav name (auto, quick).
    inline int GameSlotNumber(const std::string& stem)
    {
        if (stem.size() < 5)
            return 0;
        if ((stem[0] | 0x20) != 'g' || (stem[1] | 0x20) != 'a' || (stem[2] | 0x20) != 'm' || (stem[3] | 0x20) != 'e')
            return 0;
        int value = 0;
        for (size_t i = 4; i < stem.size(); ++i)
        {
            const char c = stem[i];
            if (c < '0' || c > '9')
                return 0;
            if (value > 10000)
                return 0;
            value = value * 10 + (c - '0');
        }
        return value;
    }

    // Highest gameN slot among the Save folder's *.sav stems (0 when none).
    inline int HighestSaveSlot(const std::vector<std::string>& stems)
    {
        int highest = 0;
        for (const auto& stem : stems)
        {
            const int n = GameSlotNumber(stem);
            if (n > highest)
                highest = n;
        }
        return highest > kMaxSaveSlots ? kMaxSaveSlots : highest;
    }

    // Total virtual slots: at least kMinSaveSlots, more when saves reach past
    // it, never past kMaxSaveSlots.
    inline int TotalSlots(int highestSaveSlot)
    {
        int total = highestSaveSlot > kMinSaveSlots ? highestSaveSlot : kMinSaveSlots;
        if (total > kMaxSaveSlots)
            total = kMaxSaveSlots;
        return total;
    }

    inline int MaxScroll(int totalSlots)
    {
        const int maxScroll = totalSlots - kVisibleSaveRows;
        return maxScroll > 0 ? maxScroll : 0;
    }

    inline int ClampScroll(int scroll, int totalSlots)
    {
        if (scroll < 0)
            return 0;
        const int maxScroll = MaxScroll(totalSlots);
        return scroll > maxScroll ? maxScroll : scroll;
    }

    // The save slot (1-based) shown at visible row `row` (0..9) when the
    // window starts at `scroll`.
    inline int SlotAtRow(int row, int scroll)
    {
        if (row < 0 || row >= kVisibleSaveRows || scroll < 0)
            return 0;
        const int slot = scroll + row + 1;
        return slot <= kMaxSaveSlots ? slot : 0;
    }

    // Slot numbers the engine can write after the range widen.
    inline bool IsSaveableSlot(int slot)
    {
        return slot >= 1 && slot <= kMaxSaveSlots;
    }
}
