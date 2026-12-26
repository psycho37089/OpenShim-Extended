#pragma once
// task_state_guard_policy.h
// BZR Open Shim - constants and pure rules behind the UnitTask state-machine
// null-target guard (src/patches/task_state_guard.cpp).
//
// Stock 2.2.301 task layout used by the two guarded functions:
//   task + 0x08   int state (1..12 for the dispatcher; 13 = done)
//   task + 0x0C   int next state written by the transitions
//   task + 0x10   owner craft GameObject*
//   task + 0x14   uint32 target handle (GameObjectHandle)
//   task + 0x24   uint32 next target handle
// GameObject + 0xFC is its AiProcess* (GetAIProcess 0x0045BDF0); AiProcess +
// 0x38 is the current task* (the task executing on that unit).
//
// The "target task state" check (0x005F8660) returns true when the tracked
// target's current task is in one of two states (5 or 8), which makes the
// task advance to the next target handle; anything else keeps it waiting.
// The state dispatcher (0x005F86E0) reads the target object's position in
// states 2, 11 and 12.

#include <cstdint>

namespace BZROpenShim::TaskStateGuardPolicy
{
    inline constexpr uint32_t kTaskStateOffset = 0x08;
    inline constexpr uint32_t kTaskNextStateOffset = 0x0C;
    inline constexpr uint32_t kTaskTargetHandleOffset = 0x14;
    inline constexpr uint32_t kTaskNextHandleOffset = 0x24;
    inline constexpr uint32_t kProcessCurrentTaskOffset = 0x38;
    inline constexpr uint32_t kGameObjectProcessOffset = 0xFC;

    // The two target-task states that release the waiting task.
    inline constexpr uint32_t kTargetStateA = 5;
    inline constexpr uint32_t kTargetStateB = 8;
    // State the check writes when the target handle no longer resolves.
    inline constexpr uint32_t kNextStateTargetGone = 1;
    // State it writes when the target task state matched.
    inline constexpr uint32_t kNextStateMatched = 2;

    // Dispatcher states whose case dereferences the target object's +0x18
    // interface (the position read) - they fault when the handle is dead.
    inline constexpr uint32_t kDispatchStateWithTargetA = 2;
    inline constexpr uint32_t kDispatchStateWithTargetB = 11;
    inline constexpr uint32_t kDispatchStateWithTargetC = 12;

    inline constexpr bool TargetStateMatches(uint32_t state)
    {
        return state == kTargetStateA || state == kTargetStateB;
    }

    inline constexpr bool DispatcherNeedsTarget(uint32_t state)
    {
        return state == kDispatchStateWithTargetA || state == kDispatchStateWithTargetB ||
               state == kDispatchStateWithTargetC;
    }
}
