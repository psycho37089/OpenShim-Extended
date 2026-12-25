// producer_start_build_hook.cpp
// The shared Producer::StartBuild detour (include/producer_start_build_hook.h).
#include "producer_start_build_hook.h"

#include "bzr_options_ui.h"
#include "hook_engine.h"
#include "offense_overflow_policy.h"
#include "shim_log.h"
#include "skirmish.h"
#include "techbuilding.h"

#include <windows.h>
#include <intrin.h>
#include <cstdint>

namespace BZROpenShim
{
    namespace Hooks
    {
        namespace
        {
            // Producer::StartBuild(cls), thiscall, returns bool in AL (row
            // ProducerStartBuild pins the same bytes). The first 6 bytes
            // (push ebp; mov ebp,esp; sub esp,0x0C) are relocated.
            const uint8_t kStartBuildPrologue[6] = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x0C };

            using FnStartBuild = unsigned(__fastcall*)(void* self, void* edx, void* buildClass);

            InlineDetour32 g_Detour;
            FnStartBuild g_Original = nullptr;
            bool g_Attempted = false;
            bool g_Installed = false;
            ProducerStartBuildObserver g_Observer = nullptr;
            ProducerStartBuildObserver g_Observer2 = nullptr;

            // Building-cap diagnostics (paired with offense_overflow.cpp's
            // gate log): a structure order's stock result, once per
            // (class, result) change from its own budget, so the menu gate's
            // budget cannot hide the order stage. Read-only.
            void LogBuildingOrder(void* self, void* buildClass, unsigned result, bool refusedByPrereq)
            {
                static void* s_lastCls = nullptr;
                static unsigned s_lastResult = 0xFFFFFFFFu;
                static long s_budget = 12;
                if (s_budget <= 0 || buildClass == nullptr)
                    return;
                int lo = -1;
                int hi = -1;
                uint32_t team = 0xFFFFFFFFu;
                char odf[32] = {};
                __try
                {
                    lo = *reinterpret_cast<const int*>(static_cast<const uint8_t*>(buildClass) + 0x13C);
                    hi = *reinterpret_cast<const int*>(static_cast<const uint8_t*>(buildClass) + 0x140);
                    if (self != nullptr)
                        team = *reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(self) + 0x174);
                    const char* name = reinterpret_cast<const char*>(static_cast<const uint8_t*>(buildClass) + 0x30);
                    for (int i = 0; i < 31 && name[i] != '\0'; ++i)
                        odf[i] = name[i];
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return;
                }
                if (!OffenseOverflowPolicy::IsBuildingCategory(lo, hi))
                    return;
                if (buildClass == s_lastCls && result == s_lastResult)
                    return;
                s_lastCls = buildClass;
                s_lastResult = result;
                --s_budget;
                LogShimA(LogLevel::Info, "STARTBUILD",
                    "[OVERFLOW] start build odf='%hs' range=%d-%d team=%u result=%u%s",
                    odf, lo, hi, team, result, refusedByPrereq ? " (prerequisite)" : "");
            }

            // 1.1.0.166 (user): the SKIRMISH screen's 'AI build delay'. An AI
            // team waits that many seconds between successful builds; the
            // player's team is never delayed.
            ULONGLONG g_LastAiBuildMs[8] = {};

            int TeamNumberOfProducer(void* self)
            {
                int teamNumber = 0;
                if (self == nullptr)
                    return 0;
                __try
                {
                    teamNumber = *reinterpret_cast<const int*>(static_cast<const uint8_t*>(self) + 0x174);
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    teamNumber = 0;
                }
                return teamNumber;
            }

            bool AiBuildDelayRefuses(void* self)
            {
                const int delaySec = Skirmish::AiBuildDelaySeconds();
                if (delaySec <= 0)
                    return false;
                const int teamNumber = TeamNumberOfProducer(self);
                if (teamNumber <= 0 || !Skirmish::IsAiTeamNumber(teamNumber))
                    return false;
                const ULONGLONG now = GetTickCount64();
                const ULONGLONG last = g_LastAiBuildMs[static_cast<unsigned>(teamNumber) & 7u];
                return last != 0 && now - last < static_cast<ULONGLONG>(delaySec) * 1000ull;
            }

            void AiBuildDelayNote(void* self, unsigned result)
            {
                if (result == 0)
                    return;
                const int teamNumber = TeamNumberOfProducer(self);
                if (teamNumber > 0 && Skirmish::IsAiTeamNumber(teamNumber))
                    g_LastAiBuildMs[static_cast<unsigned>(teamNumber) & 7u] = GetTickCount64();
            }

            unsigned __fastcall StartBuildHook(void* self, void* edx, void* buildClass)
            {
                const uintptr_t caller = reinterpret_cast<uintptr_t>(_ReturnAddress());
                if (AiBuildDelayRefuses(self))
                {
                    if (g_Observer)
                        g_Observer(self, buildClass, caller, 0);
                    if (g_Observer2)
                        g_Observer2(self, buildClass, caller, 0);
                    return 0;
                }
                // Refused before the stock code runs, so nothing is charged.
                // Every stock caller handles a 0 result or ignores it (the
                // rig's BuildGoto); AI callers are never refused here.
                if (TechBuildingRejectsStartBuild(self, buildClass))
                {
                    if (g_Observer)
                        g_Observer(self, buildClass, caller, 0);
                    if (g_Observer2)
                        g_Observer2(self, buildClass, caller, 0);
                    LogBuildingOrder(self, buildClass, 0, true);
                    return 0;
                }
                const unsigned result = g_Original(self, edx, buildClass);
                AiBuildDelayNote(self, result);
                TechBuildingOnStartBuildResult(self, result);
                if (g_Observer)
                    g_Observer(self, buildClass, caller, result);
                if (g_Observer2)
                    g_Observer2(self, buildClass, caller, result);
                LogBuildingOrder(self, buildClass, result, false);
                return result;
            }
        }

        bool InstallProducerStartBuildHook()
        {
            if (g_Installed || g_Attempted)
                return g_Installed;

            uint32_t startBuild = 0;
            const HookEngine::EngineRow rows[] = {
                { "ProducerStartBuild", &startBuild },
            };
            // Rows that do not resolve yet (SteamStub still settling) leave a later caller free to retry.
            if (!HookEngine::BindEngineRows("Producer::StartBuild shared detour", rows))
                return false;
            g_Attempted = true;
            g_Installed = InstallInlineDetour32(g_Detour, startBuild, reinterpret_cast<void*>(&StartBuildHook),
                                                sizeof(kStartBuildPrologue), kStartBuildPrologue,
                                                sizeof(kStartBuildPrologue),
                                                reinterpret_cast<void* volatile*>(&g_Original));
            LogShimA(g_Installed ? LogLevel::Info : LogLevel::Warn, "STARTBUILD",
                "Producer::StartBuild shared detour %s at 0x%08X",
                g_Installed ? "installed" : "failed", static_cast<unsigned>(startBuild));
            return g_Installed;
        }

        void SetProducerStartBuildObserver(ProducerStartBuildObserver observer)
        {
            g_Observer = observer;
        }

        void SetProducerStartBuildSecondObserver(ProducerStartBuildObserver observer)
        {
            g_Observer2 = observer;
        }
    }
}
