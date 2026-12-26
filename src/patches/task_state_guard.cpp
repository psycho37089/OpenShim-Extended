// task_state_guard.cpp
// BZR Open Shim - UnitTask state machine null-target crash fail-soft.
//
// Stock 2.2.301 (image base 0x00400000): every unit's AI process
// (GameObject +0xFC = AiProcess*, GetAIProcess 0x0045BDF0) runs a current task
// (AiProcess +0x38). Two functions of that task family dereference a tracked
// target object (task +0x14 = GameObject handle) without a null test:
//
//  0x005F8660  bool __thiscall(task): the "target task state" check.
//      target = GameObjectHandleGetObj(*(task+0x14))       0x00462630
//      if (!target) { *(task+0x0C) = 1; return true; }
//      process = *(target+0xFC);  cur = *(process+0x38);
//      state = *(cur+0x08);
//      if (state != 5 && state != 8) return false;
//      *(task+0x14) = *(task+0x24); *(task+0x0C) = 2; return true;
//    Live crash 2026-12-25 23:27:30 (WER battlezone98redux.exe.13876.dmp): a
//    target whose AiProcess has no current task (process+0x38 == 0) read
//    [0+8] at 0x005F86A2 -> 0xC0000005 in the middle of a skirmish (mission
//    +1366 s). This hook re-implements the function with the missing null
//    checks; the true/false contract is the stock one (false = the target is
//    not in a releasing task state yet, the task waits and is checked again
//    next frame).
//
//  0x005F86E0  void __thiscall(task): the 12-state dispatcher (state =
//      task+0x08, jump table 0x005F87DC). States 2, 11 and 12 read the target
//      position through the target object ([ [target+0x18] + 0x0C ]); with a
//      dead target handle GetObject returns 0 and [0+0x18] faults at
//      0x005F879C (live crash 2026-12-25 21:41:24, WER
//      battlezone98redux.exe.6380.dmp, build 1.1.0.208 - the same stock code,
//      before the save-list work). This hook pre-checks the target handle for
//      those three states and skips the dispatch instead of faulting; anything
//      else runs stock inside __try, where a fault skips that frame only.
//
// Kill switch: OPENSHIM_DISABLE_TASK_STATE_GUARD=1.

#include "bzr_hooks.h"
#include "bzr_hooks_internal.h"
#include "bzr_options_ui.h"
#include "hook_engine.h"
#include "patcher.h"
#include "shim_log.h"
#include "task_state_guard_policy.h"

#include <windows.h>
#include <cstdint>

namespace BZROpenShim
{
    namespace Hooks
    {
        namespace
        {
            namespace Guard = TaskStateGuardPolicy;

            constexpr uintptr_t kTargetStateCheckRva = 0x1F8660;  // 0x005F8660 - image base
            constexpr uintptr_t kStateDispatchRva = 0x1F86E0;     // 0x005F86E0 - image base
            constexpr int kMaxLogs = 8;

            using FnTargetStateCheck = bool(__thiscall*)(void* self);
            using FnStateDispatch = void(__thiscall*)(void* self);
            using FnGetObject = void*(__cdecl*)(uint32_t handle);

            bool g_Installed = false;
            FnGetObject g_GetObj = nullptr;
            InlineDetour32 g_CheckDetour = {};
            InlineDetour32 g_DispatchDetour = {};
            FnStateDispatch g_DispatchNext = nullptr;
            volatile LONG g_TargetGoneLogs = 0;
            volatile LONG g_DispatchSkipLogs = 0;
            volatile LONG g_DispatchFaultLogs = 0;

