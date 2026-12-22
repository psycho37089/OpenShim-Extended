// ai_commander.cpp
// BZR Open Shim - AI commander: M1 slice. See include/ai_commander.h for the
// summary; Docs/AI_INSTANT_ACTION_V2_DESIGN.md sections 2.3 / 4.3 / 5 and
// Docs/AI_COMMANDER_M1_SPIKE.md for the design and the live-run evidence.
//
// Composition rule (single writer, no compounding):
//   effective want = original .aip amount * AIPlanScale * need factor
// for the defense/offense accounts, and original * need factor for the
// economy account (the scale pass keeps the economy at plan values). The
// "original" and every write go through the AiPlanScale plan-wants service,
// so this module together with the scale pass is one writer. With every
// factor at 1.0 the commander writes exactly what the scale pass writes and
// changes nothing; factors returning to 1.0 restore the plan value on the
// same pass.
//
// Fair scouting (design 4.6): contacts only ever come from the arena scan,
// and only count when within kContactRadiusCm of an own object - a documented
// v0 stand-in for "one of ours could have seen it" until the sight model
// lands. Nothing is read from other teams' plans, queues or hidden state.
// Known v0 approximation: an allied second AI driving past counts as a
// contact; the alliance-mask test is a follow-up.

#include "ai_commander.h"
#include "ai_commander_policy.h"
#include "ai_plan_scale.h"

#include "bzr_hooks.h"
#include "bzr_hooks_internal.h"
#include "bzr_options_ui.h"
#include "engine_globals.h"
#include "hook_engine.h"
#include "live_object_gate.h"
#include "patcher.h"
#include "shim_log.h"
#include "skirmish.h"

#include <windows.h>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>

namespace BZROpenShim
{
    namespace AiCommander
    {
        namespace
        {
            constexpr int kTeams = 16;
            constexpr int kFirstAiTeam = 2;               // 0 = neutral, 1 = the local player
            constexpr DWORD kApplyMinPeriodMs = 250;      // the apply pass; the scan is heavier
            constexpr DWORD kScanPeriodMs = 2000;
            constexpr DWORD kLossMemoryMs = 60000;        // a loss stays "recent" a minute after the last one
            constexpr int kLogEveryScans = 15;            // ~30 s of game time at the 2 s scan

            // The world is centimetre-based (see AGENT_TOOLING.md coordinates
            // note), so 150 m = 15000 units. Contacts within this radius of any
            // own object count as "near the base".
            constexpr float kContactRadiusCm = 15000.0f;
            // kHysteresisBand lives in ai_commander_policy.h (tests pin it
            // against the loss floors).

            constexpr int kMaxTrackedPositions = 160;     // per side, per scan (documented clamp)
            constexpr int kArenaSlots = 0x1000;
            constexpr size_t kArenaStride = 0x400;
            constexpr size_t kSlotVtableOffset = 0x0;
            constexpr size_t kSlotSequenceOffset = 0x15C; // LiveObjectGate (freed slots zero it)
            constexpr size_t kSlotTeamOffset = 0x174;     // live-verified on the Steam build
            constexpr size_t kSlotObj76Offset = 0xF4;
            constexpr size_t kSlotClassOffset = 0xF8;
            constexpr size_t kClassOdfNameOffset = 0x30;
            constexpr size_t kObj76PositionSlot = 0x20;
            constexpr size_t kPositionOffset = 0x28;

            constexpr size_t kTeamScrapOffset = 0x16C;    // xor 0x33333333
            constexpr size_t kTeamPilotsOffset = 0x174;
            constexpr size_t kTeamPilotsMaxOffset = 0x178;
            constexpr uint32_t kTeamScrapXor = 0x33333333u;

            struct Vec3
            {
                float x, y, z;
            };

            struct WantSums
            {
                int scavengersWanted = 0;   // economy account, "scav" names
                int turretsWanted = 0;      // defense account, "turr" names
                int armyWanted = 0;         // offense account, every count
            };

            struct TeamScan
            {
                int scavengers = 0;
                int buildings = 0;
                int constructors = 0;
                int turrets = 0;
                int army = 0;
                Vec3 own[kMaxTrackedPositions];
                int ownCount = 0;
                Vec3 enemy[kMaxTrackedPositions];
                int enemyCount = 0;
            };

