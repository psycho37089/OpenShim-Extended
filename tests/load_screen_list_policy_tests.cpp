#include "load_screen_list_policy.h"
#include "test_check.h"

#include <cstring>
#include <string>
#include <vector>

using namespace BZROpenShim::LoadListPolicy;
using OpenShimTest::Check;

static std::string Stems(const std::vector<SaveEntry>& entries)
{
    std::string out;
    for (const auto& e : entries)
    {
        if (!out.empty())
            out += ",";
        out += e.stem;
    }
    return out;
}

static SaveEntry E(const char* stem)
{
    return SaveEntry{ stem, stem };
}

int main()
{
    // ---- game slot parsing ----
    int number = -1;
    Check(ParseGameSlot("game1", number) && number == 1, "game1 is slot 1");
    Check(ParseGameSlot("game10", number) && number == 10, "game10 is slot 10");
    Check(ParseGameSlot("game11", number) && number == 11, "game11 is slot 11 (beyond the stock ten)");
    Check(ParseGameSlot("Game3", number) && number == 3, "case-insensitive prefix");
    Check(!ParseGameSlot("game0", number), "game0 is not a slot");
    Check(!ParseGameSlot("game", number), "bare game is not a slot");
    Check(!ParseGameSlot("gamex", number), "gamex is not a slot");
    Check(!ParseGameSlot("game1x", number), "trailing garbage is not a slot");
    Check(!ParseGameSlot("agame1", number), "wrong prefix is not a slot");
    Check(!ParseGameSlot("game-1", number), "negative is not a slot");
    Check(!ParseGameSlot("game99999999", number), "absurd slot number is refused");

    Check(IsAutoStem("auto") && IsAutoStem("auto2") && !IsAutoStem("auto3"), "auto stems");
    Check(IsQuickStem("quick") && !IsQuickStem("quick2"), "quick stem");

    // ---- ordering: gameN numeric, others alphabetical, auto then quick last ----
    {
        std::vector<SaveEntry> files = { E("quick"), E("game10"), E("auto"), E("game2"), E("game1"), E("zeta"),
                                         E("alpha"), E("auto2"), E("game3") };
        const auto ordered = Order(files);
        Check(Stems(ordered) == "game1,game2,game3,game10,alpha,zeta,auto,auto2,quick",
              "game slots numeric, other saves alphabetical, auto/auto2, quick last");
        Check(files[0].stem == "quick", "Order does not reorder its input");
    }
    {
        const auto ordered = Order({ E("game1"), E("game2") });
        Check(Stems(ordered) == "game1,game2", "two game slots keep numeric order");
    }
    {
        auto ordered = Order({});
        Check(ordered.empty(), "empty list stays empty");
    }

    // ---- row grid and scrolling ----
    Check(kVisibleRows == 12, "twelve visible rows (the stock screen's 10 + 2)");
    Check(kPinnedRow == 0, "the AutoSave pin is the first row");
    Check(kMinTotalRows == 40, "forty virtual rows");

    // Without an AutoSave the list behaves as before: twelve scroll rows.
    {
        const Layout none = BuildLayout(0);
        Check(none.pinnedIndex == -1 && none.visibleScrollRows == 12 && none.totalRows == kMinTotalRows,
              "no saves, no pin: twelve scroll rows spanning the empty list");
        Check(BuildLayout(-3).totalRows == kMinTotalRows, "negative count is treated as none");
        Check(BuildLayout(11).totalRows == kMinTotalRows, "eleven saves fills the top and leaves empty rows below");
        Check(BuildLayout(40).totalRows == 40, "forty saves = forty rows");
        Check(BuildLayout(57).totalRows == 57, "a longer save list grows the total");
        Check(BuildLayout(2, 9).pinnedIndex == -1, "a pinned index past the list is ignored");

        Check(MaxScroll(BuildLayout(40)) == 28, "40 rows, 12 visible -> 28 scroll steps");
        Check(MaxScroll(BuildLayout(12)) == 28, "a short save list still spans the 40 empty rows");
        Check(MaxScroll(BuildLayout(13)) == 28, "as does thirteen saves");
        {
            Layout fit;
            fit.visibleScrollRows = 12;
            fit.totalRows = 12;
            Check(MaxScroll(fit) == 0, "a window that fits does not scroll");
            fit.totalRows = 13;
            Check(MaxScroll(fit) == 1, "13 window rows with 12 visible scrolls by one");
        }
        Check(ClampScroll(-5, BuildLayout(40)) == 0, "scroll below zero clamps to zero");
        Check(ClampScroll(100, BuildLayout(40)) == 28, "scroll past the end clamps to the last window");
        Check(ClampScroll(5, BuildLayout(40)) == 5, "scroll in range is kept");

        const Layout three = BuildLayout(3);
        Check(SaveIndexAtRow(0, 0, three) == 0, "row 0 shows save 0");
        Check(SaveIndexAtRow(2, 0, three) == 2, "row 2 shows save 2");
        Check(SaveIndexAtRow(3, 0, three) == -1, "row 3 is empty space once the saves end");
        Check(SaveIndexAtRow(11, 0, three) == -1, "row 11 is empty space too");
        Check(SaveIndexAtRow(0, 2, three) == 2, "scrolled by two, row 0 shows save 2");
        Check(SaveIndexAtRow(1, 2, three) == -1, "scrolled by two, row 1 is empty space");
        Check(SaveIndexAtRow(0, 28, three) == -1, "the last window (scroll 28 of 40 rows) is all empty with 3 saves");
        Check(SaveIndexAtRow(0, 28, BuildLayout(31)) == 28, "the last window shows save 28 when saves reach the bottom");
        Check(SaveIndexAtRow(-1, 0, three) == -1, "negative row");
        Check(SaveIndexAtRow(12, 0, three) == -1, "row past the visible grid");
        Check(SaveIndexAtRow(0, -1, three) == -1, "negative scroll");
    }

    // Every save is reachable from some scroll position, and the window never
    // shows a save out of order or skips one.
    {
        bool allReached = true;
        for (int save = 0; save < 15; ++save)
        {
            bool reached = false;
            for (int s = 0; s <= 28; ++s)
                for (int r = 0; r < kVisibleRows; ++r)
                    if (SaveIndexAtRow(r, s, BuildLayout(15)) == save)
                        reached = true;
            allReached = allReached && reached;
        }
        Check(allReached, "scrolling reaches every save");
        Check(SaveIndexAtRow(11, 3, BuildLayout(15)) == 14, "fifteen saves: the last one is the last row once the list fits it");
        Check(SaveIndexAtRow(kVisibleRows - 1, MaxScroll(BuildLayout(40)), BuildLayout(40)) == 39,
              "the last save is the last row of the final window");
    }

    // ---- AutoSave pinned at the first slot ----
    {
        // Order: game1, game2, auto, quick -> auto sits at index 2.
        const auto ordered = Order({ E("quick"), E("auto"), E("game2"), E("game1") });
        Check(Stems(ordered) == "game1,game2,auto,quick", "ordering unchanged by the pin");
        const int pin = PinnedAutoIndex(ordered);
        Check(pin == 2, "the auto save is found in the ordered list");
        Check(PinnedAutoIndex(Order({ E("game1"), E("auto2"), E("game2") })) == 2, "auto2 is an auto save too");
        Check(PinnedAutoIndex(Order({ E("game1"), E("quick") })) == -1, "no auto save: nothing pinned");

        const Layout pinned = BuildLayout(4, pin);
        Check(pinned.pinnedIndex == 2 && pinned.visibleScrollRows == 11 && pinned.scrollCount == 3,
              "one row is spent on the pin: eleven scroll rows, three scroll entries");
        Check(pinned.totalRows == kMinTotalRows, "the window still spans the empty rows");
        Check(MaxScroll(pinned) == 29, "40 window rows, 11 scroll rows -> 29 scroll steps");

        // Row 0 is the AutoSave; the rows below it walk the saves around the pin.
        Check(SaveIndexAtRow(0, 0, pinned) == 2, "row 0 is the AutoSave");
        Check(SaveIndexAtRow(1, 0, pinned) == 0, "row 1 is the first save (window skips the pin)");
        Check(SaveIndexAtRow(2, 0, pinned) == 1, "row 2 is the second save");
        Check(SaveIndexAtRow(3, 0, pinned) == 3, "row 3 continues past the pinned index (quick)");
        Check(SaveIndexAtRow(4, 0, pinned) == -1, "row 4 is empty space once the saves end");
        Check(SaveIndexAtRow(11, 0, pinned) == -1, "row 11 is empty space too");

        // Scrolling moves only the window; the AutoSave stays on the first slot.
        bool pinStatic = true;
        bool noDuplicates = true;
        for (int s = 0; s <= MaxScroll(pinned); ++s)
        {
            if (SaveIndexAtRow(0, s, pinned) != 2)
                pinStatic = false;
            bool seen[4] = { false, false, false, false };
            for (int r = 1; r < kVisibleRows; ++r)
            {
                const int idx = SaveIndexAtRow(r, s, pinned);
                if (idx == 2)
                    noDuplicates = false;  // the pinned save must never appear twice
                if (idx >= 0)
                {
                    if (seen[idx])
                        noDuplicates = false;
                    seen[idx] = true;
                }
            }
        }
        Check(pinStatic, "the AutoSave stays on row 0 at every scroll position");
        Check(noDuplicates, "the AutoSave never appears in the scrolling window");
        Check(SaveIndexAtRow(1, 1, pinned) == 1, "scroll 1: row 1 is the second save");
        Check(SaveIndexAtRow(2, 1, pinned) == 3, "scroll 1: row 2 is quick");
        Check(SaveIndexAtRow(3, 1, pinned) == -1, "scroll 1: row 3 is empty space");

        // Every save still reachable, pinned or not.
        bool reachedAll = true;
        for (int save = 0; save < 4; ++save)
        {
            bool reached = false;
            for (int s = 0; s <= MaxScroll(pinned); ++s)
                for (int r = 0; r < kVisibleRows; ++r)
                    if (SaveIndexAtRow(r, s, pinned) == save)
                        reached = true;
            reachedAll = reachedAll && reached;
        }
        Check(reachedAll, "scrolling reaches every save with the pin in place");

        // Pin first in the list (index 0): the window starts at save 1.
        const Layout pinFirst = BuildLayout(3, 0);
        Check(SaveIndexAtRow(0, 0, pinFirst) == 0, "pin 0 sits on row 0");
        Check(SaveIndexAtRow(1, 0, pinFirst) == 1, "with the pin first the window starts at save 1");
        Check(SaveIndexAtRow(2, 0, pinFirst) == 2, "then save 2");
        Check(SaveIndexAtRow(3, 0, pinFirst) == -1, "then empty space");
    }

    // ---- delete confirmation ----
    {
        int pending = -1;
        unsigned long long at = 0;
        Check(!ConfirmDelete(pending, at, 4, 1000), "first click arms the row");
        Check(pending == 4 && at == 1000, "armed row recorded");
        Check(ConfirmDelete(pending, at, 4, 2000), "second click inside the window confirms");
        Check(pending == -1, "the confirmation clears the pending row");
        Check(!ConfirmDelete(pending, at, 4, 3000), "after a delete the next click arms again");

        pending = -1;
        at = 0;
        Check(!ConfirmDelete(pending, at, 4, 1000), "arm row 4");
        Check(!ConfirmDelete(pending, at, 4, 1000 + kDeleteConfirmWindowMs + 1), "a slow second click re-arms, never deletes");
        Check(pending == 4, "re-armed on the same row");
        Check(ConfirmDelete(pending, at, 4, 1000 + kDeleteConfirmWindowMs + 1 + 100), "then a quick click confirms");

        pending = -1;
        at = 0;
        Check(!ConfirmDelete(pending, at, 1, 100), "arm row 1");
        Check(!ConfirmDelete(pending, at, 2, 200), "clicking another row's Delete switches the arm");
        Check(pending == 2, "row 2 is now armed");
        Check(!ConfirmDelete(pending, at, 1, 300), "row 1's old arm was dropped");
        Check(pending == 1, "row 1 armed again instead of deleting");
    }

    // ---- save header title sniffing ----
    {
        const std::string header = "version [1] =\r\n2016\r\nbinarySave [1] =\r\ntrue\r\n";
        std::string raw = header;
        raw += std::string("\x02\xff\x10\x00multst34.bzn\x00\x00\x00\x00\x04\xe0\x04\x00", 22);
        raw += '\x01';
        raw += "multst34.bzn 12/24/2026 10:35:30 PM";
        raw += '\0';
        raw += " PM\0\0\0\0";
        const std::string title = ExtractTitle(reinterpret_cast<const unsigned char*>(raw.data()), raw.size());
        Check(title == "multst34.bzn 12/24/2026 10:35:30 PM", "the header title is found");
    }
    {
        const std::string raw = "version [1] =\r\n2016\r\nno title here\0";
        Check(ExtractTitle(reinterpret_cast<const unsigned char*>(raw.data()), raw.size()).empty(),
              "a header without a .bzn date string yields nothing");
    }
    Check(ExtractTitle(nullptr, 0).empty(), "null buffer yields nothing");
    {
        // Unterminated run: not a string yet.
        const std::string raw = "multst34.bzn 12/24/2026 10:35:30 PM";
        Check(ExtractTitle(reinterpret_cast<const unsigned char*>(raw.data()), raw.size()).empty(),
              "an unterminated run is not accepted");
    }

    // ---- fallback label ----
    Check(FormatFileTimeLabel("game11", 2026, 12, 24, 22, 35, 30) == "game11 12/24/2026 10:35:30 PM",
          "evening time is PM");
    Check(FormatFileTimeLabel("game11", 2026, 1, 2, 0, 5, 9) == "game11 01/02/2026 12:05:09 AM", "midnight is 12 AM");
    Check(FormatFileTimeLabel("game11", 2026, 1, 2, 12, 0, 0) == "game11 01/02/2026 12:00:00 PM", "noon is 12 PM");
    Check(FormatFileTimeLabel("game11", 2026, 1, 2, 11, 59, 59) == "game11 01/02/2026 11:59:59 AM", "late morning is AM");

    return OpenShimTest::ExitCode();
}
