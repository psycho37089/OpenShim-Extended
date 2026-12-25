#pragma once
// load_screen_list_policy.h
// BZR Open Shim - pure model behind the Load Saved Game screen's scrollable
// save list (src/patches/load_screen_list.cpp).
//
// The stock screen (cUI_Load, shell screen 0x11) builds ten fixed save rows
// (game1.sav .. game10.sav) at x=135, y=180+68*i, 1100x58 in the shell's
// 1440x1080 design space; OpenShim used to append AutoSave/QuickSave as two
// more rows. The list here drives twelve visible rows from Save\*.sav:
// the saves sit at the top in file order and the rows below them are empty,
// so scrolling down walks past the last save into empty space. Total rows is
// kMinTotalRows or the save count, whichever is larger.
//
// Everything the screen shows is decided here so it can be tested without
// the game: ordering, the row grid, scroll clamping and the two-click delete
// confirmation.

#include <cstddef>
#include <cstdio>
#include <string>
#include <vector>

namespace BZROpenShim::LoadListPolicy
{
    // Rows that fit the stock screen: y = 180 + 68*r, h 58 -> row 11 ends at
    // 986 of the 1080 design height (12 was the most the screen ever showed:
    // 10 stock rows + the two injected AutoSave/QuickSave rows).
    inline constexpr int kVisibleRows = 12;

    // Virtual rows the list spans: saves first, then empty rows ("empty space
    // the lower you go"). A longer save list grows the total.
    inline constexpr int kMinTotalRows = 40;

    // A Delete click arms the row; a second click on the same row within this
    // window removes the file. A slower second click re-arms instead.
    inline constexpr unsigned long long kDeleteConfirmWindowMs = 5000;

    struct SaveEntry
    {
        std::string stem;   // file name without ".sav" ("game3", "auto", "quick")
        std::string label;  // row text
    };

    // gameN: "game" followed by a positive decimal number (game1, game2,
    // ..., game10, game11 - the stock slots stop at 10, files need not).
    inline bool ParseGameSlot(const std::string& stem, int& number)
    {
        number = 0;
        if (stem.size() < 5)
            return false;
        if ((stem[0] | 0x20) != 'g' || (stem[1] | 0x20) != 'a' || (stem[2] | 0x20) != 'm' || (stem[3] | 0x20) != 'e')
            return false;
        int value = 0;
        for (size_t i = 4; i < stem.size(); ++i)
        {
            const char c = stem[i];
            if (c < '0' || c > '9')
                return false;
            if (value > 100000)
                return false;
            value = value * 10 + (c - '0');
        }
        if (value <= 0)
            return false;
        number = value;
        return true;
    }

    // The injected AutoSave slots (auto.sav, legacy auto2.sav) and QuickSave
    // (quick.sav): shown after the game slots, QuickSave last.
    inline bool IsAutoStem(const std::string& stem)
    {
        return stem == "auto" || stem == "auto2";
    }

    inline bool IsQuickStem(const std::string& stem)
    {
        return stem == "quick";
    }

    namespace Detail
    {
        inline int CaseFold(char c)
        {
            return (c >= 'A' && c <= 'Z') ? (c - 'A' + 'a') : static_cast<unsigned char>(c);
        }

        inline int CompareNoCase(const std::string& a, const std::string& b)
        {
            const size_t n = a.size() < b.size() ? a.size() : b.size();
            for (size_t i = 0; i < n; ++i)
            {
                const int ca = CaseFold(a[i]);
                const int cb = CaseFold(b[i]);
                if (ca != cb)
                    return ca < cb ? -1 : 1;
            }
            if (a.size() == b.size())
                return 0;
            return a.size() < b.size() ? -1 : 1;
        }

        // 0 = game slot, 1 = any other *.sav, 2 = auto/auto2, 3 = quick.
        inline int Rank(const std::string& stem)
        {
            int number = 0;
            if (ParseGameSlot(stem, number))
                return 0;
            if (IsQuickStem(stem))
                return 3;
            if (IsAutoStem(stem))
                return 2;
            return 1;
        }
    }