            struct TeamRuntime
            {
                TeamState state;
                WantSums wants;
                BankState bank;
                NeedFactors applied;
                bool hasApplied = false;
                bool sawContact = false;
                DWORD lastContactTick = 0;
                // Loss windows (design 4.3 "losses"): count drops seen between
                // scans; kept for kLossMemoryMs after the last one so a raid
                // keeps its weight once the attackers leave the contact radius.
                int unitsLost = 0;
                int buildingsLost = 0;
                DWORD lastUnitLossTick = 0;
                DWORD lastBuildingLossTick = 0;
            };

            bool g_Enabled = false;
            uint32_t g_LastAiTable = 0;
            DWORD g_LastScan = 0;
            DWORD g_LastApply = 0;
            int g_ScansSinceLog = 0;
            bool g_TableBound = false;
            uint32_t g_AiTableVar = 0;                     // pointer variable, patches.json "AiTeamTable"
            TeamRuntime g_Runtime[kTeams];

            const char* DifficultyLabel(int d)
            {
                switch (d)
                {
                case 0: return "Very Easy";
                case 1: return "Easy";
                case 2: return "Medium";
                case 3: return "Hard";
                case 4: return "Very Hard";
                default: return "game difficulty";
                }
            }

            // Role buckets (Role, ClassifyName, IsTurretFamilyName) live in the
            // policy header with their census-pinned tests - see
            // ai_commander_policy.h.

            void ScanArenaForTeam(uint32_t team, TeamScan& out)
            {
                const uintptr_t arena = EngineGlobals::GameObjectArena();
                if (arena == 0)
                    return;
                const uintptr_t mainBase =
                    reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
                for (int i = 0; i < kArenaSlots; ++i)
                {
                    const uintptr_t slot =
                        arena + static_cast<uintptr_t>(i) * kArenaStride;

                    int slotTeam = 0;
                    bool live = false;
                    __try
                    {
                        const uint32_t vtable =
                            *reinterpret_cast<const uint32_t*>(slot + kSlotVtableOffset);
                        const uint32_t sequence =
                            *reinterpret_cast<const uint32_t*>(slot + kSlotSequenceOffset);
                        live = LiveObjectGate::IsArenaSlotLive(vtable, mainBase, sequence);
                        if (live)
                            slotTeam = *reinterpret_cast<const int*>(slot + kSlotTeamOffset);
                    }
                    __except (EXCEPTION_EXECUTE_HANDLER)
                    {
                        continue;
                    }
                    if (!live || slotTeam <= 0)
                        continue;

                    Vec3 pos{ 0.0f, 0.0f, 0.0f };
                    bool hasPos = false;
                    __try
                    {
                        const uint32_t obj76 =
                            *reinterpret_cast<const uint32_t*>(slot + kSlotObj76Offset);
                        // Alignment plausibility: a stale slot field holds misaligned
                        // garbage (the 0xBDDF73BB-class first-chance AV logged in
                        // openshim_crash.log every session). Every real pointer is
                        // 4-aligned; the __try still backstops anything else.
                        if (obj76 != 0 && (obj76 & 3u) == 0)
                        {
                            const uint32_t root =
                                *reinterpret_cast<const uint32_t*>(obj76 + kObj76PositionSlot);
                            if (root != 0 && (root & 3u) == 0)
                            {
                                pos = *reinterpret_cast<const Vec3*>(root + kPositionOffset);
                                hasPos = true;
                            }
                        }
                    }
                    __except (EXCEPTION_EXECUTE_HANDLER)
                    {
                        hasPos = false;
                    }

                    if (slotTeam == static_cast<int>(team))
                    {
                        char name[24] = {};
                        __try
                        {
                            const uint32_t klass =
                                *reinterpret_cast<const uint32_t*>(slot + kSlotClassOffset);
                            if (klass != 0)
                            {
                                const char* src = reinterpret_cast<const char*>(
                                    klass + kClassOdfNameOffset);
                                for (int c = 0; c < 23 && src[c] != '\0'; ++c)
                                    name[c] = src[c];
                            }
                        }
                        __except (EXCEPTION_EXECUTE_HANDLER)
                        {
                            name[0] = '\0';
                        }
                        if (name[0] == '\0')
                            continue;

                        switch (ClassifyName(name))
                        {
                        case Role::Scavenger: ++out.scavengers; break;
                        case Role::Constructor: ++out.constructors; break;
                        case Role::Building: ++out.buildings; break;
                        case Role::Turret: ++out.turrets; break;
                        case Role::Mine: break;
                        case Role::Consumable: break;
                        case Role::Army: ++out.army; break;
                        }
                        if (hasPos && out.ownCount < kMaxTrackedPositions)
                            out.own[out.ownCount++] = pos;
                    }
                    else if (hasPos && out.enemyCount < kMaxTrackedPositions)
                    {
                        out.enemy[out.enemyCount++] = pos;
                    }
                }
            }

