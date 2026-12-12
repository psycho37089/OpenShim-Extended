// ai_plan_scale.cpp
// BZR Open Shim - [Gameplay] AIPlanScale (single-player only, default 1 = off).
//
// The ten-of-a-kind ceiling is a player-team rule, not an engine rule:
// TeamHasFreeSlot (FUN_00464140) returns true for every team that is not the
// local player's team, and the AI's construction orders only append to a
// 40-node queue (FUN_00690df0) - nothing caps the AI. What keeps the enemy base
// at six gun towers is its own plan data (inst01.aip: svturr NUMBER_TO_HAVE 6;
// the largest amount in any shipped .aip is 6). AIPlanScale multiplies those
// plan amounts, so the AI can want past ten, exactly like the player's
// extended caps allow.
//
// The plan lives in a per-team account table at teamAI+0xB4 (teamAI is found
// through the AiTeamTable pointer at 0x00920F04):
//   level    = pointer to {int count; Entry* entries}, 32 levels
//   entry    = {.., int type at +4, int subCount at +8, sub* at +0xC}, 0x10 wide
//   sub      = {u16 class, ..., goal at +4 (type 0) / +8 (type 1)}, 0x0C wide
// FUN_00691860 walks the levels and dispatches on the type; FUN_006912b0 reads
// the type-0 goals (NUMBER_TO_HAVE) at +4, FUN_00691390 the type-1 goals
// (NUMBER_TO_BUILD) at +8. Types 2 and 3 are RATIO expressions (FUN_00691660
// orders one matching unit per pass), so they are left alone. Amounts of 1 are
// unique items (a recycler) and keep their count; every amount >= 2 scales,
// clamped to kMaxAmount.
//
// Scaling is applied in place, once per address: the original value is
// remembered, every later pass rewrites orig * scale, so repeated ticks (and a
// SetAIP rebuild that lands on the same address) cannot compound. Planning is
// part of the simulation and is not negotiated with peers, so the feature
// stands down in a network game like the other simulation-affecting entries.
#include "ai_plan_scale.h"

#include "bzr_hooks.h"
#include "hook_engine.h"
#include "bzr_hooks_internal.h"
#include "bzr_options_ui.h"
#include "patcher.h"
#include "shim_log.h"

#include <windows.h>
#include <cstdint>
#include <cstdlib>

namespace BZROpenShim
{
    namespace AiPlanScale
    {
        namespace
        {
            constexpr int kTeamCount = 16;
            constexpr uintptr_t kPlanTableOffset = 0xB4;   // teamAI + 0xB4 = level* [32]
            constexpr int kLevels = 32;
            constexpr size_t kEntryStride = 0x10;
            constexpr int kMaxSubCount = 64;
            constexpr int kMaxEntryCount = 64;
            constexpr int kMinAmount = 2;                  // 1 = unique, never scaled
            constexpr int kMaxAmount = 60;                 // a goal, not an army count
            // The first account (level 0) is the economy in every shipped and
            // generated plan; it stays at its plan values (a scavenger swarm
            // is not a bigger army).
            constexpr int kEconomyLevel = 0;
            constexpr int kMaxRemembered = 512;
            constexpr DWORD kIntervalMs = 500;

            bool g_Enabled = false;
            int g_Scale = 1;
            DWORD g_LastTick = 0;
            uint32_t g_LastTable = 0;                       // AI team table the amounts belong to
            uint32_t g_TeamTableAddr = 0;                   // 0x00920F04, pointer variable
            bool g_RowsBound = false;
            int g_TotalScaled = 0;
            bool g_LoggedOnce = false;

            // want address -> the amount the .aip actually asked for.
            uintptr_t g_WantAddr[kMaxRemembered];
            int g_WantOrig[kMaxRemembered];
            int g_WantCount = 0;

            int RememberedOriginal(uintptr_t addr)
            {
                for (int i = 0; i < g_WantCount; ++i)
                {
                    if (g_WantAddr[i] == addr)
                        return g_WantOrig[i];
                }
                return -1;
            }

            void Remember(uintptr_t addr, int orig)
            {
                if (g_WantCount < kMaxRemembered)
                {
                    g_WantAddr[g_WantCount] = addr;
                    g_WantOrig[g_WantCount] = orig;
                    ++g_WantCount;
                }
            }