    // List order: gameN by slot number (game2 before game10), then any other
    // *.sav alphabetically (case-insensitive), then auto/auto2, then quick.
    inline std::vector<SaveEntry> Order(const std::vector<SaveEntry>& files)
    {
        std::vector<SaveEntry> out = files;
        for (size_t i = 1; i < out.size(); ++i)
        {
            const SaveEntry key = out[i];
            size_t j = i;
            while (j > 0)
            {
                const SaveEntry& prev = out[j - 1];
                const int ra = Detail::Rank(key.stem);
                const int rb = Detail::Rank(prev.stem);
                bool after = false;
                if (ra != rb)
                {
                    after = ra < rb;
                }
                else if (ra == 0)
                {
                    int na = 0, nb = 0;
                    ParseGameSlot(key.stem, na);
                    ParseGameSlot(prev.stem, nb);
                    after = na < nb || (na == nb && Detail::CompareNoCase(key.stem, prev.stem) < 0);
                }
                else
                {
                    after = Detail::CompareNoCase(key.stem, prev.stem) < 0;
                }
                if (!after)
                    break;
                out[j] = out[j - 1];
                --j;
            }
            out[j] = key;
        }
        return out;
    }

    // Rows the list spans: the saves, plus empty rows below them.
    inline int TotalRows(int saveCount)
    {
        if (saveCount < 0)
            saveCount = 0;
        return saveCount > kMinTotalRows ? saveCount : kMinTotalRows;
    }

    inline int MaxScroll(int totalRows, int visible = kVisibleRows)
    {
        if (visible < 1)
            visible = 1;
        const int maxScroll = totalRows - visible;
        return maxScroll > 0 ? maxScroll : 0;
    }

    inline int ClampScroll(int scroll, int totalRows, int visible = kVisibleRows)
    {
        const int maxScroll = MaxScroll(totalRows, visible);
        if (scroll < 0)
            return 0;
        return scroll > maxScroll ? maxScroll : scroll;
    }

    // The save shown at visible row `visibleRow` (0..visible-1) when the
    // window starts at `scroll`, or -1 for an empty row.
    inline int SaveIndexAtRow(int visibleRow, int scroll, int saveCount)
    {
        if (visibleRow < 0 || visibleRow >= kVisibleRows || scroll < 0)
            return -1;
        const int index = scroll + visibleRow;
        return index < saveCount ? index : -1;
    }

    // Two-click delete confirmation. Returns true (and clears the pending
    // row) when `row` was already armed no longer than `windowMs` ago;
    // otherwise arms `row` for the next click.
    inline bool ConfirmDelete(int& pendingRow, unsigned long long& armedAtMs, int row, unsigned long long nowMs,
                              unsigned long long windowMs = kDeleteConfirmWindowMs)
    {
        if (pendingRow == row && nowMs >= armedAtMs && nowMs - armedAtMs <= windowMs)
        {
            pendingRow = -1;
            armedAtMs = 0;
            return true;
        }
        pendingRow = row;
        armedAtMs = nowMs;
        return false;
    }

    // The title the engine stores in a save's first bytes, e.g.
    // "multst34.bzn 12/24/2026 10:35:30 PM" - the first NUL-terminated
    // printable run that names a .bzn and carries a date and a time. Returns
    // "" when the header holds no such string.
    inline std::string ExtractTitle(const unsigned char* data, size_t len)
    {
        if (!data || len == 0)
            return {};
        size_t i = 0;
        while (i < len)
        {
            // A run of printable characters, ended by a NUL (or the buffer).
            size_t start = i;
            while (i < len && data[i] >= 32 && data[i] < 127)
                ++i;
            const size_t runLen = i - start;
            const bool terminated = i < len && data[i] == 0;
            if (terminated && runLen >= 8 && runLen <= 120)
            {
                const std::string run(reinterpret_cast<const char*>(data + start), runLen);
                std::string lower;
                lower.reserve(run.size());
                for (char c : run)
                    lower.push_back(static_cast<char>(Detail::CaseFold(c)));
                if (lower.find(".bzn ") != std::string::npos && lower.find('/') != std::string::npos &&
                    lower.find(':') != std::string::npos)
                    return run;
            }
            if (i < len)
                ++i;  // skip the terminator / the non-printable byte
        }
        return {};
    }

    // Fallback label when a save has neither a stock slot title nor a .label.txt:
    // "<stem> MM/DD/YYYY HH:MM:SS AM" (the stock title's date shape, 12-hour
    // clock). All inputs are the local calendar fields of the file time.
    inline std::string FormatFileTimeLabel(const std::string& stem, int year, int month, int day, int hour, int minute,
                                           int second)
    {
        int h12 = hour % 12;
        if (h12 == 0)
            h12 = 12;
        const char* meridiem = hour < 12 ? "AM" : "PM";
        char buffer[64] = {};
        std::snprintf(buffer, sizeof(buffer), "%s %02d/%02d/%04d %02d:%02d:%02d %s", stem.c_str(), month, day, year,
                      h12, minute, second, meridiem);
        return buffer;
    }
}
