// ai_memory_policy.h
// BZR Open Shim - AI wishlist F1: enemy / location memory (pure rules).
//
// A fair-sight ledger per AI team: an enemy object is remembered only when it
// was inside kSightRadius of an own object (the same stand-in the commander's
// contacts use, design 4.6), merged by class label and place, and forgotten
// after kMemoryWindowMs. No engine calls here; the collector (ai_memory.cpp)
// feeds observations and the wishlist features (siege, towers, rich push)
// query the ledger.
#pragma once

#include <cstdint>
#include <cstring>
#include <cmath>

namespace BZROpenShim
{
    namespace AiMemoryPolicy
    {
        constexpr int kMaxEntries = 64;               // per team
        constexpr int kTeams = 16;                    // team numbers 1..15
        constexpr int kLabelSize = 12;
        constexpr float kSightRadius = 120.0f;        // m from any own object
        constexpr float kMergeRadius = 25.0f;         // m: same label + place = one entry
        constexpr unsigned long long kMemoryWindowMs = 180000ull;  // 3 minutes

        struct Entry
        {
            char label[kLabelSize];
            uint8_t isStructure;              // 1 = building / turret, 0 = craft
            float x;
            float z;
            unsigned long long firstSeenMs;
            unsigned long long lastSeenMs;
            uint16_t sightings;
        };

        struct Point
        {
            float x;
            float z;
        };

        inline float DistSq(float ax, float az, float bx, float bz)
        {
            const float dx = ax - bx;
            const float dz = az - bz;
            return dx * dx + dz * dz;
        }

        // True when an enemy at (ex, ez) could have been seen by one of the own
        // points: within kSightRadius of any of them.
        inline bool Sighted(float ex, float ez, const Point* own, int ownCount)
        {
            if (!own || ownCount <= 0)
                return false;
            const float r2 = kSightRadius * kSightRadius;
            for (int i = 0; i < ownCount; ++i)
            {
                if (DistSq(ex, ez, own[i].x, own[i].z) <= r2)
                    return true;
            }
            return false;
        }

        inline bool SameLabel(const char* a, const char* b)
        {
            if (!a || !b)
                return false;
            return std::strncmp(a, b, kLabelSize) == 0;
        }

        // The entry a new sighting merges into: same label and within
        // kMergeRadius of the remembered place; -1 when none.
        inline int FindMerge(const Entry* entries, int count, const char* label, float x, float z)
        {
            if (!entries || count <= 0 || !label)
                return -1;
            const float r2 = kMergeRadius * kMergeRadius;
            for (int i = 0; i < count; ++i)
            {
                if (!SameLabel(entries[i].label, label))
                    continue;
                if (DistSq(entries[i].x, entries[i].z, x, z) <= r2)
                    return i;
            }
            return -1;
        }

        inline void CopyLabel(char* out, const char* label)
        {
            int i = 0;
            if (label)
            {
                for (; i + 1 < kLabelSize && label[i] != '\0'; ++i)
                    out[i] = label[i];
            }
            for (; i < kLabelSize; ++i)
                out[i] = '\0';
        }

        // Records a sighting. Merges into a matching entry (place refreshed,
        // sighting counted), else appends; a full ledger drops its stalest
        // entry (oldest lastSeenMs). Returns the entry index.
        inline int Observe(Entry* entries, int& count, int capacity, const char* label, bool isStructure,
                           float x, float z, unsigned long long now)
        {
            if (!entries || capacity <= 0 || !label || label[0] == '\0')
                return -1;
            const int merged = FindMerge(entries, count, label, x, z);
            if (merged >= 0)
            {
                Entry& e = entries[merged];
                e.x = x;
                e.z = z;
                e.lastSeenMs = now;
                if (isStructure)
                    e.isStructure = 1;
                if (e.sightings != 0xFFFFu)
                    ++e.sightings;
                return merged;
            }
            int slot = -1;
            if (count < capacity)
                slot = count++;
            else
            {
                slot = 0;
                for (int i = 1; i < count; ++i)
                {
                    if (entries[i].lastSeenMs < entries[slot].lastSeenMs)
                        slot = i;
                }
            }
            Entry& e = entries[slot];
            std::memset(&e, 0, sizeof(e));
            CopyLabel(e.label, label);
            e.isStructure = isStructure ? 1u : 0u;
            e.x = x;
            e.z = z;
            e.firstSeenMs = now;
            e.lastSeenMs = now;
            e.sightings = 1;
            return slot;
        }

        inline bool Fresh(unsigned long long lastSeenMs, unsigned long long now, unsigned long long freshMs)
        {
            return now >= lastSeenMs && (now - lastSeenMs) <= freshMs;
        }

        // Drops entries not seen for `window` ms. Returns how many were removed.
        inline int Prune(Entry* entries, int& count, unsigned long long now,
                         unsigned long long window = kMemoryWindowMs)
        {
            if (!entries || count <= 0)
                return 0;
            int removed = 0;
            int out = 0;
            for (int i = 0; i < count; ++i)
            {
                if (!Fresh(entries[i].lastSeenMs, now, window))
                {
                    ++removed;
                    continue;
                }
                if (out != i)
                    entries[out] = entries[i];
                ++out;
            }
            count = out;
            return removed;
        }

        // Number of entries seen within `freshMs`; structureFilter: -1 any,
        // 1 structures only, 0 craft only.
        inline int CountFresh(const Entry* entries, int count, unsigned long long now,
                              unsigned long long freshMs, int structureFilter = -1)
        {
            if (!entries || count <= 0)
                return 0;
            int n = 0;
            for (int i = 0; i < count; ++i)
            {
                if (!Fresh(entries[i].lastSeenMs, now, freshMs))
                    continue;
                if (structureFilter == 1 && !entries[i].isStructure)
                    continue;
                if (structureFilter == 0 && entries[i].isStructure)
                    continue;
                ++n;
            }
            return n;
        }

        // Nearest entry near (x, z): fresh within freshMs, at most maxDist away,
        // structureFilter as CountFresh. -1 when nothing matches.
        inline int Nearest(const Entry* entries, int count, float x, float z, unsigned long long now,
                           unsigned long long freshMs, float maxDist, int structureFilter = -1)
        {
            if (!entries || count <= 0)
                return -1;
            const float max2 = maxDist * maxDist;
            int best = -1;
            float best2 = 0.0f;
            for (int i = 0; i < count; ++i)
            {
                if (!Fresh(entries[i].lastSeenMs, now, freshMs))
                    continue;
                if (structureFilter == 1 && !entries[i].isStructure)
                    continue;
                if (structureFilter == 0 && entries[i].isStructure)
                    continue;
                const float d2 = DistSq(entries[i].x, entries[i].z, x, z);
                if (d2 > max2)
                    continue;
                if (best < 0 || d2 < best2)
                {
                    best = i;
                    best2 = d2;
                }
            }
            return best;
        }

        // First fresh structure within maxDist, nearest by distance.
        inline int NearestStructure(const Entry* entries, int count, float x, float z, unsigned long long now,
                                    unsigned long long freshMs, float maxDist)
        {
            return Nearest(entries, count, x, z, now, freshMs, maxDist, 1);
        }

        // Centroid of the own points (the "base" the memory log reports against).
        inline bool Centroid(const Point* pts, int count, float& x, float& z)
        {
            if (!pts || count <= 0)
                return false;
            double sx = 0.0, sz = 0.0;
            for (int i = 0; i < count; ++i)
            {
                sx += pts[i].x;
                sz += pts[i].z;
            }
            x = static_cast<float>(sx / count);
            z = static_cast<float>(sz / count);
            return true;
        }
    }
}
