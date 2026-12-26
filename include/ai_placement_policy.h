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
//   F5 silo near scrap: the site sits between the base centroid and the
//      nearest scrap pile.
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

        // F5: silo near scrap sites.
        constexpr float kSiloFraction = 0.5f; // of the base->pile distance
        constexpr float kSiloMinDist = 40.0f;
        constexpr float kSiloMaxDist = 90.0f;
        constexpr float kSiloAltDist = 12.0f;
        constexpr float kSiloAltRadians = 0.2094f; // 12 degrees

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
            const int idx = NearestPointIndex(bx, bz, scrap, count);
            if (idx < 0)
                return 0;
            const float dx = scrap[idx].x - bx;
            const float dz = scrap[idx].z - bz;
            const float dist = std::sqrt(dx * dx + dz * dz);
            if (dist < 1.0f)
                return 0; // scrap already at the base
            const float ux = dx / dist;
            const float uz = dz / dist;
            float d = dist * kSiloFraction;
            if (d < kSiloMinDist)
                d = kSiloMinDist;
            if (d > kSiloMaxDist)
                d = kSiloMaxDist;
            return FanSites(bx, bz, ux, uz, d, kSiloAltDist, kSiloAltRadians, kSiloMinDist, kSiloMaxDist, out, cap);
        }
    }
}