            int CountContacts(const TeamScan& scan)
            {
                if (scan.ownCount == 0 || scan.enemyCount == 0)
                    return 0;
                const float radius2 = kContactRadiusCm * kContactRadiusCm;
                int contacts = 0;
                for (int e = 0; e < scan.enemyCount; ++e)
                {
                    for (int o = 0; o < scan.ownCount; ++o)
                    {
                        const float dx = scan.enemy[e].x - scan.own[o].x;
                        const float dy = scan.enemy[e].y - scan.own[o].y;
                        const float dz = scan.enemy[e].z - scan.own[o].z;
                        if (dx * dx + dy * dy + dz * dz <= radius2)
                        {
                            ++contacts;
                            break;
                        }
                    }
                }
                return contacts;
            }

            // Plan want sums, by role. classId -> ODF name via the prereq
            // resolver; when it is unavailable (unbound build) the sums stay
            // zero and the policy reads as "nothing missing" (inert, safe).
            bool SumWantsCallback(const AiPlanScale::PlanWant& want, void* vctx)
            {
                auto* sums = static_cast<WantSums*>(vctx);
                char name[24] = {};
                if (!AipPrereqNameForId(static_cast<uint16_t>(want.classId), name, sizeof(name)))
                    return true;
                const int amount = *want.addr;
                if (want.level == 0 && std::strstr(name, "scav"))
                    sums->scavengersWanted += amount;
                else if (want.level == 1 && IsTurretFamilyName(name))
                    sums->turretsWanted += amount;
                else if (want.level == 2)
                    sums->armyWanted += amount;
                return true;
            }

            struct ApplyCtx
            {
                const NeedFactors* factors;
                const BankState* bank;
                int scavengers;
                int turrets;
            };

            bool ApplyWantCallback(const AiPlanScale::PlanWant& want, void* vctx)
            {
                const auto* ctx = static_cast<const ApplyCtx*>(vctx);
                float f = 1.0f;
                bool scaledAccount = false;
                if (want.level == 0)
                    f = ctx->factors->economy;          // the scale pass keeps the economy at plan values
                else if (want.level == 1)
                {
                    f = ctx->factors->defense;
                    scaledAccount = true;
                }
                else if (want.level == 2)
                {
                    f = ctx->factors->offense;
                    scaledAccount = true;
                }
                else
                    return true;

                int orig = AiPlanScale::OriginalOf(want.addr);
                if (orig < 0)
                    orig = *want.addr;                   // first sight
                const float base = static_cast<float>(orig) *
                    (scaledAccount ? static_cast<float>(AiPlanScale::CurrentScale()) : 1.0f);
                int target = static_cast<int>(base * f + 0.5f);
                if (target < 1)
                    target = 1;

                // Banking (v1.0.0.103, user's live match): while saving for the
                // next unit, close the discretionary wants - extra scavengers
                // beyond the floor, new gun towers - so the trickle
                // accumulates and the next army unit becomes affordable.
                // Pure decision in Policy::ComposeWantTarget.
                if (ctx->bank->saving && (want.level == 0 || want.level == 1))
                {
                    char name[24] = {};
                    if (AipPrereqNameForId(static_cast<uint16_t>(want.classId), name, sizeof(name)))
                    {
                        const bool isScav = (want.level == 0 && std::strstr(name, "scav") != nullptr);
                        const bool isTurret = (want.level == 1 && IsTurretFamilyName(name));
                        if (isScav || isTurret)
                            target = ComposeWantTarget(want.level, isScav, isTurret, target,
                                                       isScav ? ctx->scavengers : ctx->turrets, *ctx->bank);
                    }
                }
                AiPlanScale::WriteWant(want.addr, target);
                return true;
            }

