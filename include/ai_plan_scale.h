#pragma once

#include <cstdint>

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

        // The live multiplier (1 = stock). Read by the AI commander to compose
        // its need factors on the same base the scale pass writes.
        int CurrentScale();

        // --- Plan-wants service -------------------------------------------------
        // The AI commander adjusts wants through the same bookkeeping the scale
        // pass uses, so repeated ticks never compound and there is exactly one
        // writer per address (see Docs/AI_COMMANDER_M1_SPIKE.md). Until the
        // commander lands, these are only the shared machinery: the scale pass
        // itself walks through this visitor.

        struct PlanWant
        {
            int level;    // account index: 0 = economy, 1 = defense, 2 = offense, ...
            int classId;  // Prereq id of the item (small engine index)
            int type;     // 0 = NUMBER_TO_HAVE (amount at addr), 1 = NUMBER_TO_BUILD
            int* addr;    // the live amount in this team's parsed plan
        };

        // Visit the live plan wants of one AI team. The callback returns false
        // to stop early. Bounds-checked and self-contained; returns the number
        // of wants visited.
        int VisitTeamPlanWants(uint32_t teamAI, bool (*fn)(const PlanWant&, void*), void* ctx);

        // The .aip amount this address was parsed with, or -1 when unseen.
        int OriginalOf(int* addr);

        // Write a want through the shared original bookkeeping (the current
        // value is remembered as the original the first time this address is
        // written). Clamped to the module's cap. Callers re-apply each cycle;
        // the factor-based single-writer composition lands with the first
        // commander commit, exactly as the M1 spike describes.
        void WriteWant(int* addr, int value);
    }
}
