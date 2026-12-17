// load_sentinel.cpp
// BZR Open Shim - live-load sentinel. A 30 s census of live objects per
// (team, ODF) that names runaway spawners in the log before they melt the
// frame: the 2026-12-16 Campaign Reimagined paratrooper flood (+~900 people
// at one drop point, fps under 1) took hours to pin down from logs alone;
// this turns the next one into a one-line diagnosis. Also warns as the live
// object total approaches the ~1300-object zone where that world froze.
//
// Diagnostics only: reads the game object arena, writes log lines. Never
// touches game state, so it runs everywhere with no engine rows to bind.
// [Diagnostics] LoadSentinel (default ON).
#include "bzr_hooks_internal.h"
#include "bzr_object_layout.h"
#include "engine_globals.h"
#include "live_object_gate.h"
#include "load_sentinel_policy.h"
#include "openshim_ini.h"
#include "shim_log.h"

#include <Windows.h>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace BZROpenShim::Hooks
{
    namespace
    {
        namespace Policy = LoadSentinelPolicy;

        constexpr char kComponent[] = "guard";
        constexpr size_t kArenaSlotSize = 0x400;
        constexpr size_t kArenaSlots = 4096;
        constexpr size_t kObjClassOffset = 0xF8;  // GameObjectClass*
        constexpr size_t kObjSequenceOffset = 0x15C; // liveness (0 = free slot)
        constexpr size_t kObjTeamOffset = 0x174;  // int team number
        constexpr size_t kClassOdfOffset = 0x30;  // char[8] ODF name
        constexpr int kMaxEntries = 96;
        constexpr ULONGLONG kCensusIntervalMs = 30000;

        struct Entry
        {
            int team;
            char odf[9];
            int count;
        };

        Entry g_prev[kMaxEntries] = {};
        int g_prevCount = 0;
        ULONGLONG g_lastCensus = 0;
        bool g_firstDone = false;
        bool g_enabled = true;
        volatile long g_alertBudget = 8;

        bool IsLiveSlot(uintptr_t slot, uintptr_t mainBase)
        {
            uintptr_t vtable = 0;
            uint32_t sequence = 0;
            __try
            {
                vtable = *reinterpret_cast<const uintptr_t*>(slot);
                sequence = *reinterpret_cast<const uint32_t*>(slot + kObjSequenceOffset);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
            return LiveObjectGate::IsArenaSlotLive(vtable, mainBase, sequence);
        }

        int Find(Entry* table, int count, int team, const char* odf)
        {
            for (int i = 0; i < count; ++i)
                if (table[i].team == team && std::strncmp(table[i].odf, odf, 8) == 0)
                    return i;
            return -1;
        }

        void Census()
        {
            const uintptr_t arena = EngineGlobals::GameObjectArena();
            const uintptr_t mainBase = GetMainModuleBase();
            if (arena == 0 || mainBase == 0)
                return;

            Entry nowTable[kMaxEntries] = {};
            int nowCount = 0;
            int total = 0;
            __try
            {
                for (size_t i = 0; i < kArenaSlots; ++i)
                {
                    const uintptr_t slot = arena + i * kArenaSlotSize;
                    if (!IsLiveSlot(slot, mainBase))
                        continue;
                    ++total;
                    const uintptr_t cls = *reinterpret_cast<const uintptr_t*>(slot + kObjClassOffset);
                    if (cls < mainBase)
                        continue;
                    char odf[9] = {};
                    std::memcpy(odf, reinterpret_cast<const void*>(cls + kClassOdfOffset), 8);
                    if (odf[0] == '\0')
                        continue;
                    const int team = *reinterpret_cast<const int*>(slot + kObjTeamOffset);
                    int idx = Find(nowTable, nowCount, team, odf);
                    if (idx < 0)
                    {
                        if (nowCount >= kMaxEntries)
                            continue;
                        idx = nowCount++;
                        nowTable[idx].team = team;
                        std::strncpy(nowTable[idx].odf, odf, 8);
                        nowTable[idx].count = 0;
                    }
                    ++nowTable[idx].count;
                }
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return;
            }

            // Growth alerts: compare against the previous census.
            if (g_firstDone && g_alertBudget > 0)
            {
                for (int i = 0; i < nowCount && g_alertBudget > 0; ++i)
                {
                    int prevCount = 0;
                    const int p = Find(g_prev, g_prevCount, nowTable[i].team, nowTable[i].odf);
                    if (p >= 0)
                        prevCount = g_prev[p].count;
                    const int delta = nowTable[i].count - prevCount;
                    if (Policy::ShouldAlertGrowth(delta, total))
                    {
                        --g_alertBudget;
                        LogShimA(LogLevel::Warn, kComponent,
                                 "[GUARD] odf=%.8s team=%d +%d in 30 s (this class now %d, live objects %d) - "
                                 "possible runaway spawner",
                                 nowTable[i].odf, nowTable[i].team, delta, nowTable[i].count, total);
                    }
                }
            }

            // Total-size warnings, one per crossing (the level change gates it).
            if (Policy::CapLevel(total) > 0 && g_alertBudget > 0)
            {
                static int s_lastLevel = 0;
                const int level = Policy::CapLevel(total);
                if (level > s_lastLevel)
                {
                    s_lastLevel = level;
                    --g_alertBudget;
                    LogShimA(LogLevel::Warn, kComponent,
                             "[GUARD] live objects %d%s - the 2026-12-16 meltdown froze at ~1300/%d persons",
                             total, level >= 2 ? " (past the freeze-zone entry)" : "", 960);
                }
            }

            std::memcpy(g_prev, nowTable, sizeof(nowTable));
            g_prevCount = nowCount;
            g_firstDone = true;
            LogShimA(LogLevel::Info, kComponent, "[GUARD] census: %d live objects, %d (team,odf) classes", total,
                     nowCount);
        }
    }

    void TickLoadSentinel()
    {
        static bool s_configRead = false;
        if (!s_configRead)
        {
            bool value = false;
            g_enabled = TryGetUserConfigBool("Diagnostics", "LoadSentinel", value) ? value : true;
            s_configRead = true;
            LogShimA(LogLevel::Info, kComponent, "[GUARD] load sentinel %s", g_enabled ? "on" : "off");
        }
        if (!g_enabled)
            return;
        const ULONGLONG now = GetTickCount64();
        if (g_lastCensus != 0 && now - g_lastCensus < kCensusIntervalMs)
            return;
        g_lastCensus = now;
        Census();
    }
}