            // The shared walk behind both the scale pass and the commander:
            // visits every live want of one team's plan. Self-contained SEH so
            // callers cannot fault on a table that went away mid-walk; no C++
            // objects cross the frame.
            int VisitPlanWantsImpl(uint32_t teamAI, bool (*fn)(const PlanWant&, void*), void* ctx)
            {
                int visited = 0;
                __try
                {
                    const uintptr_t plan = *reinterpret_cast<const uint32_t*>(teamAI + kPlanTableOffset);
                    if (plan == 0)
                        return 0;
                    for (int level = 0; level < kLevels; ++level)
                    {
                        const uint32_t levelPtr = *reinterpret_cast<const uint32_t*>(plan + level * 4);
                        if (levelPtr == 0)
                            continue;
                        const int entryCount = *reinterpret_cast<const int*>(levelPtr);
                        if (entryCount <= 0 || entryCount > kMaxEntryCount)
                            continue;
                        const uint32_t entries = *reinterpret_cast<const uint32_t*>(levelPtr + 4);
                        if (entries == 0)
                            continue;
                        for (int e = 0; e < entryCount; ++e)
                        {
                            const uintptr_t entry = entries + static_cast<uintptr_t>(e) * kEntryStride;
                            const int type = *reinterpret_cast<const int*>(entry + 4);
                            if (type != 0 && type != 1)
                                continue; // RATIO expressions are not counts.
                            const int subCount = *reinterpret_cast<const int*>(entry + 8);
                            if (subCount <= 0 || subCount > kMaxSubCount)
                                continue;
                            const uint32_t subs = *reinterpret_cast<const uint32_t*>(entry + 0xC);
                            if (subs == 0)
                                continue;
                            for (int s = 0; s < subCount; ++s)
                            {
                                const uintptr_t sub = subs + static_cast<uintptr_t>(s) * 0xC;
                                const int classId = *reinterpret_cast<const uint16_t*>(sub);
                                // Sanity: a prereq/class id is a small index; this
                                // also keeps a wrong table layout from reaching
                                // callers as a plausibly-typed record.
                                if (classId <= 0 || classId >= 0x2000)
                                    continue;
                                PlanWant want;
                                want.level = level;
                                want.classId = classId;
                                want.type = type;
                                want.addr = reinterpret_cast<int*>(sub + (type == 0 ? 4 : 8));
                                ++visited;
                                if (!fn(want, ctx))
                                    return visited;
                            }
                        }
                    }
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    // A table went away mid-walk; report what was seen so far.
                }
                return visited;
            }

            struct ScalePassCtx
            {
                int changed;
            };

            // The scale pass, as a visitor over the shared walk.
            bool ScaleWantPass(const PlanWant& want, void* vctx)
            {
                // Level 0 is the first account in every shipped and generated
                // plan: the economy line (scavengers, factory, constructor,
                // barracks - UNIT_CONSTRUCTION_PROGRAM lists Economy, Defense,
                // Offense in that order). Multiplying the economy turns the AI
                // into a scavenger swarm that eats the start budget and starves
                // the base (live run: 35 wanted scavengers, zero gun towers).
                // The army accounts (defense, offense) scale; the economy runs
                // at its plan values.
                if (want.level == kEconomyLevel)
                    return true;
                auto* const ctx = static_cast<ScalePassCtx*>(vctx);
                const uintptr_t a = reinterpret_cast<uintptr_t>(want.addr);
                int orig = RememberedOriginal(a);
                if (orig < 0)
                {
                    orig = *want.addr; // first sight: the parsed .aip amount
                    if (orig < kMinAmount || orig > 200)
                        return true; // unique item (1) or implausible value
                    Remember(a, orig);
                }
                int scaled = orig * g_Scale;
                if (scaled > kMaxAmount)
                    scaled = kMaxAmount;
                if (*want.addr != scaled)
                {
                    *want.addr = scaled;
                    ctx->changed++;
                }
                return true;
            }

            // Returns the number of amounts it changed on this team.
            int ScaleTeamPlan(uint32_t teamAI)
            {
                ScalePassCtx ctx{0};
                VisitPlanWantsImpl(teamAI, &ScaleWantPass, &ctx);
                return ctx.changed;
            }

            bool BindRows()
            {
                if (g_RowsBound)
                    return true;
                const HookEngine::EngineRow rows[] = {
                    { "AiTeamTable", &g_TeamTableAddr },
                };
                if (!HookEngine::BindEngineRows("AI plan scale", rows) || g_TeamTableAddr == 0)
                {
                    Log(L"[AIPLAN] AiTeamTable did not bind; plan scale disabled\n");
                    g_Enabled = false;
                    return false;
                }
                g_RowsBound = true;
                return true;
            }
        }

        int CurrentScale()
        {
            return g_Scale;
        }

        // --- Plan-wants service (public) ---------------------------------------

