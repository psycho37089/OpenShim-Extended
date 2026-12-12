// ai_credit_resync.cpp
// BZR Open Shim - [Fixes] AiCreditResync: restore the AI planner's credit
// total from the team's actual scrap when a long game has starved it.
//
// Engine facts (Redux 2.2.301 decompile; credit layout and feed path from
// ai_stranded_credit.cpp, stall mechanics from
// reverse_engineering/notes/ai_long_game_build_stall_20261109.md):
//   - The planner holds credit on the team AI object: credit[0] at ai+0xBC is
//     the team TOTAL, accounts 1..31 follow at ai+0xC0 + (a-1)*4. A build-list
//     node is consumed only when its ACCOUNT's slice >= cost and the consume
//     debits that slice and the total (FUN_00690fc0).
//   - Income feeds credit through Team::AddScrap, which CLAMPS at the team
//     scrap cap: once scrap sits full, no new credit ever arrives.
//   - A produced build debits the account and the total even when
//     Producer::StartBuild fails (R:006a4230.c:33-36 ignores its result), so
//     failed attempts leak the total below the scrap the team visibly owns.
//   - Combined, a team can sit with scrap 40/40, total 0, one node queued
//     forever: no builds, no orders, units frozen. AIStrandedCredit cannot
//     help here - it moves credit BETWEEN accounts keeping the total; a
//     zeroed total has nothing to move.
//
// Live confirmation 2026-12-12 (a loaded skirmish save): AI team 3 scrap
// 40/40, credit total 0, one node queued for minutes, zero movement. Writing
// the credit fields to the team scrap restarted node consumption, unit
// building (scavengers, two tanks, two turrets within 90 s), spending and
// movement within one tick.
//
// Fix: each tick, for every team with an AI object, when the credit total is
// below the team's current scrap, raise the total to the scrap and re-split
// accounts with the engine's own AIBuild_CreditDistribute (0x00692990, zero
// all, re-add the total through the budget split). Only ever raises, never
// lowers; the real scrap is untouched; at most one correction per team per
// cooldown. The player team (1) has no AI object and is not touched.
// Single player only: AI planning is simulation state and is not negotiated
// with peers, so a network game keeps the stock behaviour, like the other
// simulation-affecting [Fixes] entries.
#include "bzr_hooks.h"
#include "hook_engine.h"
#include "bzr_hooks_internal.h"
#include "bzr_options_ui.h"
#include "patcher.h"
#include "shim_log.h"
#include "ai_credit_resync.h"

#include <windows.h>
#include <cstdint>

namespace BZROpenShim
{
    namespace AiCreditResync
    {
        namespace
        {
            constexpr int kTeamCount = 16;
            constexpr uintptr_t kTeamScrapOffset = 0x16C;   // Team::GetScrap XORs
            constexpr uint32_t kScrapXor = 0x33333333u;
            constexpr uintptr_t kAiCreditTotal = 0xBC;      // credit[0] = team total
            constexpr DWORD kTickIntervalMs = 250;
            constexpr DWORD kTeamCooldownMs = 5000;
            constexpr DWORD kLogIntervalMs = 30000;

            using FnCreditDistribute = void(__cdecl*)(int team);

            uint32_t g_TeamTable = 0;      // Team* [16], row TeamPointerTable
            uint32_t g_AiTableSlot = 0;    // pointer to the AI object table
            uint32_t g_DistributeAddr = 0; // AIBuild_CreditDistribute
            bool g_Enabled = false;
            bool g_ConfigRead = false;
            bool g_BindFailed = false;
            bool g_Bound = false;
            DWORD g_LastTick = 0;
            DWORD g_LastLog = 0;
            DWORD g_LastCorrection[kTeamCount] = {};
            unsigned g_Corrections = 0;
            unsigned g_SuppressedSinceLog = 0;

            bool BindRows()
            {
                if (g_Bound)
                    return true;
                if (g_BindFailed)
                    return false;
                const HookEngine::EngineRow rows[] = {
                    { "TeamPointerTable", &g_TeamTable },
                    { "SkirmishAiTeamTable", &g_AiTableSlot },
                    { "AiBuildCreditDistribute", &g_DistributeAddr },
                };
                if (!HookEngine::BindEngineRows("AI credit resync", rows) || g_TeamTable == 0 ||
                    g_AiTableSlot == 0 || g_DistributeAddr == 0)
                {
                    g_BindFailed = true;
                    Log(L"[AICRESTORE] engine rows did not bind; resync disabled\n");
                    return false;
                }
                g_Bound = true;
                return true;
            }

            void ReadConfigOnce()
            {
                if (g_ConfigRead)
                    return;
                g_ConfigRead = true;
                bool cfg = false;
                g_Enabled = TryGetUserConfigBool(Hooks::kUserConfigFixesSection, "AiCreditResync", cfg) && cfg;
                Log(L"[AICRESTORE] AI planner credit resync %hs (single player only)\n",
                    g_Enabled ? "on" : "off");
            }
        }

        void Tick()
        {
            ReadConfigOnce();
            if (!g_Enabled)
                return;
            if (!Hooks::IsSinglePlayerSession())
                return;
            const DWORD now = GetTickCount();
            if (g_LastTick != 0 && now - g_LastTick < kTickIntervalMs)
                return;
            g_LastTick = now;
            if (!BindRows())
                return;

            const uint32_t base = *reinterpret_cast<const uint32_t*>(g_AiTableSlot);
            if (base == 0)
                return; // no AI in this mission

            unsigned correctedThisPass = 0;
            for (int team = 1; team < kTeamCount; ++team)
            {
                if (g_LastCorrection[team] != 0 && now - g_LastCorrection[team] < kTeamCooldownMs)
                    continue;
                __try
                {
                    const uint32_t teamPtr = reinterpret_cast<const uint32_t*>(g_TeamTable)[team];
                    if (teamPtr == 0)
                        continue;
                    const int scrap = *reinterpret_cast<const int*>(teamPtr + kTeamScrapOffset) ^
                                      static_cast<int>(kScrapXor);
                    if (scrap <= 0)
                        continue;
                    const uint32_t ai = reinterpret_cast<const uint32_t*>(base)[team];
                    if (ai == 0)
                        continue;
                    int* total = reinterpret_cast<int*>(static_cast<uintptr_t>(ai) + kAiCreditTotal);
                    if (*total >= scrap)
                        continue;
                    *total = scrap;
                    reinterpret_cast<FnCreditDistribute>(g_DistributeAddr)(team);
                    ++correctedThisPass;
                    g_LastCorrection[team] = now;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    // A slot tore down mid-walk; this team is skipped.
                    continue;
                }
            }

            if (correctedThisPass > 0)
            {
                g_Corrections += correctedThisPass;
                ++g_SuppressedSinceLog;
                if (g_LastLog == 0 || now - g_LastLog >= kLogIntervalMs)
                {
                    Log(L"[AICRESTORE] restored credit total from team scrap for %u team(s) (total %u, %u passes since last log)\n",
                        correctedThisPass, g_Corrections, g_SuppressedSinceLog);
                    g_LastLog = now;
                    g_SuppressedSinceLog = 0;
                }
            }
        }
    }
}
