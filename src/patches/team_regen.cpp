// team_regen.cpp
// BZR Open Shim - [Gameplay] PilotRegen and ScrapRegen (single-player only).
//
// Pilots regenerate toward the team's pilot limit, faster for every barracks;
// scrap regenerates toward the team's scrap cap, faster for every geyser a
// recycler, factory or armory of that team stands on. Both sides of a skirmish
// are served, so the AI's economy regenerates exactly like the player's.
// The two dials share one shape: seconds per one unit, per source
// ([Gameplay] PilotRegenSeconds per barracks, [Gameplay] ScrapRegenSeconds per
// geyser in use).
//
// Engine facts (Redux 2.2.301 decompile):
//   Team (Team* [16] at 0x00918370, row TeamPointerTable):
//     +0x16C  curScrap, stored XOR 0x33333333 (Team::GetScrap 0x005E10B0)
//     +0x170  maxScrap (Team::AddScrap 0x005E1010 clamps to it and feeds the
//             AI credit ledger with FUN_006a3730)
//     +0x174  curPilot (Team::GetPilots 0x005E1220)
//     +0x178  maxPilot (recomputed by the engine from the barracks count:
//             recycler 10 + 5 per barracks, the same rule service_depot.cpp
//             reads through FindSlot)
//   AddPilot (0x005E11B0) is `*(team+0x174) = min(*(team+0x174)+delta,
//   *(team+0x178))` plus a zero-pilot alert for negative deltas; a positive
//   regeneration needs only the clamped add done here.
//
// Geysers are map objects whose class ODF name is "geyser" (the .bzn streams
// carry them as objects; inst01.bzn places 10). A geyser counts as "in use" by
// a team while one of that team's RECYCLERS, FACTORIES or ARMORIES (classLabel
// at class+0x18: "recycler" / "factory" / "armory") stands within
// [Gameplay] ScrapRegenGeyserRadius metres of it. Scavengers deliberately do
// not feed the regeneration - they harvest exactly as stock. That proximity
// rule is an estimate, not a documented engine state: the engine keeps no
// per-geyser "owner".
//
// Every write here is bounded and idempotent-safe: the pilot write clamps at
// maxPilot, AddScrap clamps at maxScrap, and the accumulators are capped so a
// long frame cannot dump a burst. Planning/economy is simulation state and is
// not negotiated with peers, so both features stand down in a network game.
#include "team_regen.h"

#include "bzr_hooks.h"
#include "hook_engine.h"
#include "bzr_hooks_internal.h"
#include "bzr_options_ui.h"
#include "engine_globals.h"
#include "live_object_gate.h"
#include "patcher.h"
#include "shim_log.h"

#include <windows.h>
#include <cstdint>
#include <cstdlib>
#include <cmath>
#include <cstring>

namespace BZROpenShim
{
    namespace TeamRegen
    {
        namespace
        {
            constexpr int kTeamCount = 16;
            constexpr size_t kTeamScrapOffset = 0x16C;
            constexpr size_t kTeamScrapCapOffset = 0x170;
            constexpr size_t kTeamPilotOffset = 0x174;
            constexpr size_t kTeamPilotMaxOffset = 0x178;
            constexpr uint32_t kScrapXor = 0x33333333u;

            constexpr size_t kArenaSlotStride = 0x400;   // GameObject pool 0x0260DB20, 0x1000 slots
            constexpr size_t kGameObjectClassPtrOffset = 0xF8;
            constexpr size_t kGameObjectTeamOffset = 0x174;
            constexpr int kMaxGeysers = 128;
            constexpr int kMaxSources = 256;
            constexpr float kDefaultGeyserRadius = 60.0f;
            constexpr double kDefaultPilotSeconds = 20.0;
            constexpr double kDefaultScrapSeconds = 20.0;

            bool g_PilotEnabled = false;
            bool g_ScrapEnabled = false;
            double g_PilotSeconds = kDefaultPilotSeconds;
            double g_ScrapSeconds = kDefaultScrapSeconds;
            float g_GeyserRadius = kDefaultGeyserRadius;
            bool g_ConfigRead = false;
            bool g_Ready = false;
            bool g_BindFailed = false;

            uint32_t g_TeamTableAddr = 0;      // Team* [16] (0x00918370)
            bool g_FallbackLogged = false;
            DWORD g_LastTick = 0;
            uint32_t g_LastTable = 0;
            int g_LoggedPilotAdds = 0;
            int g_LoggedScrapCredits = 0;
            bool g_LoggedScan = false;
            int g_ScanTicks = 0;
            int g_ScanLines = 0;
            bool g_ScrapUnavailableLogged = false;