            bool ReadTeamResources(int team, int& scrap, int& pilots, int& pilotsMax)
            {
                scrap = 0;
                pilots = 0;
                pilotsMax = 0;
                const uintptr_t table = EngineGlobals::TeamPointerTable();
                if (table == 0)
                    return false;
                __try
                {
                    const uint32_t teamPtr =
                        *reinterpret_cast<const uint32_t*>(table + team * 4);
                    if (teamPtr == 0)
                        return false;
                    scrap = static_cast<int>(
                        *reinterpret_cast<const uint32_t*>(teamPtr + kTeamScrapOffset) ^
                        kTeamScrapXor);
                    pilots = *reinterpret_cast<const int*>(teamPtr + kTeamPilotsOffset);
                    pilotsMax = *reinterpret_cast<const int*>(teamPtr + kTeamPilotsMaxOffset);
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return false;
                }
                return true;
            }

            void ApplyFactors(uint32_t teamAI, const TeamRuntime& rt)
            {
                ApplyCtx ctx{ &rt.applied, &rt.bank, rt.state.scavengers, rt.state.turrets };
                AiPlanScale::VisitTeamPlanWants(teamAI, &ApplyWantCallback, &ctx);
            }

            void ScanAndScoreTeam(uint32_t team, uint32_t teamAI, DWORD now, bool logThisScan)
            {
                TeamRuntime& rt = g_Runtime[team];
                TeamScan scan;
                ScanArenaForTeam(team, scan);

                int scrap = 0, pilots = 0, pilotsMax = 0;
                ReadTeamResources(static_cast<int>(team), scrap, pilots, pilotsMax);

                const int contacts = CountContacts(scan);
                if (contacts > 0)
                {
                    rt.lastContactTick = now;
                    rt.sawContact = true;
                }
                const DWORD ageMs = rt.sawContact ? (now - rt.lastContactTick) : 0x7FFFFFFFu;

                TeamState st;
                st.scrap = scrap;
                st.pilots = pilots;
                st.pilotsMax = pilotsMax;
                st.scavengers = scan.scavengers;
                st.buildings = scan.buildings;
                st.turrets = scan.turrets;
                st.army = scan.army;
                st.scavengersWanted = rt.wants.scavengersWanted;
                st.turretsWanted = rt.wants.turretsWanted;
                st.armyWanted = rt.wants.armyWanted;
                st.contactsNearBase = contacts;
                st.contactsAgeMs = ageMs > 0x7FFFFFFFu / 2 ? 0x7FFFFFFF : static_cast<int>(ageMs);

                // Loss windows (design 4.3 "losses"): count drops between scans
                // and keep them for a minute after the last one, so the policy
                // keeps the guard up after a raid even once the contact scan
                // goes quiet. Units = army (combat) only - a scavenger loss
                // already lifts the economy lever through the want deficit.
                // First scan after a reset: previous counts are zero, so a
                // full base does not register as losses.
                if (rt.state.army > st.army)
                {
                    rt.unitsLost += rt.state.army - st.army;
                    rt.lastUnitLossTick = now;
                }
                if (rt.state.buildings + rt.state.turrets > st.buildings + st.turrets)
                {
                    rt.buildingsLost += (rt.state.buildings + rt.state.turrets) - (st.buildings + st.turrets);
                    rt.lastBuildingLossTick = now;
                }
                if (rt.lastUnitLossTick != 0 && now - rt.lastUnitLossTick > kLossMemoryMs)
                    rt.unitsLost = 0;
                if (rt.lastBuildingLossTick != 0 && now - rt.lastBuildingLossTick > kLossMemoryMs)
                    rt.buildingsLost = 0;
                st.unitsLostRecent = rt.unitsLost;
                st.buildingsLostRecent = rt.buildingsLost;

                int difficulty = Skirmish::AiDifficultyForTeam(static_cast<int>(team));
                if (difficulty < 0)
                    difficulty = EngineGlobals::GameDifficulty(); // -1 = "Game setting": the live value
                if (difficulty < 0)
                    difficulty = 2;                      // slot unbound: Medium, the shipped default
                const DifficultyProfile profile = ProfileFor(difficulty);

                const NeedFactors computed = ComputeNeedFactors(st, profile);
                NeedFactors& applied = rt.applied;
                if (!rt.hasApplied)
                {
                    applied = computed;
                    rt.hasApplied = true;
                }
                else
                {
                    applied.economy = ApplyHysteresis(applied.economy, computed.economy, kHysteresisBand);
                    applied.defense = ApplyHysteresis(applied.defense, computed.defense, kHysteresisBand);
                    applied.offense = ApplyHysteresis(applied.offense, computed.offense, kHysteresisBand);
                }
                rt.state = st;
                rt.bank = ComputeBankState(st, profile);

                if (logThisScan)
                {
                    Log(L"[AICOMM] team %u (%hs): scrap %d pilots %d/%d scav %d/%d turr %d/%d army %d/%d contacts %d age %us -> econ %.2f def %.2f off %.2f (bank %d thr %d bldg %d cnst %d)%hs\n",
                        team,
                        DifficultyLabel(difficulty),
                        st.scrap,
                        st.pilots,
                        st.pilotsMax,
                        st.scavengers,
                        st.scavengersWanted,
                        st.turrets,
                        st.turretsWanted,
                        st.army,
                        st.armyWanted,
                        st.contactsNearBase,
                        st.contactsAgeMs > 100000 ? 999u : static_cast<unsigned>(st.contactsAgeMs / 1000),
                        applied.economy,
                        applied.defense,
                        applied.offense,
                        rt.bank.saving ? 1 : 0,
                        rt.bank.threatened ? 1 : 0,
                        st.buildings,
                        scan.constructors,
                        EconomyEmergency(st) ? " INCOME-EMERGENCY" : "");
                }
            }

