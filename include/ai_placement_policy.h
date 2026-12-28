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

        // F5: silo sites stand AT the scrap piles (1.1.0.267: live 1.1.0.266
        // the map's scrap chunks were never clustered into piles, the first 64
        // chunk objects in the list all sat around the enemy base 650 m+ away
        // and every one of the 24 ring candidates was rejected -> 0 silos all
        // game, scrap cap stuck at 75). Chunk positions are clustered into
        // piles (kSiloPileJoin), each pile gets 8 bearings on a ring at
        // (pile radius + kSiloRingPad) around its centre - clear of every
        // chunk (standing clearance is 12 m) - nearest pile to the base first.
        // 1.1.0.270: live 1.1.0.269 only 40 candidates = the 5 nearest piles,
        // all inside the base (scrap leftovers beside the Recycler), every one
        // rejected (rigresult/block/crowd) and the 3rd silo never landed ->
        // 128 candidates cover 16 piles out to ~300 m.
        constexpr int kMaxSiloCandidates = 128;
        constexpr float kSiloRingDist = 15.0f;  // minimum ring radius around a pile
        constexpr float kSiloRingPad = 14.0f;   // clear space beyond the farthest chunk (inner ring)
        constexpr float kSiloPileJoin = 45.0f;  // chunks within this distance of a pile centre join it
        // 1.1.0.273: rings per pile (beyond the farthest chunk): inner, mid, outer;
        // piles closer than kSiloMinPileDist to the base are skipped when a
        // farther pile exists.
        constexpr float kSiloRingPads[] = { 14.0f, 26.0f, 40.0f };
        constexpr int kSiloRingStepCount = 3;
        constexpr float kSiloMinPileDist = 120.0f;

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
            const int lim = count < 256 ? count : 256;
            constexpr int kMaxPiles = 48;
            float sumx[kMaxPiles] = {};
            float sumz[kMaxPiles] = {};
            int n[kMaxPiles] = {};
            int piles = 0;
            // Greedy clustering: a chunk joins the nearest pile whose centre is
            // within kSiloPileJoin, otherwise it starts a new pile.
            for (int i = 0; i < lim; ++i)
            {
                int best = -1;
                float bestD2 = kSiloPileJoin * kSiloPileJoin;
                for (int p = 0; p < piles; ++p)
                {
                    const float px = sumx[p] / static_cast<float>(n[p]);
                    const float pz = sumz[p] / static_cast<float>(n[p]);
                    const float dx = scrap[i].x - px, dz = scrap[i].z - pz;
                    const float d2 = dx * dx + dz * dz;
                    if (d2 <= bestD2)
                    {
                        bestD2 = d2;
                        best = p;
                    }
                }
                if (best < 0)
                {
                    if (piles >= kMaxPiles)
                        continue;
                    best = piles++;
                }
                sumx[best] += scrap[i].x;
                sumz[best] += scrap[i].z;
                ++n[best];
            }
            if (piles == 0)
                return 0;
            float cx[kMaxPiles] = {};
            float cz[kMaxPiles] = {};
            for (int p = 0; p < piles; ++p)
            {
                cx[p] = sumx[p] / static_cast<float>(n[p]);
                cz[p] = sumz[p] / static_cast<float>(n[p]);
            }
            // Pile radius: farthest chunk of the pile from its centre.
            float rad[kMaxPiles] = {};
            for (int i = 0; i < lim; ++i)
            {
                int best = -1;
                float bestD2 = 0.0f;
                for (int p = 0; p < piles; ++p)
                {
                    const float dx = scrap[i].x - cx[p], dz = scrap[i].z - cz[p];
                    const float d2 = dx * dx + dz * dz;
                    if (best < 0 || d2 < bestD2)
                    {
                        bestD2 = d2;
                        best = p;
                    }
                }
                if (best >= 0)
                {
                    const float r = std::sqrt(bestD2);
                    if (r > rad[best])
                        rad[best] = r;
                }
            }
            // Piles nearest the base first (insertion sort).
            int order[kMaxPiles];
            for (int p = 0; p < piles; ++p)
                order[p] = p;
            for (int i = 1; i < piles; ++i)
            {
                const int key = order[i];
                const float kdx = cx[key] - bx, kdz = cz[key] - bz;
                const float kd = kdx * kdx + kdz * kdz;
                int j = i - 1;
                while (j >= 0)
                {
                    const float dx = cx[order[j]] - bx, dz = cz[order[j]] - bz;
                    if (dx * dx + dz * dz <= kd)
                        break;
                    order[j + 1] = order[j];
                    --j;
                }
                order[j + 1] = key;
            }
            // 1.1.0.273: live 1.272 all 128 candidates were rejected (rigresult /
            // crowd) - they were the scrap leftovers lying INSIDE the base
            // (43-130 m from the Recycler), every ring spot blocked by the base
            // buildings / own units. Piles closer than kSiloMinPileDist are
            // skipped when any pile lies farther out (silos belong way out).
            int first = 0;
            for (int oi = 0; oi < piles; ++oi)
            {
                const float dx = cx[order[oi]] - bx, dz = cz[order[oi]] - bz;
                if (dx * dx + dz * dz >= kSiloMinPileDist * kSiloMinPileDist)
                {
                    first = oi;
                    break;
                }
            }
            // 1.1.0.273: three rings per pile (kSiloRingPads): the inner ring
            // hugs the pile (pile radius + 14 m), the outer ones escape rough
            // ground / chunks that CanBuildHere refuses. Every selected pile is
            // offered at its inner ring before any pile gets the outer rings.
            int m = 0;
            for (int step = 0; step < kSiloRingStepCount && m < cap; ++step)
            {
                for (int oi = first; oi < piles && m < cap; ++oi)
                {
                    const int p = order[oi];
                    const float padded = rad[p] + kSiloRingPads[step];
                    const float ring = padded > kSiloRingDist ? padded : kSiloRingDist;
                    float a0 = 0.0f;
                    const float dx = bx - cx[p], dz = bz - cz[p];
                    if (dx * dx + dz * dz > 0.001f)
                        a0 = std::atan2(dz, dx);
                    for (int k = 0; k < 8 && m < cap; ++k)
                    {
                        // Bearing 0 faces the base (the side scavengers and the rig
                        // come from), then alternate both ways round the pile.
                        const int stepA = ((k + 1) / 2) * ((k & 1) != 0 ? 1 : -1);
                        const float ang = a0 + 0.78539816f * static_cast<float>(k == 0 ? 0 : stepA);
                        out[m].x = cx[p] + std::cos(ang) * ring;
                        out[m].z = cz[p] + std::sin(ang) * ring;
                        ++m;
                    }
                }
            }
            return m;
        }
    }
}
