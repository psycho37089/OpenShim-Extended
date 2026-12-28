// ai_placement_policy.h
// BZR Open Shim - AI wishlist F4/F5: where the expansion builder puts gun
// towers and scrap silos.
//
// Pure geometry only (no engine state): engine glue lives in
// src/patches/rts_commands.cpp (ScanAiRichBuild).
//
//   F4 gun towers at threat corridors: the corridor is the bearing from the
//      base centroid to the nearest enemy sighting in AiMemory; the tower
//      site sits on that line, close enough to cover the base approach.
//   F5 silo at scrap: the silo stands AT the scrap piles (1.1.0.266, user
//      2026-12-28: "silos should be way out. where the scrap piles are. its
//      redundant to have silos next to recycler") - a ring of bearings
//      around each pile, nearest pile to the base first.
//
// Both return up to kMaxCandidates sites, best first: the caller validates
// each with the rig's own placement check and falls back to the ring search.
#pragma once

#include <cmath>

namespace BZROpenShim
{
    namespace AiPlacementPolicy
    {
        struct Point
        {
            float x;
            float z;
        };

        constexpr int kMaxCandidates = 5;

        // F4: threat corridor tower sites.
        constexpr float kCorridorFraction = 0.45f; // of the base->threat distance
        constexpr float kCorridorMinDist = 40.0f;  // metres from the base centroid
        constexpr float kCorridorMaxDist = 90.0f;
        constexpr float kCorridorAltDist = 18.0f;  // secondary ring offsets
        constexpr float kCorridorAltRadians = 0.2094f; // 12 degrees

        // F5: silo sites stand at the scrap piles: 8 bearings per pile on a
        // ring around the pile centre, covering several piles (nearest to the
        // base first) so a pile that is blocked falls through to the next.
        constexpr int kMaxSiloCandidates = 24;
        constexpr float kSiloRingDist = 15.0f; // metres from the pile centre (standing clearance is 12 m)

        // Nearest point of `points` to (bx, bz); -1 when none / degenerate.
        int NearestPointIndex(float bx, float bz, const Point* points, int count);

        // Sites on the corridor toward the nearest threat. Returns how many
        // sites were written (0 when no threat or no room in `out`).
        int CorridorSites(float bx, float bz, const Point* threats, int count, Point* out, int cap);

        // Sites between the base and the nearest scrap pile. Returns how many
        // sites were written (0 when there is no scrap or no room in `out`).
        int SiloNearScrapSites(float bx, float bz, const Point* scrap, int count, Point* out, int cap);

        inline int NearestPointIndex(float bx, float bz, const Point* points, int count)
        {
            if (points == nullptr || count <= 0)
                return -1;
            int best = -1;
            float bestD2 = 0.0f;
            for (int i = 0; i < count; ++i)
            {
                const float dx = points[i].x - bx;
                const float dz = points[i].z - bz;
                const float d2 = dx * dx + dz * dz;
                if (best >= 0 && d2 >= bestD2)
                    continue;
                best = i;
                bestD2 = d2;
            }
            return best;
        }

        // Shared site fan: primary point on the bearing at `dist`, then a
        // nearer and a farther point, then two rotated points.
        inline int FanSites(float bx, float bz, float ux, float uz, float dist, float altDist, float altRad,
                            float minDist, float maxDist, Point* out, int cap)
        {
            if (out == nullptr || cap <= 0)
                return 0;
            int n = 0;
            const auto emit = [&](float d, float ang) {
                if (n >= cap)
                    return;
                if (d < minDist)
                    d = minDist;
                if (d > maxDist)
                    d = maxDist;
                const float c = std::cos(ang);
                const float sn = std::sin(ang);
                const float rx = ux * c - uz * sn;
                const float rz = ux * sn + uz * c;
                out[n].x = bx + rx * d;
                out[n].z = bz + rz * d;
                ++n;
            };
            emit(dist, 0.0f);
            emit(dist - altDist, 0.0f);
            emit(dist + altDist, 0.0f);
            emit(dist, altRad);
            emit(dist, -altRad);
            return n;
        }

        inline int CorridorSites(float bx, float bz, const Point* threats, int count, Point* out, int cap)
        {
            const int idx = NearestPointIndex(bx, bz, threats, count);
            if (idx < 0)
                return 0;
            const float dx = threats[idx].x - bx;
            const float dz = threats[idx].z - bz;
            const float dist = std::sqrt(dx * dx + dz * dz);
            if (dist < 1.0f)
                return 0; // the threat is already on top of the base
            const float ux = dx / dist;
            const float uz = dz / dist;
            float d = dist * kCorridorFraction;
            if (d < kCorridorMinDist)
                d = kCorridorMinDist;
            if (d > kCorridorMaxDist)
                d = kCorridorMaxDist;
            return FanSites(bx, bz, ux, uz, d, kCorridorAltDist, kCorridorAltRadians, kCorridorMinDist,
                            kCorridorMaxDist, out, cap);
        }

        inline int SiloNearScrapSites(float bx, float bz, const Point* scrap, int count, Point* out, int cap)
        {
            if (scrap == nullptr || count <= 0 || out == nullptr || cap <= 0)
                return 0;
            const int lim = count < 64 ? count : 64;
            bool used[64] = {};
            int n = 0;
            while (n < cap)
            {
                int best = -1;
                float bestD2 = 0.0f;
                for (int i = 0; i < lim; ++i)
                {
                    if (used[i])
                        continue;
                    const float dx = scrap[i].x - bx;
                    const float dz = scrap[i].z - bz;
                    const float d2 = dx * dx + dz * dz;
                    if (best < 0 || d2 < bestD2)
                    {
                        best = i;
                        bestD2 = d2;
                    }
                }
                if (best < 0)
                    break;
                used[best] = true;
                const float px = scrap[best].x;
                const float pz = scrap[best].z;
                float a0 = 0.0f;
                if (bestD2 > 0.001f)
                    a0 = std::atan2(bz - pz, bx - px);
                for (int k = 0; k < 8 && n < cap; ++k)
                {
                    // Bearing 0 faces the base (the side scavengers and the rig
                    // come from), then alternate both ways round the pile.
                    const int step = ((k + 1) / 2) * ((k & 1) != 0 ? 1 : -1);
                    const float ang = a0 + 0.78539816f * static_cast<float>(k == 0 ? 0 : step);
                    out[n].x = px + std::cos(ang) * kSiloRingDist;
                    out[n].z = pz + std::sin(ang) * kSiloRingDist;
                    ++n;
                }
            }
            return n;
        }
    }
}
