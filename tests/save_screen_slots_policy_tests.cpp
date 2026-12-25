#include "save_screen_slots_policy.h"
#include "test_check.h"

#include <string>
#include <vector>

using namespace BZROpenShim::SaveSlotsPolicy;
using OpenShimTest::Check;

int main()
{
    Check(kVisibleSaveRows == 10, "ten visible rows (the stock save screen's own)");
    Check(kMinSaveSlots == 40, "forty virtual slots at minimum");
    Check(kMaxSaveSlots == 127, "engine widen supports slots up to 127");

    Check(GameSlotNumber("game1") == 1 && GameSlotNumber("game10") == 10 && GameSlotNumber("game11") == 11,
          "gameN stems map to their slot number");
    Check(GameSlotNumber("Game10") == 10, "case-insensitive prefix");
    Check(GameSlotNumber("auto") == 0 && GameSlotNumber("quick") == 0, "auto/quick are not slots");
    Check(GameSlotNumber("game0") == 0 && GameSlotNumber("game") == 0 && GameSlotNumber("gamex") == 0,
          "invalid game stems are not slots");

    Check(HighestSaveSlot({}) == 0, "no saves: highest 0");
    Check(HighestSaveSlot({ "game2", "game10", "auto", "quick" }) == 10, "highest save is numeric");
    Check(HighestSaveSlot({ "game11", "game9" }) == 11, "game11 wins over game9");
    Check(HighestSaveSlot({ "game200" }) == 127, "highest is capped at the engine limit");

    Check(TotalSlots(0) == 40, "no saves: 40 empty slots");
    Check(TotalSlots(10) == 40, "ten saves: empty slots below them");
    Check(TotalSlots(40) == 40, "forty saves = forty slots");
    Check(TotalSlots(57) == 57, "saves past 40 grow the list");
    Check(TotalSlots(200) == 127, "list never grows past the engine slot limit");

    Check(MaxScroll(40) == 30, "40 slots with 10 visible: 30 scroll steps");
    Check(MaxScroll(10) == 0, "a list that fits does not scroll");
    Check(MaxScroll(11) == 1, "11 slots scrolls by one");
    Check(ClampScroll(-1, 40) == 0, "negative clamps to 0");
    Check(ClampScroll(99, 40) == 30, "past the end clamps");
    Check(ClampScroll(12, 40) == 12, "in range stays");

    // Row -> slot mapping over the window.
    Check(SlotAtRow(0, 0) == 1, "top row is slot 1 at scroll 0");
    Check(SlotAtRow(9, 0) == 10, "bottom row is slot 10 at scroll 0");
    Check(SlotAtRow(0, 1) == 2, "scroll 1: top row is slot 2");
    Check(SlotAtRow(9, 1) == 11, "scroll 1: bottom row is slot 11 - the first slot past the stock ten");
    Check(SlotAtRow(9, 10) == 20, "scroll 10: bottom row is slot 20");
    Check(SlotAtRow(9, 30) == 40, "final window ends at slot 40");
    Check(SlotAtRow(0, 30) == 31, "final window starts at slot 31");
    Check(SlotAtRow(-1, 0) == 0 && SlotAtRow(10, 0) == 0, "rows outside the grid");
    Check(SlotAtRow(0, -1) == 0, "negative scroll");

    {
        // Every slot 1..40 is reachable from some scroll position, and only
        // the slots inside the window are shown.
        bool all = true;
        for (int slot = 1; slot <= 40; ++slot)
        {
            bool found = false;
            for (int s = 0; s <= MaxScroll(TotalSlots(0)); ++s)
                for (int r = 0; r < kVisibleSaveRows; ++r)
                    if (SlotAtRow(r, s) == slot)
                        found = true;
            all = all && found;
        }
        Check(all, "scrolling reaches every slot");
    }

    Check(IsSaveableSlot(1) && IsSaveableSlot(127), "1..127 are saveable");
    Check(!IsSaveableSlot(0) && !IsSaveableSlot(128), "0 and 128 are not");

    return OpenShimTest::ExitCode();
}
