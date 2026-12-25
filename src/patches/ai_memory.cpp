// ai_memory.cpp
// BZR Open Shim - AI wishlist F1: enemy / location memory collector.
// Rules: include/ai_memory_policy.h (tests/ai_memory_policy_tests.cpp).
//
// One arena pass every 2 s: every live object with a class label is a
// candidate. For each AI team, an enemy object (not the team, not an ally per
// Team::dwAllies +0x17C) inside kSightRadius of any own object is recorded in
// that team's ledger. Fair sight only - nothing is read from another team's
// plans, queues or hidden state.

#include "ai_memory.h"

#include "ai_memory_policy.h"

#include "bzr_hooks.h"
#include "bzr_hooks_internal.h"
#include "engine_globals.h"
#include "live_object_gate.h"
#include "patcher.h"
#include "shim_log.h"

#include <windows.h>
#include <cstdint>
#include <cstring>

namespace BZROpenShim
{
    namespace AiMemory
    {
        namespace
        {
            using namespace AiMemoryPolicy;

            constexpr DWORD kScanPeriodMs = 2000;
            constexpr int kLogEveryScans = 15;            // ~30 s of game time
            constexpr unsigned long long kFreshLogMs = 60000ull;

            // Arena slot layout - the AI commander's scan (ai_commander.cpp).
            constexpr int kArenaSlots = 0x1000;
            constexpr size_t kArenaStride = 0x400;
            constexpr size_t kSlotVtableOffset = 0x0;
            constexpr size_t kSlotSequenceOffset = 0x15C;
            constexpr size_t kSlotTeamOffset = 0x174;
            constexpr size_t kSlotObj76Offset = 0xF4;
            constexpr size_t kObj76PositionSlot = 0x20;
            constexpr size_t kPositionOffset = 0x28;
            constexpr size_t kTeamAlliesOffset = 0x17C;

            struct Ledger
            {
                Entry entries[kMaxEntries];
                int count;
            };
            Ledger g_Ledgers[kTeams];

            constexpr int kMaxObjects = 768;
            struct SeenObject
            {
                float x;
                float z;
                uint8_t team;
                uint8_t structure;
                char label[kLabelSize];
            };
            SeenObject g_Objects[kMaxObjects];
            constexpr int kMaxOwnPts = 192;
            Point g_OwnPts[kTeams][kMaxOwnPts];
            int g_OwnCount[kTeams];

            uintptr_t g_LastArena = 0;
            DWORD g_LastScan = 0;
            int g_ScansSinceLog = 0;
            volatile long g_LogBudget = 160;

            bool KillSwitched()
            {
                return GetEnvironmentVariableA("OPENSHIM_DISABLE_AI_MEMORY", nullptr, 0) != 0;
            }

            // Static objects: buildings, silos, turrets, gun towers, deployed
            // turret tanks. Everything else is craft / person.
            bool IsStructureLabel(const char* label)
            {
                static const char* const kStatic[] = {
                    "recycler", "factory", "armory", "barracks", "supplydepot", "servicedepot",
                    "repairdepot", "comm", "powerplant", "turret", "hangar", "bunk", "silo",
                    "turrettank", "geyser", "solar", "nav",
                };
                if (!label)
                    return false;
                for (const char* s : kStatic)
                {
                    if (std::strcmp(label, s) == 0)
                        return true;
                }
                return false;
            }

            uint32_t AlliesMaskOf(uint32_t team)
            {
                uint32_t mask = 0;
                const uintptr_t teamTable = EngineGlobals::TeamPointerTable();
                if (teamTable == 0)
                    return 0;
                __try
                {
                    const uint32_t teamPtr = *reinterpret_cast<const uint32_t*>(teamTable + team * 4);
                    if (teamPtr != 0)
                        mask = *reinterpret_cast<const uint32_t*>(teamPtr + kTeamAlliesOffset);
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    mask = 0;
                }
                return mask;
            }

            void ResetInternal()
            {
                for (int t = 0; t < kTeams; ++t)
                    g_Ledgers[t] = Ledger{};
                g_ScansSinceLog = 0;
            }

