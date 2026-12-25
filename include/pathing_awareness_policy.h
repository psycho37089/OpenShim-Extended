// pathing_awareness_policy.h
// Pure decisions for the shim's pathing-awareness layer (1.1.0.180).
//
// The stock engine plans on a static terrain cell grid (blocked = materials
// 5/6) and knows nothing about the dynamic world: it will happily thread a
// straight BAD_PATH line through a building, a parked tank or a scrap heap and
// then wedge on it. The shim owns a 250 ms snapshot of every object and can
// issue orders, so this layer adds:
//   1. clearance-aware approach slots around a destination (the hull does not
//      fit through a footprint or a unit -> pick another open side);
//   2. a sidestep waypoint beside a blocker when a move order stalls
//      (generic unstick, not just scavengers/hunters);
//   3. a yield point that moves an idle friendly unit out of another unit's
//      lane;
//   4. target feasibility: candidates are scored with the engine's own plan
//      (FindPlanForObject, BAD_PATH rejected) in the glue.
//
// Engine-independent on purpose: unit-tested in
// tests/pathing_awareness_policy_tests.cpp.

#pragma once

#include <cmath>
#include <cstring>

namespace BZROpenShim
{
    namespace PathingAwarenessPolicy
    {
        // A dynamic obstacle seen in the snapshot: centre (x, z) and footprint
        // radius r in metres.
        struct Obstacle
        {
            float x, z, r;
        };

        struct Candidate
        {
            float x, z;
        };

        // Hull half-width + safety margin used for every clearance test (m).
        inline constexpr float kCraftClearance = 12.0f;
        // Extra breathing room a chosen point keeps from any obstacle (m).
        inline constexpr float kMinClearance = 6.0f;
        // Slots sampled around a destination per ring.
        inline constexpr int kRingSlots = 16;
        // Sidestep geometry (m): sideways offset and the largest look-ahead.
        inline constexpr float kDetourSide = 35.0f;
        inline constexpr float kDetourAheadMax = 30.0f;
        // Yield geometry (m): sideways push and forward bias for the blocker.
        inline constexpr float kYieldSide = 30.0f;
        inline constexpr float kYieldAhead = 8.0f;

        // Timings for the stall watch (glue passes millisecond stamps).
        inline constexpr unsigned long long kPathStallMs = 6000ull;
        inline constexpr unsigned long long kDetourResumeMs = 15000ull;
        inline constexpr float kArriveRadius = 8.0f;

        // Approximate footprint radii by classLabel (metres). Buildings are big
        // enough to matter; every other blocking object is a craft and uses
        // the craft clearance as its footprint.
        inline float FootprintRadius(const char* label)
        {
            if (!label)
                return 0.0f;
            struct Entry
            {
                const char* name;
                float r;
            };
            static const Entry kTable[] = {
                { "recycler", 48.0f },       { "factory", 42.0f },        { "armory", 38.0f },
                { "constructionrig", 34.0f }, { "barracks", 32.0f },      { "powerplant", 28.0f },
                { "silo", 28.0f },           { "supplydepot", 28.0f },    { "repairdepot", 28.0f },
                { "servicedepot", 28.0f },   { "comm", 24.0f },           { "hangar", 30.0f },
                { "turret", 18.0f },         { "turrettank", 18.0f },     { "howitzer", 18.0f },
                { "minelayer", 18.0f },
            };
            for (const Entry& e : kTable)
            {
                if (std::strcmp(label, e.name) == 0)
                    return e.r;
            }
            return kCraftClearance;
        }

        // World junk that never blocks a drive: scrap pieces, landed supply
        // pods, geysers, spawn markers, proximity triggers.
        inline bool IsBlockingLabel(const char* label)
        {
            if (!label || !label[0])
                return false;
            return std::strcmp(label, "scrap") != 0 && std::strcmp(label, "repairkit") != 0 &&
                   std::strcmp(label, "ammopack") != 0 && std::strcmp(label, "geyser") != 0 &&
                   std::strcmp(label, "spawnpnt") != 0 && std::strcmp(label, "proximity") != 0;
        }