            // Stock 0x005F8660 with null checks on the target's AiProcess and
            // its current task (both stock paths read through them blind).
            bool __fastcall TargetStateCheckHook(void* self, void* /*edx*/)
            {
                if (!self || !g_GetObj)
                    return false;
                __try
                {
                    const uint32_t handle = *reinterpret_cast<const uint32_t*>(
                        static_cast<const uint8_t*>(self) + Guard::kTaskTargetHandleOffset);
                    void* target = g_GetObj(handle);
                    if (!target)
                    {
                        *reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(self) + Guard::kTaskNextStateOffset) =
                            Guard::kNextStateTargetGone;
                        return true;
                    }
                    void* process = *reinterpret_cast<void* const*>(
                        static_cast<const uint8_t*>(target) + Guard::kGameObjectProcessOffset);
                    if (!process)
                        return false;
                    void* currentTask = *reinterpret_cast<void* const*>(
                        static_cast<const uint8_t*>(process) + Guard::kProcessCurrentTaskOffset);
                    if (!currentTask)
                    {
                        if (InterlockedIncrement(&g_TargetGoneLogs) <= kMaxLogs)
                            Log(L"[TASKGUARD] task 0x%08X tracks handle 0x%08X whose unit has no current task; "
                                L"staying in its state (stock would read [0+8] at 0x005F86A2)\n",
                                static_cast<uint32_t>(reinterpret_cast<uintptr_t>(self)), handle);
                        return false;
                    }
                    const uint32_t state = *reinterpret_cast<const uint32_t*>(
                        static_cast<const uint8_t*>(currentTask) + Guard::kTaskStateOffset);
                    if (!Guard::TargetStateMatches(state))
                        return false;
                    *reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(self) + Guard::kTaskTargetHandleOffset) =
                        *reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(self) +
                                                           Guard::kTaskNextHandleOffset);
                    *reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(self) + Guard::kTaskNextStateOffset) =
                        Guard::kNextStateMatched;
                    return true;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    if (InterlockedIncrement(&g_DispatchFaultLogs) <= kMaxLogs)
                        Log(L"[TASKGUARD] target-state check on task 0x%08X faulted: answered false\n",
                            static_cast<uint32_t>(reinterpret_cast<uintptr_t>(self)));
                    return false;
                }
            }

            // Stock 0x005F86E0: states 2, 11 and 12 dereference the target
            // object; a dead handle is skipped here, everything else runs
            // stock under __try.
            void __fastcall StateDispatchHook(void* self, void* /*edx*/)
            {
                if (!self || !g_DispatchNext)
                    return;
                bool skip = false;
                uint32_t state = 0;
                uint32_t handle = 0;
                __try
                {
                    state = *reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(self) +
                                                                Guard::kTaskStateOffset);
                    if (Guard::DispatcherNeedsTarget(state) && g_GetObj)
                    {
                        handle = *reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(self) +
                                                                    Guard::kTaskTargetHandleOffset);
                        skip = (g_GetObj(handle) == nullptr);
                    }
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    skip = true;
                }
                if (skip)
                {
                    if (InterlockedIncrement(&g_DispatchSkipLogs) <= kMaxLogs)
                        Log(L"[TASKGUARD] task 0x%08X state %u skipped: target handle 0x%08X is gone "
                            L"(stock would read [0+0x18] at 0x005F879C)\n",
                            static_cast<uint32_t>(reinterpret_cast<uintptr_t>(self)), state, handle);
                    return;
                }
                __try
                {
                    g_DispatchNext(self);
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    if (InterlockedIncrement(&g_DispatchFaultLogs) <= kMaxLogs)
                        Log(L"[TASKGUARD] task 0x%08X state %u dispatch faulted: skipped this frame\n",
                            static_cast<uint32_t>(reinterpret_cast<uintptr_t>(self)), state);
                }
            }
        }

        void InstallTaskStateGuardIfPossible()
        {
            if (g_Installed)
                return;
            if (EnvFlagEnabled("OPENSHIM_DISABLE_TASK_STATE_GUARD"))
            {
                Log(L"[TASKGUARD] task state guard disabled by environment\n");
                return;
            }
            const uintptr_t module = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
            if (!module)
                return;
            // push ebp; mov ebp,esp; sub esp,0x10  (whole instructions, 6 bytes)
            static const uint8_t kPrologue[] = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x10 };
            const uint32_t getObj = HookEngine::EngineAddress("GameObjectHandleGetObj");
            if (getObj == 0)
            {
                Log(L"[TASKGUARD] GameObjectHandleGetObj is not bound; guard not installed\n");
                return;
            }
            const uintptr_t checkTarget = module + kTargetStateCheckRva;
            const uintptr_t dispatchTarget = module + kStateDispatchRva;
            if (!ExpectedBytesMatchAt(checkTarget, kPrologue, sizeof(kPrologue)) ||
                !ExpectedBytesMatchAt(dispatchTarget, kPrologue, sizeof(kPrologue)))
            {
                Log(L"[TASKGUARD] prologue does not match this build (0x%08X / 0x%08X); not installed\n",
                    static_cast<uint32_t>(checkTarget), static_cast<uint32_t>(dispatchTarget));
                return;
            }
            if (!InstallInlineDetour32(g_CheckDetour, checkTarget, reinterpret_cast<void*>(&TargetStateCheckHook),
                                       sizeof(kPrologue), kPrologue, sizeof(kPrologue)))
            {
                Log(L"[TASKGUARD] detour install failed at 0x%08X; not installed\n", static_cast<uint32_t>(checkTarget));
                return;
            }
            const bool dispatchHooked =
                InstallInlineDetour32(g_DispatchDetour, dispatchTarget, reinterpret_cast<void*>(&StateDispatchHook),
                                      sizeof(kPrologue), kPrologue, sizeof(kPrologue));
            if (dispatchHooked)
                g_DispatchNext = reinterpret_cast<FnStateDispatch>(g_DispatchDetour.trampoline);
            else
                Log(L"[TASKGUARD] detour install failed at 0x%08X; dispatch guard off\n",
                    static_cast<uint32_t>(dispatchTarget));
            g_GetObj = reinterpret_cast<FnGetObject>(static_cast<uintptr_t>(getObj));
            g_Installed = true;
            Log(L"[TASKGUARD] installed: target-state check 0x%08X re-implemented with null checks, "
                L"state dispatch 0x%08X %hs, getObj=0x%08X\n",
                static_cast<uint32_t>(checkTarget), static_cast<uint32_t>(dispatchTarget),
                dispatchHooked ? "wrapped in SEH" : "NOT hooked", getObj);
        }
    }
}