            void ScanAndRecord(ULONGLONG now)
            {
                const uintptr_t arena = EngineGlobals::GameObjectArena();
                if (arena == 0)
                    return;
                const uintptr_t mainBase = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
                int count = 0;
                for (int t = 0; t < kTeams; ++t)
                    g_OwnCount[t] = 0;

                for (int i = 0; i < kArenaSlots && count < kMaxObjects; ++i)
                {
                    const uintptr_t slot = arena + static_cast<uintptr_t>(i) * kArenaStride;
                    int slotTeam = 0;
                    bool live = false;
                    __try
                    {
                        const uint32_t vtable = *reinterpret_cast<const uint32_t*>(slot + kSlotVtableOffset);
                        const uint32_t sequence = *reinterpret_cast<const uint32_t*>(slot + kSlotSequenceOffset);
                        live = LiveObjectGate::IsArenaSlotLive(vtable, mainBase, sequence);
                        if (live)
                            slotTeam = *reinterpret_cast<const int*>(slot + kSlotTeamOffset);
                    }
                    __except (EXCEPTION_EXECUTE_HANDLER)
                    {
                        continue;
                    }
                    if (!live || slotTeam < 1 || slotTeam >= 32)
                        continue;
                    float x = 0.0f, z = 0.0f;
                    bool hasPos = false;
                    __try
                    {
                        const uint32_t obj76 = *reinterpret_cast<const uint32_t*>(slot + kSlotObj76Offset);
                        if (obj76 != 0 && (obj76 & 3u) == 0)
                        {
                            const uint32_t root = *reinterpret_cast<const uint32_t*>(obj76 + kObj76PositionSlot);
                            if (root != 0 && (root & 3u) == 0)
                            {
                                const float* p = reinterpret_cast<const float*>(root + kPositionOffset);
                                x = p[0];
                                z = p[2];
                                hasPos = (x > -1.0e6f && x < 1.0e6f && z > -1.0e6f && z < 1.0e6f);
                            }
                        }
                    }
                    __except (EXCEPTION_EXECUTE_HANDLER)
                    {
                        hasPos = false;
                    }
                    if (!hasPos)
                        continue;
                    void* const object = reinterpret_cast<void*>(slot);
                    char label[kLabelSize] = {};
                    if (!Hooks::TryGetCraftClassLabel(object, label, sizeof(label)) || label[0] == '\0')
                    {
                        char odf[24] = {};
                        if (!Hooks::TryGetCraftOdfName(object, odf, sizeof(odf)) || odf[0] == '\0')
                            continue;
                        CopyLabel(label, odf);
                    }
                    const bool structure = IsStructureLabel(label);
                    SeenObject& o = g_Objects[count++];
                    o.x = x;
                    o.z = z;
                    o.team = static_cast<uint8_t>(slotTeam);
                    o.structure = structure ? 1u : 0u;
                    CopyLabel(o.label, label);
                    // Own points: every object of the team (units and buildings
                    // both see); capped per team.
                    if (slotTeam < kTeams && g_OwnCount[slotTeam] < kMaxOwnPts)
                        g_OwnPts[slotTeam][g_OwnCount[slotTeam]++] = Point{ x, z };
                }

                // Sightings per AI team (teams 2..15: 1 is the local player).
                for (int team = 2; team < kTeams; ++team)
                {
                    Ledger& ledger = g_Ledgers[team];
                    if (g_OwnCount[team] > 0)
                    {
                        const uint32_t allies = AlliesMaskOf(static_cast<uint32_t>(team));
                        for (int e = 0; e < count; ++e)
                        {
                            const SeenObject& o = g_Objects[e];
                            if (o.team == team || o.team >= 32)
                                continue;
                            if (((allies >> o.team) & 1u) != 0)
                                continue; // allied: not an enemy
                            if (!Sighted(o.x, o.z, g_OwnPts[team], g_OwnCount[team]))
                                continue;
                            const int before = ledger.count;
                            const int idx = Observe(ledger.entries, ledger.count, kMaxEntries, o.label,
                                                    o.structure != 0, o.x, o.z, now);
                            const bool isNew = idx >= 0 &&
                                               (idx >= before || ledger.entries[idx].sightings == 1);
                            if (isNew && idx >= 0 && InterlockedDecrement(&g_LogBudget) >= 0)
                            {
                                Log(L"[AIMEM] team %d new %hs at (%.0f, %.0f) structure=%d\n", team,
                                    ledger.entries[idx].label, static_cast<double>(o.x),
                                    static_cast<double>(o.z), ledger.entries[idx].isStructure);
                            }
                        }
                    }
                    Prune(ledger.entries, ledger.count, now, kMemoryWindowMs);
                }
            }

