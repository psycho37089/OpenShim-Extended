// save_state_step_guard.cpp
// BZR Open Shim - Load Game state-step crash fail-soft.
//
// Stock 2.2.301: the per-object task state machine step sub_474300
// (0x00474300, thiscall, ecx = task) switches on task+0x18 (state 0..8 via
// jump table 0x004746F0) and dereferences per-state object fields.
// A save written right before a crash can carry object references the load
// has to drop (the shim's [SAVELOAD] stale-handle guards reject them), and a
// state whose object is gone reads [0+8] -> 0xC0000005 (live 2026-12-25:
// game1.sav multst34 save 12/24 18:35, fault at 0x0047458F mov eax,[ecx+8]
// ecx=0, unhandled, WER dump battlezone98redux.exe.4632.dmp).
//
// Hook: inline detour at 0x00474300 (prologue 55 8B EC 6A FF = push ebp;
// mov ebp,esp; push -1; the SEH handler immediate that follows is
// build-specific and not part of the 5 patched bytes). The step runs inside
// __try; an access violation is logged ([SAVEGUARD]) and the step is skipped,
// so the load continues with the object left in its current state instead of
// the process dying. Everything else runs stock; the hook only replaces a
// crash.
//
// Kill switch: OPENSHIM_DISABLE_SAVEGUARD=1.

#include "bzr_hooks.h"
#include "bzr_hooks_internal.h"
#include "bzr_options_ui.h"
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
            constexpr uintptr_t kStepRva = 0x74300;  // 0x00474300 - image base
            constexpr uint32_t kStateOffset = 0x18;
            constexpr int kMaxLogs = 8;

            using FnStep = void(__thiscall*)(void* self);

            bool g_Installed = false;
            InlineDetour32 g_StepDetour = {};
            FnStep g_StepNext = nullptr;
            volatile LONG g_Logs = 0;

            void __fastcall StepHook(void* self, void* /*edx*/)
            {
                if (!self || !g_StepNext)
                    return;
                __try
                {
                    g_StepNext(self);
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    if (InterlockedIncrement(&g_Logs) <= kMaxLogs)
                    {
                        uint32_t state = 0xFFFFFFFFu;
                        __try
                        {
                            state = *reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(self) + kStateOffset);
                        }
                        __except (EXCEPTION_EXECUTE_HANDLER)
                        {
                            state = 0xFFFFFFFFu;
                        }
                        Log(L"[SAVEGUARD] task step 0x00474300 faulted on 0x%08X state %u: skipped "
                            L"(the save carries a dead object reference; stock would crash)\n",
                            static_cast<uint32_t>(reinterpret_cast<uintptr_t>(self)), state);
                    }
                }
            }
        }

        void InstallSaveStateStepGuardIfPossible()
        {
            if (g_Installed)
                return;
            if (EnvFlagEnabled("OPENSHIM_DISABLE_SAVEGUARD"))
            {
                Log(L"[SAVEGUARD] state-step guard disabled by environment\n");
                return;
            }
            const uintptr_t module = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
            if (!module)
                return;
            const uintptr_t target = module + kStepRva;
            static const uint8_t kPrologue[] = { 0x55, 0x8B, 0xEC, 0x6A, 0xFF };  // push ebp; mov ebp,esp; push -1
            if (!ExpectedBytesMatchAt(target, kPrologue, sizeof(kPrologue)))
            {
                Log(L"[SAVEGUARD] 0x%08X prologue does not match this build; not installed\n",
                    static_cast<uint32_t>(target));
                return;
            }
            if (!InstallInlineDetour32(g_StepDetour, target, reinterpret_cast<void*>(&StepHook), sizeof(kPrologue),
                                       kPrologue, sizeof(kPrologue)))
            {
                Log(L"[SAVEGUARD] detour install failed at 0x%08X; not installed\n", static_cast<uint32_t>(target));
                return;
            }
            g_StepNext = reinterpret_cast<FnStep>(g_StepDetour.trampoline);
            g_Installed = true;
            Log(L"[SAVEGUARD] state-step guard installed at 0x%08X (a load-time task state whose object is gone "
                L"is skipped instead of crashing)\n",
                static_cast<uint32_t>(target));
        }
    }
}
