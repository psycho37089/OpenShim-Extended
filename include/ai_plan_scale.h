#pragma once

// ai_plan_scale.h
// BZR Open Shim - [Gameplay] AIPlanScale (single-player only): scales the AI's
// own construction plan amounts so its goals can sit past ten, exactly like the
// player's extended caps allow. See src/patches/ai_plan_scale.cpp for the
// evidence that the engine itself never caps the AI.

namespace BZROpenShim
{
    namespace AiPlanScale
    {
        // Called from the per-frame shim tick; internally throttled to 500 ms
        // and inert unless [Gameplay] AIPlanScale > 1 in a single-player game.
        void Tick();

        // A new mission (or a new AI plan) builds a fresh account table; the
        // remembered original amounts belong to the previous one.
        void ResetForSessionChange();

        // Applies [Gameplay] AIPlanScale: 1 = stock (off), 2..10 = multiplier.
        void Configure(int scale, bool enabled);

        // The settings row's apply path: re-read the key and rescale live.
        void RequestReload();
    }
}