            double g_PilotAcc[kTeamCount] = {};
            double g_ScrapAcc[kTeamCount] = {};

            struct GeyserPoint
            {
                float x, y, z;
            };
            struct SourcePoint
            {
                int team;
                float x, y, z;
            };

            // Percent-free float accumulation: a bound on one tick's contribution
            // (a stall must not credit minutes of income at once).
            constexpr double kMaxCreditSeconds = 2.0;

            bool ReadDouble(const char* key, double fallback, double lo, double hi, double& out)
            {
                std::string text;
                if (!TryGetUserConfigString("Gameplay", key, text))
                    return false;
                char* end = nullptr;
                const double value = std::strtod(text.c_str(), &end);
                if (end == text.c_str() || (end && *end != '\0'))
                    return false;
                if (value < lo || value > hi)
                    return false;
                out = value;
                return true;
            }

            void ReadConfig()
            {
                bool b = false;
                g_PilotEnabled = TryGetUserConfigBool("Gameplay", "PilotRegen", b) && b;
                g_ScrapEnabled = TryGetUserConfigBool("Gameplay", "ScrapRegen", b) && b;
                double seconds = kDefaultPilotSeconds;
                if (ReadDouble("PilotRegenSeconds", kDefaultPilotSeconds, 1.0, 600.0, seconds))
                    g_PilotSeconds = seconds;
                else
                    g_PilotSeconds = kDefaultPilotSeconds;
                // Same shape as the pilot dial: seconds per one scrap, per geyser.
                double secondsPerScrap = kDefaultScrapSeconds;
                if (ReadDouble("ScrapRegenSeconds", kDefaultScrapSeconds, 1.0, 600.0, secondsPerScrap))
                    g_ScrapSeconds = secondsPerScrap;
                else
                    g_ScrapSeconds = kDefaultScrapSeconds;
                double radius = kDefaultGeyserRadius;
                if (ReadDouble("ScrapRegenGeyserRadius", kDefaultGeyserRadius, 10.0, 400.0, radius))
                    g_GeyserRadius = static_cast<float>(radius);
                else
                    g_GeyserRadius = kDefaultGeyserRadius;
            }

            void ResetAccumulators()
            {
                for (int team = 0; team < kTeamCount; ++team)
                {
                    g_PilotAcc[team] = 0.0;
                    g_ScrapAcc[team] = 0.0;
                }
            }

