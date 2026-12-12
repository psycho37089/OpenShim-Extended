#pragma once

// ai_credit_resync.h
// BZR Open Shim - [Fixes] AiCreditResync (single-player only).
//
// Repairs the AI planner's private credit mirrors (team AI object +0xBC,
// +0xC0, +0xC4 - the first three plan accounts) when a long game leaves them
// below the team's real scrap. Scrap additions feed the mirrors and clamp at
// the team cap, while every build attempt debits the mirror even when the
// build fails, so a capped team can end up with mirror 0 and scrap full: the
// build list then never consumes a node (credit >= cost gate) and the whole
// AI goes silent - no builds, no orders, units frozen. The resync only ever
// raises a mirror to the scrap the team visibly owns, never lowers one, and
// leaves the real scrap untouched. See src/patches/ai_credit_resync.cpp.

namespace BZROpenShim
{
    namespace AiCreditResync
    {
        // Called from the per-frame shim tick; internally throttled.
        void Tick();
    }
}
