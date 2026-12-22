#pragma once

// Rules for spreading a team's pod orders (Get Repair / Get Reload) across
// its armories (armory_spread.cpp).
//
// Stock: a unit's process commands the TEAM'S ARMORY SLOT
// (Team::GetSlot(team, 3) - one object) to launch the pod, so with several
// armories only the slot holder - the first one built - ever serves (live
// report 2026-12-22: "multiple armories and not all of them are
// replenishing like the first one made"). The spread retargets the one
// stock SetCommand(slotArmory, 10|11, unit) call to the nearest
// `armory`-labelled building of the unit's team when that is clearly closer.

#include <cstring>

namespace BZROpenShim
{
    namespace ArmorySpreadPolicy
    {
        // AiCommand ids for the pod orders (rts_commands_policy.h).
        constexpr int kCmdGetRepair = 10;
        constexpr int kCmdGetReload = 11;

        // The replacement armory must be at least 10% closer to the unit
        // than the stock one (ESTIMATE - no stock countervalue exists; keeps
        // equal-distance armories from fighting over every call).
        constexpr float kImproveMargin = 0.9f;

        inline bool IsPodOrder(int what)
        {
            return what == kCmdGetRepair || what == kCmdGetReload;
        }

        // The classLabel of the shipped armories (rts_commands.cpp service
        // scan: armory-labelled buildings, `avslf` and kin).
        inline bool LabelIsArmory(const char* label)
        {
            return label != nullptr && std::strcmp(label, "armory") == 0;
        }

        // Squared XZ distances from the unit: is the best candidate clearly
        // closer than the stock armory?
        inline bool BetterArmory(float bestDist2, float stockDist2)
        {
            return bestDist2 < stockDist2 * kImproveMargin * kImproveMargin;
        }
    }
}
