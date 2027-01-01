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
#include "ai_memory.h"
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
            constexpr size_t kTeamScrapMaxOffset = 0x170; // maxScrap (Team::AddScrap clamps to it; team_regen.cpp)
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
                int factories = 0;          // ODF stem *muf (expansion, 2026-12-23)
                int armories = 0;           // ODF stem *slf
                int silos = 0;              // ODF stem *silo (scrap silo)
                int barracks = 0;           // ODF stem *barr (pilot cap: 10 + 5 each)
                int freeGeysers = 0;        // geyser census: free geysers map-wide
                Vec3 own[kMaxTrackedPositions];
                int ownCount = 0;
                Vec3 base[kMaxTrackedPositions];   // own buildings, turrets, mines: the base, not the army
                int baseCount = 0;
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
                // Economy-ceiling streaks (2026-12-24): consecutive scans at the
                // scrap / pilot cap; kCeilingScans of them = "keeps hitting it".
                int scrapCeilingStreak = 0;
                int pilotCeilingStreak = 0;
            };

            bool g_Enabled = false;
            uint32_t g_LastAiTable = 0;
            float g_TimeGrowth = 1.0f;
            DWORD g_MissionStartTick = 0;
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
                // 1.1.0.165 (live check 2026-12-25): every other team counted as
                // an enemy, so an allied AI's "contacts" were the player's own
                // units at its base (thr=1, def 2.00, never calm). Teams allied
                // through Team::dwAllies (+0x17C, bit = team number; live:
                // teams 1+2 = 0x7) are not enemies.
                uint32_t alliesMask = 0;
                {
                    const uintptr_t teamTable = EngineGlobals::TeamPointerTable();
                    if (teamTable != 0)
                    {
                        __try
                        {
                            const uint32_t teamPtr = *reinterpret_cast<const uint32_t*>(teamTable + team * 4);
                            if (teamPtr != 0)
                                alliesMask = *reinterpret_cast<const uint32_t*>(teamPtr + 0x17C);
                        }
                        __except (EXCEPTION_EXECUTE_HANDLER)
                        {
                            alliesMask = 0;
                        }
                    }
                }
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

                        const Role role = ClassifyName(name);
                        switch (role)
                        {
                        case Role::Scavenger: ++out.scavengers; break;
                        case Role::Constructor: ++out.constructors; break;
                        case Role::Building: ++out.buildings; break;
                        case Role::Turret: ++out.turrets; break;
                        case Role::Mine: break;
                        case Role::Consumable: break;
                        case Role::Army: ++out.army; break;
                        }
                        const int producerClass = ProducerClassOfName(name);
                        if (producerClass == 1)
                            ++out.factories;
                        else if (producerClass == 2)
                            ++out.armories;
                        if (std::strstr(name, "silo") != nullptr)
                            ++out.silos;
                        if (std::strstr(name, "barr") != nullptr)
                            ++out.barracks;
                        if (hasPos && out.ownCount < kMaxTrackedPositions)
                            out.own[out.ownCount++] = pos;
                        // Base contacts (2026-12-24): only static objects (buildings,
                        // turrets) count as "the base" for the threat memory, so an
                        // army fighting away from home no longer keeps the commander
                        // threatened (the 2026-12-23 watch: thr=1 for a whole match
                        // while its army fought; the calm-gated expansion never ran).
                        if (hasPos && (role == Role::Building || role == Role::Turret) &&
                            out.baseCount < kMaxTrackedPositions)
                            out.base[out.baseCount++] = pos;
                    }
                    else if (hasPos && out.enemyCount < kMaxTrackedPositions && slotTeam > 0 && slotTeam < 32 &&
                             ((alliesMask >> slotTeam) & 1u) == 0)
                    {
                        out.enemy[out.enemyCount++] = pos;
                    }
                }
            }

            int CountContacts(const Vec3* ownPoints, int ownPointCount, const TeamScan& scan)
            {
                if (ownPointCount == 0 || scan.enemyCount == 0)
                    return 0;
                const float radius2 = kContactRadiusCm * kContactRadiusCm;
                int contacts = 0;
                for (int e = 0; e < scan.enemyCount; ++e)
                {
                    for (int o = 0; o < ownPointCount; ++o)
                    {
                        const float dx = scan.enemy[e].x - ownPoints[o].x;
                        const float dy = scan.enemy[e].y - ownPoints[o].y;
                        const float dz = scan.enemy[e].z - ownPoints[o].z;
                        if (dx * dx + dy * dy + dz * dz <= radius2)
                        {
                            ++contacts;
                            break;
                        }
                    }
                }
                return contacts;
            }

            // ---- Geyser census (expansion input, 2026-12-23) -------------------
            // Same geyser identity the ScrapRegen option documents: map objects
            // labelled "geyser" (ODF eggeizr1). A geyser is claimed while a
            // recycler, factory or armory of ANY team stands within
            // kGeyserClaimCm and counts for expansion when free. One arena pass
            // per scan, shared by every team.
            struct GeyserCensus
            {
                static constexpr int kMaxGeysers = 128;
                static constexpr int kMaxProducers = 128;
                float gx[kMaxGeysers] = {};
                float gz[kMaxGeysers] = {};
                int geyserCount = 0;
                float px[kMaxProducers] = {};
                float pz[kMaxProducers] = {};
                int producerCount = 0;
            };

            void FillGeyserCensus(GeyserCensus& out)
            {
                out = GeyserCensus{};
                const uintptr_t arena = EngineGlobals::GameObjectArena();
                if (arena == 0)
                    return;
                const uintptr_t mainBase =
                    reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
                for (int i = 0; i < kArenaSlots; ++i)
                {
                    const uintptr_t slot = arena + static_cast<uintptr_t>(i) * kArenaStride;
                    bool live = false;
                    __try
                    {
                        const uint32_t vtable =
                            *reinterpret_cast<const uint32_t*>(slot + kSlotVtableOffset);
                        const uint32_t sequence =
                            *reinterpret_cast<const uint32_t*>(slot + kSlotSequenceOffset);
                        live = LiveObjectGate::IsArenaSlotLive(vtable, mainBase, sequence);
                    }
                    __except (EXCEPTION_EXECUTE_HANDLER)
                    {
                        continue;
                    }
                    if (!live)
                        continue;
                    void* const object = reinterpret_cast<void*>(slot);
                    char label[24] = {};
                    char odf[24] = {};
                    const bool hasOdf = Hooks::TryGetCraftOdfName(object, odf, sizeof(odf));
                    const bool hasLabel = Hooks::TryGetCraftClassLabel(object, label, sizeof(label));
                    const bool isGeyser = (hasLabel && std::strcmp(label, "geyser") == 0) ||
                                          (hasOdf && std::strstr(odf, "geizr") != nullptr);
                    const bool isProducer = hasLabel &&
                        (std::strcmp(label, "recycler") == 0 || std::strcmp(label, "factory") == 0 ||
                         std::strcmp(label, "armory") == 0);
                    if (!isGeyser && !isProducer)
                        continue;
                    float position[3] = {};
                    if (!Hooks::TryGetGameObjectWorldPosition(object, position))
                        continue;
                    if (isGeyser)
                    {
                        if (out.geyserCount < GeyserCensus::kMaxGeysers)
                        {
                            out.gx[out.geyserCount] = position[0];
                            out.gz[out.geyserCount] = position[2];
                            ++out.geyserCount;
                        }
                    }
                    else if (out.producerCount < GeyserCensus::kMaxProducers)
                    {
                        out.px[out.producerCount] = position[0];
                        out.pz[out.producerCount] = position[2];
                        ++out.producerCount;
                    }
                }
            }

            // Every geyser that is free map-wide (no producer of any team within
            // kGeyserClaimCm). Map-wide on purpose (2026-12-24): with ScrapRegen
            // a producer on a geyser trickles scrap, so each open geyser is an
            // income source - the user asked the AI to "see any open geysers and
            // think that's a source of scrap because of the regen".
            int CountFreeGeysers(const GeyserCensus& census)
            {
                const float claim2 = kGeyserClaimCm * kGeyserClaimCm;
                int free = 0;
                for (int g = 0; g < census.geyserCount; ++g)
                {
                    bool claimed = false;
                    for (int p = 0; p < census.producerCount && !claimed; ++p)
                    {
                        const float dx = census.px[p] - census.gx[g];
                        const float dz = census.pz[p] - census.gz[g];
                        if (dx * dx + dz * dz <= claim2)
                            claimed = true;
                    }
                    if (!claimed)
                        ++free;
                }
                return free;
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
                const TeamState* state;
                float growth;               // TimeGrowthFactor: scales every plan want with match time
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
                // Time growth (2026-12-24): the longer the match runs the stronger
                // the AI grows - every plan want scales by the growth factor.
                if (ctx->growth > 1.0f)
                    target = static_cast<int>(static_cast<float>(target) * ctx->growth + 0.5f);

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

                // Expansion (live ask 2026-12-23): while the base is calm and
                // the scrap is past the reserve, raise the plan's producer
                // wants (factory *muf, armory *slf) toward one producer per
                // free geyser near the base, up to the cap. The plan target
                // returns the moment the condition stops holding.
                {
                    char pname[24] = {};
                    if (AipPrereqNameForId(static_cast<uint16_t>(want.classId), pname, sizeof(pname)))
                    {
                        const int producerClass = ProducerClassOfName(pname);
                        if (producerClass != 0)
                        {
                            const int cap = producerClass == 1 ? kExpansionMaxFactories : kExpansionMaxArmories;
                            const int owned = producerClass == 1 ? ctx->state->factories : ctx->state->armories;
                            target = ExpansionProducerWant(target, owned, cap, ctx->state->freeGeysers,
                                                           !ctx->bank->threatened, ctx->state->scrap,
                                                           ctx->state->scrapMax, EconomyEmergency(*ctx->state));
                        }
                        else if (std::strstr(pname, "silo") != nullptr)
                        {
                            // 1.1.0.192 (user): 60% of the cap is "surplus": rich
                            // opens the silo want too, not only a hit ceiling.
                            const bool rich = RichForBuild(ctx->state->scrap, ctx->state->scrapMax);
                            target = ExpansionSiloWant(target, ctx->state->silos,
                                                       ctx->state->scrapAtCeiling != 0 || rich,
                                                       !ctx->bank->threatened, EconomyEmergency(*ctx->state));
                        }
                        else if (std::strstr(pname, "barr") != nullptr)
                        {
                            const bool rich = RichForBuild(ctx->state->scrap, ctx->state->scrapMax);
                            target = ExpansionBarracksWant(target, ctx->state->barracks,
                                                           ctx->state->pilotsAtCeiling != 0 || rich,
                                                           !ctx->bank->threatened, EconomyEmergency(*ctx->state));
                        }
                    }
                }
                AiPlanScale::WriteWant(want.addr, target);
                return true;
            }

            bool ReadTeamResources(int team, int& scrap, int& scrapMax, int& pilots, int& pilotsMax)
            {
                scrap = 0;
                scrapMax = 0;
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
                    scrapMax = *reinterpret_cast<const int*>(teamPtr + kTeamScrapMaxOffset);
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
                ApplyCtx ctx{ &rt.applied, &rt.bank, rt.state.scavengers, rt.state.turrets, &rt.state, g_TimeGrowth };
                AiPlanScale::VisitTeamPlanWants(teamAI, &ApplyWantCallback, &ctx);
            }

            void ScanAndScoreTeam(uint32_t team, uint32_t teamAI, DWORD now, bool logThisScan,
                                  const GeyserCensus& census)
            {
                TeamRuntime& rt = g_Runtime[team];
                TeamScan scan;
                ScanArenaForTeam(team, scan);
                scan.freeGeysers = CountFreeGeysers(census);

                int scrap = 0, scrapMax = 0, pilots = 0, pilotsMax = 0;
                ReadTeamResources(static_cast<int>(team), scrap, scrapMax, pilots, pilotsMax);
                // Ceilings (2026-12-24): scrap at Team::maxScrap, pilots at maxPilot;
                // kCeilingScans scans in a row = "keeps hitting the ceiling".
                const bool scrapAtCeil = scrapMax > 0 && scrap >= scrapMax;
                rt.scrapCeilingStreak = scrapAtCeil ? rt.scrapCeilingStreak + 1 : 0;
                const bool pilotsAtCeil = pilotsMax > 0 && pilots >= pilotsMax;
                rt.pilotCeilingStreak = pilotsAtCeil ? rt.pilotCeilingStreak + 1 : 0;

                // Base contacts only (buildings + turrets): enemies meeting the
                // army away from home no longer count as a threat to the base.
                const int contacts = CountContacts(scan.base, scan.baseCount, scan);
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
                st.factories = scan.factories;
                st.armories = scan.armories;
                st.silos = scan.silos;
                st.barracks = scan.barracks;
                st.scrapMax = scrapMax;
                st.scrapAtCeiling = rt.scrapCeilingStreak >= kCeilingScans ? 1 : 0;
                st.pilotsAtCeiling = rt.pilotCeilingStreak >= kCeilingScans ? 1 : 0;
                st.freeGeysers = scan.freeGeysers;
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
                    Log(L"[AICOMM] team %u (%hs): scrap %d pilots %d/%d scav %d/%d turr %d/%d army %d/%d contacts %d age %us -> econ %.2f def %.2f off %.2f (bank %d thr %d bldg %d cnst %d geys %d fac %d arm %d silo %d barr %d smax %d ceil %d%d rich %d)%hs\n",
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
                        st.freeGeysers,
                        st.factories,
                        st.armories,
                        st.silos,
                        st.barracks,
                        st.scrapMax,
                        st.scrapAtCeiling,
                        st.pilotsAtCeiling,
                        RichForBuild(st.scrap, st.scrapMax) ? 1 : 0,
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
                AiMemory::Reset();       // new mission: forget last mission's sightings
                g_LastAiTable = table;
                g_LastScan = 0;
                g_MissionStartTick = now;
                g_TimeGrowth = 1.0f;
            }
            if (g_MissionStartTick == 0)
                g_MissionStartTick = now;
            g_TimeGrowth = TimeGrowthFactor(static_cast<int>((now - g_MissionStartTick) / 60000u));

            const bool scanDue = (g_LastScan == 0 || now - g_LastScan >= kScanPeriodMs);
            if (scanDue)
            {
                g_LastScan = now;
                ++g_ScansSinceLog;
            }

            bool loggedThisScan = false;
            GeyserCensus census;
            bool censusReady = false;
            for (int team = kFirstAiTeam; team < kTeams; ++team)
            {
                const uint32_t ai =
                    *reinterpret_cast<const uint32_t*>(table + static_cast<uintptr_t>(team) * 4);
                if (ai == 0)
                    continue;

                if (scanDue)
                {
                    if (!censusReady)
                    {
                        FillGeyserCensus(census);
                        censusReady = true;
                    }
                    TeamRuntime& rt = g_Runtime[team];
                    rt.wants = WantSums{};
                    AiPlanScale::VisitTeamPlanWants(ai, &SumWantsCallback, &rt.wants);

                    const bool logThisScan =
                        (g_ScansSinceLog >= kLogEveryScans) && !loggedThisScan;
                    ScanAndScoreTeam(static_cast<uint32_t>(team), ai, now, logThisScan, census);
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

            // 1.1.0.311: on unless the ini says otherwise - the preset never
            // carried this key, so a clean install left the shim AI helpers
            // (expansion, sorties, wave, defence) off and the AI passive.
            bool enabled = true;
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