            // One arena pass: count each team's barracks, collect the geysers and
            // each team's recyclers, factories and armories. All reads are
            // bounded reads of live slots.
            void ScanArena(int* barracks, int* geysersUsed)
            {
                for (int team = 0; team < kTeamCount; ++team)
                    barracks[team] = geysersUsed[team] = 0;

                GeyserPoint geysers[kMaxGeysers];
                SourcePoint sources[kMaxSources];
                int geyserCount = 0;
                int sourceCount = 0;

                const uintptr_t arena = EngineGlobals::GameObjectArena();
                const uintptr_t mainBase = Hooks::GetMainModuleBase();
                if (arena == 0 || mainBase == 0)
                    return;

                __try
                {
                    for (size_t slotIndex = 0; slotIndex < Hooks::kGameObjectArenaSlotCapacity; ++slotIndex)
                    {
                        const uintptr_t slot = arena + slotIndex * kArenaSlotStride;
                        const uintptr_t vtable = *reinterpret_cast<const uintptr_t*>(slot);
                        const uint32_t sequence =
                            *reinterpret_cast<const uint32_t*>(slot + LiveObjectGate::kGameObjectSequenceOffset);
                        if (!LiveObjectGate::IsArenaSlotLive(vtable, mainBase, sequence))
                            continue;
                        const uintptr_t cls = *reinterpret_cast<const uint32_t*>(slot + kGameObjectClassPtrOffset);
                        if (cls == 0)
                            continue;
                        char odf[16] = {};
                        void* const object = reinterpret_cast<void*>(slot);
                        if (!Hooks::TryGetCraftOdfName(object, odf, sizeof(odf)))
                            continue;
                        // Geyser map objects are class ODF "eggeizr1" and carry
                        // the gameplay label "geyser" (the only stable name; the
                        // .bzn strings show "geyser" but the ODF prefix differs).
                        char label[24] = {};
                        const bool hasLabel = Hooks::TryGetCraftClassLabel(object, label, sizeof(label));
                        const int team = *reinterpret_cast<const int*>(slot + kGameObjectTeamOffset);
                        if ((hasLabel && std::strcmp(label, "geyser") == 0) ||
                            std::strstr(odf, "geizr") != nullptr)
                        {
                            if (geyserCount >= kMaxGeysers)
                                continue;
                            float position[3] = {};
                            if (!Hooks::TryGetGameObjectWorldPosition(object, position))
                                continue;
                            geysers[geyserCount].x = position[0];
                            geysers[geyserCount].y = position[1];
                            geysers[geyserCount].z = position[2];
                            ++geyserCount;
                            continue;
                        }
                        if (std::strstr(odf, "barr") != nullptr)
                        {
                            if (team >= 0 && team < kTeamCount)
                                ++barracks[team];
                            continue;
                        }
                        if (!hasLabel)
                            continue;
                        if (std::strcmp(label, "recycler") == 0 || std::strcmp(label, "factory") == 0 ||
                            std::strcmp(label, "armory") == 0)
                        {
                            if (team < 0 || team >= kTeamCount || sourceCount >= kMaxSources)
                                continue;
                            float position[3] = {};
                            if (!Hooks::TryGetGameObjectWorldPosition(object, position))
                                continue;
                            sources[sourceCount].team = team;
                            sources[sourceCount].x = position[0];
                            sources[sourceCount].y = position[1];
                            sources[sourceCount].z = position[2];
                            ++sourceCount;
                        }
                    }

                    // A geyser is "in use" by a team while one of its recyclers,
                    // factories or armories is within the radius (squared
                    // compare, no sqrt).
                    const float radiusSq = g_GeyserRadius * g_GeyserRadius;
                    for (int g = 0; g < geyserCount; ++g)
                    {
                        bool used[kTeamCount] = {};
                        for (int s = 0; s < sourceCount; ++s)
                        {
                            const float dx = sources[s].x - geysers[g].x;
                            const float dy = sources[s].y - geysers[g].y;
                            const float dz = sources[s].z - geysers[g].z;
                            if (dx * dx + dy * dy + dz * dz <= radiusSq)
                                used[sources[s].team] = true;
                        }
                        for (int team = 0; team < kTeamCount; ++team)
                        {
                            if (used[team])
                                ++geysersUsed[team];
                        }
                    }
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    // A slot tore down mid-walk; this pass credits nothing.
                    for (int team = 0; team < kTeamCount; ++team)
                        barracks[team] = geysersUsed[team] = 0;
                    return;
                }

                // First scan, then roughly every 10 s (the tick is 250 ms), a
                // handful of times: enough to diagnose a live session without a
                // log line per frame.
                ++g_ScanTicks;
                if (!g_LoggedScan || (g_ScanTicks % 40) == 0)
                {
                    if (!g_LoggedScan || g_ScanLines < 6)
                    {
                        g_LoggedScan = true;
                        ++g_ScanLines;
                        Log(L"[REGEN] area scan: %d geyser(s), %d recycler/factory/armory source(s) live\n",
                            geyserCount, sourceCount);
                    }
                }
            }

            bool BindRows()
            {
                if (g_Ready)
                    return true;
                if (g_BindFailed)
                    return false;
                const HookEngine::EngineRow rows[] = {
                    { "TeamPointerTable", &g_TeamTableAddr },
                };
                if (!HookEngine::BindEngineRows("team regeneration", rows) || g_TeamTableAddr == 0)
                {
                    // Latch: the bind path retries a mismatch for about a second,
                    // so asking again on every tick would stall the frame loop.
                    g_BindFailed = true;
                    Log(L"[REGEN] TeamPointerTable did not bind; regeneration disabled\n");
                    return false;
                }
                g_Ready = true;
                return true;
            }
        }

        void RequestReload()
        {
            ReadConfig();
            ResetAccumulators();
            g_LastTick = 0;
            Log(L"[REGEN] pilot regen %hs (1 per %0.0f s per barracks), scrap regen %hs (1 per %0.0f s per geyser in use, %0.0f m)\n",
                g_PilotEnabled ? "on" : "off", g_PilotSeconds,
                g_ScrapEnabled ? "on" : "off", g_ScrapSeconds, static_cast<double>(g_GeyserRadius));
        }