        // True when a disk of `clearance` around (x, z) overlaps any obstacle.
        inline bool Overlaps(float x, float z, float clearance, const Obstacle* obs, int count)
        {
            for (int i = 0; i < count; ++i)
            {
                const float dx = obs[i].x - x;
                const float dz = obs[i].z - z;
                const float reach = obs[i].r + clearance;
                if (dx * dx + dz * dz < reach * reach)
                    return true;
            }
            return false;
        }

        inline bool PointClear(float x, float z, const Obstacle* obs, int count)
        {
            return !Overlaps(x, z, kMinClearance, obs, count);
        }

        inline float DistSq(float ax, float az, float bx, float bz)
        {
            const float dx = ax - bx;
            const float dz = az - bz;
            return dx * dx + dz * dz;
        }

        inline void SortByUnitDistance(Candidate* slots, int count, float ux, float uz)
        {
            for (int i = 1; i < count; ++i)
            {
                Candidate key = slots[i];
                const float keyD = DistSq(key.x, key.z, ux, uz);
                int j = i - 1;
                while (j >= 0 && DistSq(slots[j].x, slots[j].z, ux, uz) > keyD)
                {
                    slots[j + 1] = slots[j];
                    --j;
                }
                slots[j + 1] = key;
            }
        }

        // Layer 1: clearance-aware approach slots around (tx, tz), clear of
        // every obstacle, sorted by distance to the unit (nearest first). The
        // first ring sits just outside the target's footprint plus clearance;
        // only when it has no clear slot is a wider second ring sampled.
        // Returns the number of usable slots written (at most maxOut).
        inline int RankApproachSlots(float ux, float uz, float tx, float tz, float targetRadius,
                                     const Obstacle* obs, int count, Candidate* out, int maxOut)
        {
            if (!out || maxOut <= 0)
                return 0;
            const float baseRing = targetRadius + kCraftClearance + kMinClearance;
            for (int ring = 0; ring < 2; ++ring)
            {
                const float radius = baseRing + static_cast<float>(ring) * (baseRing + kCraftClearance);
                Candidate found[kRingSlots * 2] = {};
                int n = 0;
                for (int i = 0; i < kRingSlots && n < kRingSlots * 2; ++i)
                {
                    const float angle = 6.28318530718f * static_cast<float>(i) / static_cast<float>(kRingSlots);
                    Candidate c{ tx + std::cos(angle) * radius, tz + std::sin(angle) * radius };
                    if (Overlaps(c.x, c.z, kMinClearance, obs, count))
                        continue;
                    found[n++] = c;
                }
                if (n == 0)
                    continue;
                SortByUnitDistance(found, n, ux, uz);
                const int take = n < maxOut ? n : maxOut;
                for (int i = 0; i < take; ++i)
                    out[i] = found[i];
                return take;
            }
            return 0;
        }

        // Layer 2: sidestep waypoint beside the blocker, perpendicular to the
        // line unit -> destination. Tries the `firstSide` sign (+1/-1) first,
        // then the opposite; a candidate that overlaps an obstacle is skipped.
        inline bool ChooseDetour(float ux, float uz, float tx, float tz, int firstSide, const Obstacle* obs,
                                 int count, Candidate& out, int& usedSide)
        {
            usedSide = 0;
            float dx = tx - ux;
            float dz = tz - uz;
            const float len = std::sqrt(dx * dx + dz * dz);
            if (!(len > 1.0f))
                return false;
            dx /= len;
            dz /= len;
            const float ahead = len < 60.0f ? len * 0.5f : kDetourAheadMax;
            const int s0 = firstSide >= 0 ? 1 : -1;
            for (int k = 0; k < 2; ++k)
            {
                const int side = k == 0 ? s0 : -s0;
                const float px = -dz * static_cast<float>(side);
                const float pz = dx * static_cast<float>(side);
                const float wx = ux + dx * ahead + px * kDetourSide;
                const float wz = uz + dz * ahead + pz * kDetourSide;
                if (!PointClear(wx, wz, obs, count))
                    continue;
                out = Candidate{ wx, wz };
                usedSide = side;
                return true;
            }
            return false;
        }

