#pragma once

// ai_commander.h
// BZR Open Shim - AI commander (single-player, [Gameplay] AiCommander = 1).
//
// M1 slice: per AI team, read the team's observed state (own objects by role,
// scrap, pilots, plan wants, enemies near the base), compute need factors
// (ai_commander_policy.h, difficulty profile from the skirmish AI difficulty
// rows) and apply them as the last writer over the plan wants through the
// AiPlanScale plan-wants service.
//
// See Docs/AI_INSTANT_ACTION_V2_DESIGN.md (sections 2.3, 4.3, 5) and
// Docs/AI_COMMANDER_M1_SPIKE.md (composition and single-writer rules).

namespace BZROpenShim
{
    namespace AiCommander
    {
        // Called from the per-frame shim tick, after AiPlanScale::Tick, so the
        // commander is the last writer over the want amounts. Inert unless
        // enabled and in a single-player session; internally throttled.
        void Tick();
    }
}
