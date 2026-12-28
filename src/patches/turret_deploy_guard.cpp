// turret_deploy_guard.cpp
// BZR Open Shim - Lua Deploy(h) repeat-call guard for turret tanks.
//
// User 2026-12-28: "turrets should not be moving from positions once deployed".
// Live 1.1.0.278 probe: 16 of 17 svturr sat in a deploy-state loop 1 -> 3 -> 0
// with the position unchanged; one unit sampled over 90 s flipped 1<->3 every
// ~8 s while the shim's DEPLOY command (what=29) stayed in the command record.
//
// Cause: CR's aiCore TurretManager:Update (updatePeriod 8.0 s) calls the Lua
// global Deploy(turret) on every turret that is "not IsDeployed and not
// IsBusy". The engine binding Deploy(h) (Lua wrapper 0x005033A0 -> helper
// 0x005CAF20) unconditionally sets craft control+0xE0 = 1 (the deploy
// request). Setting it again while the craft is already unfolding restarts /
// cancels the unfold, so a slow deploy (TurretTank unfolds for ~8-10 s) never
// finishes and the craft packs up (state 3) and is re-toggled forever.
//
// Hook: inline detour of the Lua helper 0x005CAF20 (cdecl, one int handle;
// prologue 55 8B EC 83 EC 0C = push ebp; mov ebp,esp; sub esp,0Ch). Calls for
// a turret-tank craft (odf contains "turr") whose deploy state (+0x228) is not
// 0 (deploying 1 / deployed 2 / packing 3) are dropped; state 0 calls run
// stock. Everything else (tugs, human craft, other odfs) runs stock.
//
// Kill switch: OPENSHIM_DISABLE_TURRET_DEPLOY_GUARD=1.

#include "bzr_hooks.h"
#include "bzr_hooks_internal.h"
#include "hook_engine.h"
#include "patcher.h"
#include "shim_log.h"

#include <windows.h>
#include <cstdint>
#include <cstring>

namespace BZROpenShim
{
    namespace Hooks
    {
        namespace
        {
            constexpr uintptr_t kDeployHelperRva = 0x1CAF20; // 0x005CAF20 - image base
            constexpr uint32_t kDeployStateOffset = 0x228;
            constexpr int kMaxLogs = 6;

            using FnDeployHelper = void(__cdecl*)(int handle);
            using FnGetObj = void*(__cdecl*)(uint32_t handle);

            bool g_Installed = false;
            InlineDetour32 g_DeployDetour = {};
            FnDeployHelper g_DeployNext = nullptr;
            FnGetObj g_GetObj = nullptr;
            uintptr_t g_GetObjAddr = 0;
            volatile LONG g_Skipped = 0;
            volatile LONG g_Logs = 0;

            void __cdecl DeployHelperHook(int handle)
            {
                if (!g_DeployNext)
                    return;
                bool skip = false;
                __try
                {
                    if (g_GetObj != nullptr && handle != 0)
                    {
                        void* const obj = g_GetObj(static_cast<uint32_t>(handle));
                        if (obj != nullptr)
                        {
                            char odf[48] = {};
                            if (TryGetCraftOdfName(obj, odf, sizeof(odf)) && std::strstr(odf, "turr") != nullptr)
                            {
                                const int32_t state =
                                    *reinterpret_cast<const int32_t*>(static_cast<const uint8_t*>(obj) +
                                                                      kDeployStateOffset);
                                if (state != 0)
                                    skip = true;
                            }
                        }
                    }
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    skip = false;
                }
                if (skip)
                {
                    const LONG n = InterlockedIncrement(&g_Skipped);
                    if (n == 1 || (n % 120) == 0)
                    {
                        if (InterlockedIncrement(&g_Logs) <= kMaxLogs)
                            Log(L"[TURRETDEPLOY] ignored repeat Deploy(0x%08X) on a craft already deploying/deployed "
                                L"(call %ld)\n",
                                static_cast<uint32_t>(handle), n);
                    }
                    return;
                }
                g_DeployNext(handle);
            }
        }

        void InstallTurretDeployGuardIfPossible()
        {
            if (g_Installed)
                return;
            if (EnvFlagEnabled("OPENSHIM_DISABLE_TURRET_DEPLOY_GUARD"))
            {
                Log(L"[TURRETDEPLOY] Lua Deploy repeat-call guard disabled by environment\n");
                return;
            }
            const uintptr_t module = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
            if (!module)
                return;
            const uintptr_t target = module + kDeployHelperRva;
            static const uint8_t kPrologue[] = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x0C }; // push ebp; mov ebp,esp; sub esp,0Ch
            if (!ExpectedBytesMatchAt(target, kPrologue, sizeof(kPrologue)))
            {
                Log(L"[TURRETDEPLOY] 0x%08X prologue does not match this build; not installed\n",
                    static_cast<uint32_t>(target));
                return;
            }
            const HookEngine::EngineRow rows[] = {
                { "GameObjectHandleGetObj", &g_GetObjAddr },
            };
            if (!HookEngine::BindEngineRows("Turret deploy guard", rows))
                return;
            g_GetObj = reinterpret_cast<FnGetObj>(g_GetObjAddr);
            if (!InstallInlineDetour32(g_DeployDetour, target, reinterpret_cast<void*>(&DeployHelperHook),
                                       sizeof(kPrologue), kPrologue, sizeof(kPrologue)))
            {
                Log(L"[TURRETDEPLOY] detour install failed at 0x%08X; not installed\n", static_cast<uint32_t>(target));
                return;
            }
            g_DeployNext = reinterpret_cast<FnDeployHelper>(g_DeployDetour.trampoline);
            g_Installed = true;
            Log(L"[TURRETDEPLOY] Lua Deploy repeat-call guard installed at 0x%08X (a turret tank already "
                L"deploying/deployed ignores further Deploy() toggles)\n",
                static_cast<uint32_t>(target));
        }
    }
}