        int VisitTeamPlanWants(uint32_t teamAI, bool (*fn)(const PlanWant&, void*), void* ctx)
        {
            if (teamAI == 0 || fn == nullptr)
                return 0;
            return VisitPlanWantsImpl(teamAI, fn, ctx);
        }

        int OriginalOf(int* addr)
        {
            return RememberedOriginal(reinterpret_cast<uintptr_t>(addr));
        }

        void WriteWant(int* addr, int value)
        {
            if (value < 0)
                value = 0;
            if (value > kMaxAmount)
                value = kMaxAmount;
            const uintptr_t a = reinterpret_cast<uintptr_t>(addr);
            if (RememberedOriginal(a) < 0)
            {
                const int cur = *addr;
                if (cur >= 0 && cur <= 200)
                    Remember(a, cur);
            }
            if (*addr != value)
                *addr = value;
        }

        void ResetForSessionChange()
        {
            g_WantCount = 0;
            g_LastTick = 0;
            g_TotalScaled = 0;
        }

        void Tick()
        {
            if (!g_Enabled || g_Scale <= 1 || !Hooks::IsSinglePlayerSession())
                return;
            const DWORD now = GetTickCount();
            if (g_LastTick != 0 && now - g_LastTick < kIntervalMs)
                return;
            g_LastTick = now;
            if (!BindRows())
                return;
            const uint32_t table = *reinterpret_cast<const uint32_t*>(g_TeamTableAddr);
            if (table == 0)
                return; // no AI in this scene
            if (table != g_LastTable)
            {
                // A new mission (or a reloaded plan) allocates a fresh table and
                // a fresh set of amounts; the remembered originals belong to
                // the previous one.
                ResetForSessionChange();
                g_LastTable = table;
            }
            int scaledThisPass = 0;
            __try
            {
                for (int team = 0; team < kTeamCount; ++team)
                {
                    const uint32_t ai = *reinterpret_cast<const uint32_t*>(table + static_cast<uintptr_t>(team) * 4);
                    if (ai == 0)
                        continue;
                    scaledThisPass += ScaleTeamPlan(ai);
                }
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return; // a table went away mid-walk; the next tick retries
            }
            if (scaledThisPass > 0 || (g_TotalScaled == 0 && g_WantCount > 0))
            {
                g_TotalScaled += scaledThisPass;
            }
            if (g_WantCount > 0 && !g_LoggedOnce)
            {
                g_LoggedOnce = true;
                Log(L"[AIPLAN] AI plan scaled x%d: %d plan amount(s) raised (economy account kept at plan values, unique amounts of 1 kept, ratio entries untouched; single-player)\n",
                    g_Scale, g_WantCount);
            }
        }

        void Configure(int scale, bool enabled)
        {
            g_Scale = (scale >= 1 && scale <= 10) ? scale : 1;
            g_Enabled = enabled && g_Scale > 1;
        }

        // The settings row's apply: re-read [Gameplay] AIPlanScale from the ini
        // just written, then let the next tick rewrite the live plans.
        void RequestReload()
        {
            int scale = 1;
            std::string text;
            if (TryGetUserConfigString("Gameplay", "AIPlanScale", text))
            {
                const int parsed = std::atoi(text.c_str());
                if (parsed >= 1 && parsed <= 10)
                    scale = parsed;
            }
            const bool enabled = scale > 1 && !EnvFlagEnabled("OPENSHIM_DISABLE_AI_PLAN_SCALE");
            Configure(scale, enabled);
            g_LastTick = 0;
            Log(L"[AIPLAN] AI plan scale x%d (%hs; applied live)\n", scale, enabled ? "active" : "off");
        }
    }

    namespace Hooks
    {
        void InitializeAiPlanScaleConfig()
        {
            static bool s_ConfigRead = false;
            if (s_ConfigRead)
                return;
            s_ConfigRead = true;

            int scale = 1;
            std::string text;
            if (TryGetUserConfigString("Gameplay", "AIPlanScale", text))
            {
                const int parsed = std::atoi(text.c_str());
                if (parsed >= 1 && parsed <= 10)
                    scale = parsed;
                else
                    Log(L"[AIPLAN] [Gameplay] AIPlanScale=%hs outside 1..10; using 1 (stock)\n", text.c_str());
            }
            const bool enabled = scale > 1 && !EnvFlagEnabled("OPENSHIM_DISABLE_AI_PLAN_SCALE");
            AiPlanScale::Configure(scale, enabled);
            Log(L"[AIPLAN] AI plan scale x%d (%hs; single-player; .aip NUMBER_TO_HAVE/NUMBER_TO_BUILD amounts >= 2)\n",
                scale, enabled ? "active" : "off");
        }
    }
}
