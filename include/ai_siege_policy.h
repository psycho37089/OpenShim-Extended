// ai_siege_policy.h
// BZR Open Shim - AI wishlist F2 (1.1.0.189): howitzer siege from the
// enemy/location memory (include/ai_memory_policy.h).
//
// An AI howitzer with no orders looks up the nearest remembered enemy
// structure; inside kAttackRange it attacks it, farther out it drives to a
// firing position (kStandoffRange from the target, on its own side) - the
// helpers here propose the candidate positions in preference order and the
// glue validates each one with the engine plan probe (unreachable / blocked
// candidates are skipped, so a walled-off or island target is either stormed
// from a reachable angle or left alone). Pure rules, no engine calls.
#pragma once

#include <cmath>

namespace BZROpenShim
{
    namespace AiSiegePolicy
    {
        // Howitzer shell reach (1.1.0.234): the shell leaves at shotSpeed 75
        // and falls under the game's 4.9 half-gravity, so v^2/(2g) = 574 m -
        // exactly what the CR skirmish AI (aiCore HowitzerManager) reads as the
        // howitzer range: it stands at 0.8 x range (459 m) and opens fire up
        // to 0.9-1.0 x range (516-574 m). The shipped rangeScan of 400 m is
        // only the target scan radius - the 1.1.0.189 380 m attack range came
        // from it and left the player's auto-firing howitzers out-ranged.
        constexpr float kShellReach = 575.0f;
        constexpr float kAttackRange = 560.0f;      // inside the shell reach
        constexpr float kStandoffRange = 450.0f;    // like aiCore's 0.8 x reach
        constexpr float kMaxSearchRange = 800.0f;   // memory search radius from the howitzer
        constexpr float kArriveRadius = 12.0f;      // at the firing position
        constexpr int kMaxCandidates = 15;

        struct Candidate
        {
            float x;
            float z;
            float dist; // to the target, m
        };

        // 1.1.0.269 (user 2026-12-28: "the enemy destroyed mine even though i
        // was deployed first"): the reach is NOT a flat 574 m. The engine's
        // own lob solver (CalculateArc, 1.5 0x00532700) uses g = 9.8 with
        // shotSpeed 75: the discriminant (v^2 - g*dy)^2 - g^2 (h^2 + dy^2)
        // must stay >= 0, so a target 10 m HIGHER drops the reach to 563.9 m
        // and 20 m higher to 553.6 m. Live 1.1.0.268: the player's deployed
        // battery was ordered counter-battery on an enemy howitzer at
        // 573-575 m (the 575 m flat cap) and never damaged it, while the
        // enemy closed to 539 m and killed ours. kShellReachMargin keeps a
        // 2 % margin off the degenerate 45 degree solution.
        constexpr float kShellSpeed = 75.0f;
        constexpr float kShellGravity = 9.8f;
        constexpr float kShellReachMargin = 0.98f;

        inline float ShellMaxRange(float heightDelta)
        {
            const float v2 = kShellSpeed * kShellSpeed;
            const float d = v2 - kShellGravity * heightDelta;
            const float h2 = (d * d) / (kShellGravity * kShellGravity) - heightDelta * heightDelta;
            if (h2 <= 0.0f)
                return 0.0f;
            return std::sqrt(h2);
        }

        inline bool ShellCanReach(float horizontalDist, float heightDelta)
        {
            return horizontalDist <= ShellMaxRange(heightDelta) * kShellReachMargin;
        }

        inline bool CanAttackFrom(float dist)
        {
            return dist <= kAttackRange;
        }

        // Firing positions around (tx, tz): the direct line toward the
        // howitzer first, then rotated +-20 / +-40 degrees, at three
        // distances (standoff, 15% shorter, 15% longer). The howitzer's own
        // position is the preferred side (it approaches from where it is).
        inline int CandidateWaypoints(float tx, float tz, float fromX, float fromZ, Candidate* out, int cap)
        {
            if (!out || cap <= 0)
                return 0;
            float dx = fromX - tx;
            float dz = fromZ - tz;
            float len = std::sqrt(dx * dx + dz * dz);
            if (!(len > 0.001f))
            {
                dx = 1.0f;
                dz = 0.0f;
                len = 1.0f;
            }
            dx /= len;
            dz /= len;
            static const float kAngles[5] = { 0.0f, -20.0f, 20.0f, -40.0f, 40.0f };
            static const float kScale[3] = { 1.0f, 0.85f, 1.15f };
            int n = 0;
            for (int s = 0; s < 3 && n < cap; ++s)
            {
                const float d = kStandoffRange * kScale[s];
                for (int a = 0; a < 5 && n < cap; ++a)
                {
                    const float rad = kAngles[a] * 0.017453292519943295f;
                    const float c = std::cos(rad);
                    const float sn = std::sin(rad);
                    Candidate& cand = out[n++];
                    cand.x = tx + (dx * c - dz * sn) * d;
                    cand.z = tz + (dx * sn + dz * c) * d;
                    cand.dist = d;
                }
            }
            return n;
        }
    }
}
