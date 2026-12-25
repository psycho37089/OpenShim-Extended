// ai_memory.h
// BZR Open Shim - AI wishlist F1: enemy / location memory.
//
// Per AI team, a fair-sight ledger of enemy objects seen near own objects
// (see include/ai_memory_policy.h for the rules). Recorded by Tick() on the
// per-frame shim tick (single-player, throttled to a 2 s scan); the wishlist
// features read it through the queries below. Kill switch
// OPENSHIM_DISABLE_AI_MEMORY. Logs under [AIMEM].
#pragma once

#include "ai_memory_policy.h"

#include <cstddef>

namespace BZROpenShim
{
    namespace AiMemory
    {
        // Per-frame shim tick (after AiCommander::Tick). Inert outside a
        // single-player session; scans every 2 s.
        void Tick();

        // Forgets every team's ledger (new mission / AI table change).
        void Reset();

        // Number of memories seen within freshMs of nowMs (DWORD ticks).
        int Count(int team, unsigned long long nowMs, unsigned long long freshMs);

        // Copies up to cap fresh entries; returns how many were copied.
        int Snapshot(int team, AiMemoryPolicy::Entry* out, int cap, unsigned long long nowMs,
                     unsigned long long freshMs);

        // Nearest remembered entry (any kind) within maxDist of (x, z).
        bool NearestEntry(int team, float x, float z, unsigned long long nowMs, unsigned long long freshMs,
                          float maxDist, float& outX, float& outZ, char* label, size_t labelSize,
                          bool* structure);

        // Nearest remembered structure (building / turret) within maxDist.
        bool NearestStructure(int team, float x, float z, unsigned long long nowMs,
                              unsigned long long freshMs, float maxDist, float& outX, float& outZ,
                              char* label, size_t labelSize);
    }
}
