#pragma once

// team_regen.h
// BZR Open Shim - [Gameplay] PilotRegen / ScrapRegen (single-player only).
//
// Both resources regenerate over time, up to the engine's own limits:
//   - pilots: each barracks adds pilots faster (seconds per pilot per
//     barracks, [Gameplay] PilotRegenSeconds);
//   - scrap: one scrap per [Gameplay] ScrapRegenSeconds per geyser the team's
//     recycler, factory or armory stands on (ScrapRegenGeyserRadius m).
// Every team is served, so the AI gets the same economy as the player.
// See src/patches/team_regen.cpp for the field layout and the engine calls.

namespace BZROpenShim
{
    namespace TeamRegen
    {
        // Called from the per-frame shim tick; internally throttled.
        void Tick();

        // The settings rows' apply path: re-read the keys and reset totals.
        void RequestReload();
    }
}
