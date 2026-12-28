// hunt_slot_guard.cpp
// BZR Open Shim - HuntTask spot-pick guard against dead Team slot entries.
//
// Crash 2026-12-28 22:58:51 (1.1.0.280, pid 32200, WER dump
// battlezone98redux.exe.32200.dmp): purecall (0x40000015 / fastfail 7) in the
// stock HuntTask spot pick. Chain (exe RVAs): 0x45D240 frame -> 0x5FA6E0 ->
// 0x5FA7C0 case -> 0x613D10 (build HuntTask at process+0x38) -> 0x844994 ->
// HuntTask ctor 0x4F1500 -> 0x4F16B0 -> 0x4F1FD0 -> Choose_Next_Spot 0x4F1A40,
// faulting at 0x4F1C5F (call [ [obj+0x18] + 0xC ] with the object from team
// slot 27 of team 1).
//
// 0x4F1A40 walks every team's Team::teamSlot array (Team* from the
// TeamPointerTable; the 91 slots sit at Team+0, scrap follows at +0x16C) and
// for each visible candidate calls the embedded DistributedObject subobject's
// vtable slot 3 to read its position. The candidate in the dump (0x2913F20, at
// (3259.6, 46.0, 100698.8) - right where the day wreckers were falling, team
// field +0x174 = -1) had obj+0x18 = the abstract DistributedObject vtable
// (0x00878E94) whose slot +0xC is _purecall -> fastfail. A destroyed object
// left a stale pointer in a team slot.
//
// Hook: inline detour of Choose_Next_Spot 0x004F1A40 (prologue 55 8B EC 81 EC
// F0 00 00 00 = push ebp; mov ebp,esp; sub esp,0F0h; thiscall, ret 4). Before
// the stock scan runs, every team slot whose object carries the pure
// DistributedObject vtable is cleared, so the scan never calls a pure virtual.
// The original function then runs unchanged.
//
// Kill switch: OPENSHIM_DISABLE_HUNT_SLOT_GUARD=1.

#include "bzr_hooks.h"
#include "bzr_hooks_internal.h"
#include "hook_engine.h"
#include "patcher.h"
#include "shim_log.h"

#include <windows.h>
#include <cstdint>

namespace BZROpenShim
{
    namespace Hooks
    {
        namespace
        {
            constexpr size_t kChooseSpotDetourLen = 9; // push ebp; mov ebp,esp; sub esp,0F0h
            constexpr int kTeamSlots = 91;             // Team::teamSlot[0..0x5A]
            constexpr uint32_t kVtable18Offset = 0x18; // embedded DistributedObject subobject vtable
            constexpr uint32_t kVtableSlot3Offset = 0xC;
            constexpr int kMaxLogs = 8;

            using FnChooseSpot = int(__fastcall*)(void* self, void* edx, void* outVec);

            bool g_Installed = false;
            InlineDetour32 g_ChooseDetour = {};
            FnChooseSpot g_ChooseNext = nullptr;
            uint32_t g_ChooseAddr = 0;
            uint32_t g_TeamTableAddr = 0;
            uint32_t g_PureVtableAddr = 0;
            uint32_t g_PureThunkAddr = 0;
            uintptr_t g_ModuleBase = 0;
            uintptr_t g_ModuleEnd = 0;
            volatile LONG g_Scrubbed = 0;
            volatile LONG g_Logs = 0;

            void SanitizeTeamSlots()
            {
                if (!g_TeamTableAddr || !g_PureVtableAddr)
                    return;
                __try
                {
                    const uint32_t* const* teams = reinterpret_cast<const uint32_t* const*>(
                        static_cast<uintptr_t>(g_TeamTableAddr));
                    for (int t = 0; t < 16; ++t)
                    {
                        const uint32_t* const team = teams[t];
                        if (team == nullptr)
                            continue;
                        for (int i = 0; i < kTeamSlots; ++i)
                        {
                            const uint32_t raw = team[i];
                            if (raw == 0)
                                continue;
                            const uint8_t* const obj = reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(raw));
                            const uint32_t vt18 = *reinterpret_cast<const uint32_t*>(obj + kVtable18Offset);
                            bool pure = vt18 == g_PureVtableAddr;
                            if (!pure && vt18 >= g_ModuleBase && vt18 + 0x10 <= g_ModuleEnd)
                                pure = *reinterpret_cast<const uint32_t*>(
                                           reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(vt18)) +
                                           kVtableSlot3Offset) == g_PureThunkAddr;
                            if (!pure)
                                continue;
                            // The slot's object is in teardown state (abstract
                            // DistributedObject vtable): clear the slot so the
                            // hunt scan cannot call its pure virtual.
                            const_cast<uint32_t*>(team)[i] = 0;
                            const LONG n = InterlockedIncrement(&g_Scrubbed);
                            if (InterlockedIncrement(&g_Logs) <= kMaxLogs)
                                Log(L"[HUNTGUARD] cleared dead team slot: team %d slot %d obj=0x%08X (pure DistributedObject "
                                    L"vtable at +0x18; HuntTask scan would fastfail) [%ld]\n",
                                    t, i, raw, n);
                        }
                    }
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                }
            }

            int __fastcall ChooseNextSpotHook(void* self, void* edx, void* outVec)
            {
                if (!g_ChooseNext)
                    return 0;
                SanitizeTeamSlots();
                return g_ChooseNext(self, edx, outVec);
            }
        }

        void InstallHuntSlotGuardIfPossible()
        {
            if (g_Installed)
                return;
            if (EnvFlagEnabled("OPENSHIM_DISABLE_HUNT_SLOT_GUARD"))
            {
                Log(L"[HUNTGUARD] HuntTask team-slot guard disabled by environment\n");
                return;
            }
            const HookEngine::EngineRow rows[] = {
                { "HuntTaskChooseNextSpot", &g_ChooseAddr },
                { "TeamPointerTable", &g_TeamTableAddr },
                { "GameObjectDistributedObjectPureVtable", &g_PureVtableAddr },
                { "PureVirtualCallThunk", &g_PureThunkAddr },
            };
            if (!HookEngine::BindEngineRows("Hunt slot guard", rows))
                return;
            if (!InstallInlineDetour32(g_ChooseDetour, static_cast<uintptr_t>(g_ChooseAddr),
                                       reinterpret_cast<void*>(&ChooseNextSpotHook), kChooseSpotDetourLen, nullptr, 0))
            {
                Log(L"[HUNTGUARD] detour install failed at 0x%08X; not installed\n", g_ChooseAddr);
                return;
            }
            g_ChooseNext = reinterpret_cast<FnChooseSpot>(g_ChooseDetour.trampoline);
            {
                const HMODULE exe = GetModuleHandleW(nullptr);
                const auto* base = reinterpret_cast<const uint8_t*>(exe);
                const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS32*>(
                    base + reinterpret_cast<const IMAGE_DOS_HEADER*>(base)->e_lfanew);
                g_ModuleBase = reinterpret_cast<uintptr_t>(exe);
                g_ModuleEnd = g_ModuleBase + nt->OptionalHeader.SizeOfImage;
            }
            g_Installed = true;
            Log(L"[HUNTGUARD] HuntTask::Choose_Next_Spot guard installed at 0x%08X (dead team-slot objects in "
                L"teardown vtable state are cleared before the hunt spot scan)\n",
                g_ChooseAddr);
        }
    }
}