            void LogSummary(ULONGLONG now)
            {
                for (int team = 2; team < kTeams; ++team)
                {
                    const Ledger& ledger = g_Ledgers[team];
                    if (ledger.count <= 0)
                        continue;
                    float bx = 0.0f, bz = 0.0f;
                    const bool hasBase = Centroid(g_OwnPts[team], g_OwnCount[team], bx, bz);
                    const int fresh = CountFresh(ledger.entries, ledger.count, now, kFreshLogMs);
                    const int structures = CountFresh(ledger.entries, ledger.count, now, kFreshLogMs, 1);
                    int nearIdx = -1;
                    float nearDist = 0.0f;
                    if (hasBase)
                    {
                        nearIdx = NearestStructure(ledger.entries, ledger.count, bx, bz, now, kMemoryWindowMs,
                                                   1.0e5f);
                        if (nearIdx >= 0)
                            nearDist = std::sqrt(DistSq(ledger.entries[nearIdx].x, ledger.entries[nearIdx].z, bx, bz));
                    }
                    if (nearIdx >= 0)
                        Log(L"[AIMEM] team %d: %d memories (%d fresh, %d structures); nearest structure %hs %.0f m from base (%.0f, %.0f)\n",
                            team, ledger.count, fresh, structures, ledger.entries[nearIdx].label,
                            static_cast<double>(nearDist), static_cast<double>(ledger.entries[nearIdx].x),
                            static_cast<double>(ledger.entries[nearIdx].z));
                    else
                        Log(L"[AIMEM] team %d: %d memories (%d fresh, %d structures)\n", team, ledger.count, fresh,
                            structures);
                }
            }
        }

        void Reset()
        {
            ResetInternal();
        }

        void Tick()
        {
            if (KillSwitched())
                return;
            if (!Hooks::IsSinglePlayerSession())
                return;
            const DWORD now = GetTickCount();
            if (g_LastScan != 0 && now - g_LastScan < kScanPeriodMs)
                return;
            g_LastScan = now;
            const uintptr_t arena = EngineGlobals::GameObjectArena();
            if (arena == 0)
                return;
            if (arena != g_LastArena)
            {
                ResetInternal();
                g_LastArena = arena;
            }
            ScanAndRecord(now);
            if (++g_ScansSinceLog >= kLogEveryScans)
            {
                g_ScansSinceLog = 0;
                LogSummary(now);
            }
        }

        int Count(int team, unsigned long long nowMs, unsigned long long freshMs)
        {
            if (team < 0 || team >= kTeams)
                return 0;
            return CountFresh(g_Ledgers[team].entries, g_Ledgers[team].count, nowMs, freshMs);
        }

        int Snapshot(int team, Entry* out, int cap, unsigned long long nowMs, unsigned long long freshMs)
        {
            if (team < 0 || team >= kTeams || !out || cap <= 0)
                return 0;
            const Ledger& ledger = g_Ledgers[team];
            int n = 0;
            for (int i = 0; i < ledger.count && n < cap; ++i)
            {
                if (Fresh(ledger.entries[i].lastSeenMs, nowMs, freshMs))
                    out[n++] = ledger.entries[i];
            }
            return n;
        }

        bool NearestEntry(int team, float x, float z, unsigned long long nowMs, unsigned long long freshMs,
                          float maxDist, float& outX, float& outZ, char* label, size_t labelSize,
                          bool* structure)
        {
            if (team < 0 || team >= kTeams)
                return false;
            const Ledger& ledger = g_Ledgers[team];
            const int idx = Nearest(ledger.entries, ledger.count, x, z, nowMs, freshMs, maxDist, -1);
            if (idx < 0)
                return false;
            outX = ledger.entries[idx].x;
            outZ = ledger.entries[idx].z;
            if (label && labelSize)
            {
                std::strncpy(label, ledger.entries[idx].label, labelSize - 1);
                label[labelSize - 1] = '\0';
            }
            if (structure)
                *structure = ledger.entries[idx].isStructure != 0;
            return true;
        }

        bool NearestStructure(int team, float x, float z, unsigned long long nowMs,
                              unsigned long long freshMs, float maxDist, float& outX, float& outZ,
                              char* label, size_t labelSize)
        {
            if (team < 0 || team >= kTeams)
                return false;
            const Ledger& ledger = g_Ledgers[team];
            const int idx = NearestStructure(ledger.entries, ledger.count, x, z, nowMs, freshMs, maxDist);
            if (idx < 0)
                return false;
            outX = ledger.entries[idx].x;
            outZ = ledger.entries[idx].z;
            if (label && labelSize)
            {
                std::strncpy(label, ledger.entries[idx].label, labelSize - 1);
                label[labelSize - 1] = '\0';
            }
            return true;
        }
    }
}