        // Layer 3: a sidestep point for an idle friendly blocking the lane:
        // perpendicular to the unit -> blocker direction, slightly forward.
        inline bool ChooseYieldPoint(float ux, float uz, float bx, float bz, int firstSide, const Obstacle* obs,
                                     int count, Candidate& out, int& usedSide)
        {
            usedSide = 0;
            float dx = bx - ux;
            float dz = bz - uz;
            float len = std::sqrt(dx * dx + dz * dz);
            if (!(len > 0.5f))
            {
                dx = 1.0f;
                dz = 0.0f;
                len = 1.0f;
            }
            dx /= len;
            dz /= len;
            const int s0 = firstSide >= 0 ? 1 : -1;
            for (int k = 0; k < 2; ++k)
            {
                const int side = k == 0 ? s0 : -s0;
                const float px = -dz * static_cast<float>(side);
                const float pz = dx * static_cast<float>(side);
                const float wx = bx + px * kYieldSide + dx * kYieldAhead;
                const float wz = bz + pz * kYieldSide + dz * kYieldAhead;
                if (!PointClear(wx, wz, obs, count))
                    continue;
                out = Candidate{ wx, wz };
                usedSide = side;
                return true;
            }
            return false;
        }

        // ---- Construction-rig travel assist (1.1.0.187) ----------------------
        // AI construction rigs drive to their site on a GO order (aiCore and the
        // native AIP alike). A rig stalled behind a unit, heap or building makes
        // its AI drop the job ("constructor_stuck", then a long cool-down), so
        // the stall watch covers rigs too, with a shorter window, and it also
        // clears the lane ahead of the rig (yield).
        inline constexpr unsigned long long kRigStallMs = 4000ull;
        // How far ahead along the lane the rig looks for a blocker (m).
        inline constexpr float kRigLaneAheadMax = 50.0f;

        // True when (px, pz) lies inside the corridor of the unit -> destination
        // lane: ahead of the unit (no further than aheadMax) and off the line by
        // at most `extra` metres.
        inline bool InLane(float ux, float uz, float tx, float tz, float px, float pz, float extra,
                           float aheadMax)
        {
            const float dx = tx - ux;
            const float dz = tz - uz;
            const float len2 = dx * dx + dz * dz;
            if (!(len2 > 1.0e-4f))
                return false;
            const float len = std::sqrt(len2);
            const float ax = px - ux;
            const float az = pz - uz;
            const float along = (ax * dx + az * dz) / len;
            const float limit = len < aheadMax ? len : aheadMax;
            if (!(along > 0.0f) || along > limit)
                return false;
            const float across = std::fabs(ax * dz - az * dx) / len;
            return across <= extra;
        }

        // Layer 2 timing: the unit has not moved for the stall window.
        inline bool PathStalled(unsigned long long lastMoveMs, unsigned long long now,
                                unsigned long long windowMs = kPathStallMs)
        {
            return lastMoveMs != 0 && now >= lastMoveMs + windowMs;
        }

        // Layer 2 resume: the stored detour trip is over when the wait expired.
        // (The glue also resumes earlier when the record goes idle again.)
        inline bool DetourWaitExpired(unsigned long long untilMs, unsigned long long now)
        {
            return now >= untilMs;
        }

        // The two sides alternate per attempt: deterministic first side.
        inline int NextSide(int previousSide)
        {
            return previousSide > 0 ? -1 : 1;
        }

        // Layer 4: a point is usable as an ordered destination only when it
        // stands clear of obstacles. Plan validation (engine FindPlan, not
        // BAD_PATH) happens in the glue, which walks RankApproachSlots in order.
        inline bool TargetClear(float x, float z, const Obstacle* obs, int count)
        {
            return PointClear(x, z, obs, count);
        }
    }
}