            bool BindRowsOnce()
            {
                if (g_TableBound)
                    return true;
                const HookEngine::EngineRow rows[] = {
                    { "AiTeamTable", &g_AiTableVar },
                };
                if (!HookEngine::BindEngineRows("AI commander", rows) || g_AiTableVar == 0)
                {
                    Log(L"[AICOMM] AiTeamTable did not bind; commander disabled\n");
                    g_Enabled = false;
                    return false;
                }
                g_TableBound = true;
                return true;
            }
        }

        void Tick()
        {
            if (!g_Enabled || !Hooks::IsSinglePlayerSession())
                return;
            const DWORD now = GetTickCount();
            if (g_LastApply != 0 && now - g_LastApply < kApplyMinPeriodMs)
                return;
            g_LastApply = now;

            if (!BindRowsOnce())
                return;
            const uint32_t table = *reinterpret_cast<const uint32_t*>(g_AiTableVar);
            if (table == 0)
                return;                                  // no AI in this scene
            if (table != g_LastAiTable)
            {
                // A new mission (or a reloaded plan) lays out fresh wants; the
                // per-team runtime belongs to the previous one.
                for (int t = 0; t < kTeams; ++t)
                    g_Runtime[t] = TeamRuntime{};
                g_LastAiTable = table;
                g_LastScan = 0;
            }

            const bool scanDue = (g_LastScan == 0 || now - g_LastScan >= kScanPeriodMs);
            if (scanDue)
            {
                g_LastScan = now;
                ++g_ScansSinceLog;
            }

            bool loggedThisScan = false;
            for (int team = kFirstAiTeam; team < kTeams; ++team)
            {
                const uint32_t ai =
                    *reinterpret_cast<const uint32_t*>(table + static_cast<uintptr_t>(team) * 4);
                if (ai == 0)
                    continue;

                if (scanDue)
                {
                    TeamRuntime& rt = g_Runtime[team];
                    rt.wants = WantSums{};
                    AiPlanScale::VisitTeamPlanWants(ai, &SumWantsCallback, &rt.wants);

                    const bool logThisScan =
                        (g_ScansSinceLog >= kLogEveryScans) && !loggedThisScan;
                    ScanAndScoreTeam(static_cast<uint32_t>(team), ai, now, logThisScan);
                    if (logThisScan)
                        loggedThisScan = true;
                }

                ApplyFactors(ai, g_Runtime[team]);
            }
            if (scanDue && g_ScansSinceLog >= kLogEveryScans)
                g_ScansSinceLog = 0;
        }
    }

    namespace Hooks
    {
        void InitializeAiCommanderConfig()
        {
            static bool s_ConfigRead = false;
            if (s_ConfigRead)
                return;
            s_ConfigRead = true;

            bool enabled = false;
            std::string text;
            if (TryGetUserConfigString("Gameplay", "AiCommander", text))
                enabled = std::atoi(text.c_str()) != 0;
            enabled = enabled && !EnvFlagEnabled("OPENSHIM_DISABLE_AI_COMMANDER");

            AiCommander::g_Enabled = enabled;
            Log(L"[AICOMM] AI commander %hs ([Gameplay] AiCommander; single-player; needs drive the defense/offense accounts; see Docs/AI_COMMANDER_M1_SPIKE.md)\n",
                enabled ? "active" : "off");
        }
    }
}