        void Tick()
        {
            if (!g_PilotEnabled && !g_ScrapEnabled)
                return;
            if (!Hooks::IsSinglePlayerSession())
                return;
            const DWORD now = GetTickCount();
            if (g_LastTick != 0 && now - g_LastTick < 250)
                return;
            double dt = (g_LastTick == 0) ? 0.25 : static_cast<double>(now - g_LastTick) / 1000.0;
            g_LastTick = now;
            if (dt > kMaxCreditSeconds)
                dt = kMaxCreditSeconds;

            if (!BindRows())
                return;

            // TeamPointerTable (0x00918370) IS the Team* [16] array; the engine's
            // Team::GetTeam(n) reads it as [0x00918370 + n*4]. Dereferencing it
            // once would land on Team 0's object and index garbage.
            const uintptr_t table = g_TeamTableAddr;
            if (table == 0)
                return;
            if (table != g_LastTable)
            {
                // New mission: fresh teams, fresh accumulators.
                ResetAccumulators();
                g_LastTable = table;
            }

            int barracks[kTeamCount] = {};
            int geysersUsed[kTeamCount] = {};
            const bool needScan = (g_PilotEnabled || g_ScrapEnabled);
            if (needScan)
                ScanArena(barracks, geysersUsed);

            for (int team = 1; team < kTeamCount; ++team)
            {
                const uintptr_t teamPtr = reinterpret_cast<const uint32_t*>(table)[team];
                if (teamPtr == 0)
                    continue;

                if (g_PilotEnabled && barracks[team] > 0)
                {
                    const int pilotMax = *reinterpret_cast<const int*>(teamPtr + kTeamPilotMaxOffset);
                    if (pilotMax > 0)
                    {
                        g_PilotAcc[team] += dt * static_cast<double>(barracks[team]) / g_PilotSeconds;
                        if (g_PilotAcc[team] >= 1.0)
                        {
                            int whole = static_cast<int>(g_PilotAcc[team]);
                            g_PilotAcc[team] -= static_cast<double>(whole);
                            if (whole > pilotMax)
                                whole = pilotMax;
                            int current = *reinterpret_cast<const int*>(teamPtr + kTeamPilotOffset);
                            const int updated = (current + whole > pilotMax) ? pilotMax : current + whole;
                            if (updated != current)
                            {
                                *reinterpret_cast<int*>(teamPtr + kTeamPilotOffset) = updated;
                                if (g_LoggedPilotAdds < 8)
                                {
                                    ++g_LoggedPilotAdds;
                                    Log(L"[REGEN] team %d pilots %d -> %d (max %d, %d barracks)\n",
                                        team, current, updated, pilotMax, barracks[team]);
                                }
                            }
                        }
                    }
                }

                if (g_ScrapEnabled && geysersUsed[team] > 0)
                {
                    g_ScrapAcc[team] += dt * static_cast<double>(geysersUsed[team]) / g_ScrapSeconds;
                    if (g_ScrapAcc[team] >= 1.0)
                    {
                        int whole = static_cast<int>(g_ScrapAcc[team]);
                        g_ScrapAcc[team] -= static_cast<double>(whole);
                        if (whole > 0)
                        {
                            const int before = *reinterpret_cast<const uint32_t*>(teamPtr + kTeamScrapOffset) ^
                                               static_cast<int>(kScrapXor);
                            // Team::AddScrap's entry is detoured by the co-op
                            // resource module (it owns the stock prologue), so the
                            // row guard reads as a mismatch once that module
                            // installs. Call the module's detour instead: it clamps
                            // at the cap and feeds the AI credit ledger.
                            if (!CoopProductionAddScrap(reinterpret_cast<void*>(teamPtr), whole))
                            {
                                if (!g_FallbackLogged)
                                {
                                    g_FallbackLogged = true;
                                    Log(L"[REGEN] AddScrap detour unavailable; writing the scrap field directly "
                                        L"(AI credit ledger is not notified)\n");
                                }
                                const int cap = *reinterpret_cast<const int*>(teamPtr + kTeamScrapCapOffset);
                                int next = before + whole;
                                if (next > cap)
                                    next = cap;
                                *reinterpret_cast<uint32_t*>(teamPtr + kTeamScrapOffset) =
                                    static_cast<uint32_t>(next) ^ kScrapXor;
                            }
                            const int after = *reinterpret_cast<const uint32_t*>(teamPtr + kTeamScrapOffset) ^
                                              static_cast<int>(kScrapXor);
                            if (g_LoggedScrapCredits < 8 && after != before)
                            {
                                ++g_LoggedScrapCredits;
                                Log(L"[REGEN] team %d scrap %d -> %d (%d geyser(s) in use, cap %d)\n",
                                    team, before, after, geysersUsed[team],
                                    *reinterpret_cast<const int*>(teamPtr + kTeamScrapCapOffset));
                            }
                        }
                    }
                }
            }
        }
    }

    namespace Hooks
    {
        void ResetTeamRegen()
        {
            TeamRegen::RequestReload();
        }

        void RefreshTeamRegenState()
        {
            // Both switches are read on every tick; a network game simply stops
            // the tick. Nothing latched needs restoring.
        }

        void InitializeTeamRegenConfig()
        {
            static bool s_ConfigRead = false;
            if (s_ConfigRead)
                return;
            s_ConfigRead = true;
            TeamRegen::RequestReload();
        }
    }
}
