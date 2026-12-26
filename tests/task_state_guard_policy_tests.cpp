// Tests for the UnitTask state-machine guard rules (include/task_state_guard_policy.h).

#include "task_state_guard_policy.h"

#include "test_check.h"

using OpenShimTest::Check;
using namespace BZROpenShim::TaskStateGuardPolicy;

int main()
{
    // The target-task-state check releases the task on states 5 and 8 only.
    Check(TargetStateMatches(5), "state 5 releases the waiting task");
    Check(TargetStateMatches(8), "state 8 releases the waiting task");
    Check(!TargetStateMatches(0), "state 0 does not match");
    Check(!TargetStateMatches(1), "state 1 does not match");
    Check(!TargetStateMatches(2), "state 2 does not match");
    Check(!TargetStateMatches(4), "state 4 does not match");
    Check(!TargetStateMatches(6), "state 6 does not match");
    Check(!TargetStateMatches(7), "state 7 does not match");
    Check(!TargetStateMatches(9), "state 9 does not match");
    Check(!TargetStateMatches(12), "state 12 does not match");
    Check(!TargetStateMatches(13), "state 13 (done) does not match");

    // Dispatcher states that read the target object: 2, 11 and 12.
    Check(DispatcherNeedsTarget(2), "state 2 reads the target position");
    Check(DispatcherNeedsTarget(11), "state 11 reads the target position");
    Check(DispatcherNeedsTarget(12), "state 12 reads the target position");
    Check(!DispatcherNeedsTarget(1), "state 1 does not read the target");
    Check(!DispatcherNeedsTarget(3), "state 3 does not read the target");
    Check(!DispatcherNeedsTarget(4), "state 4 does not read the target");
    Check(!DispatcherNeedsTarget(5), "state 5 does not read the target");
    Check(!DispatcherNeedsTarget(6), "state 6 does not read the target");
    Check(!DispatcherNeedsTarget(7), "state 7 does not read the target");
    Check(!DispatcherNeedsTarget(8), "state 8 does not read the target");
    Check(!DispatcherNeedsTarget(9), "state 9 does not read the target");
    Check(!DispatcherNeedsTarget(10), "state 10 does not read the target");
    Check(!DispatcherNeedsTarget(13), "state 13 (done) does not read the target");

    // Layout offsets stay where the stock code reads them.
    Check(kTaskStateOffset == 0x08, "task state offset");
    Check(kTaskTargetHandleOffset == 0x14, "target handle offset");
    Check(kTaskNextHandleOffset == 0x24, "next handle offset");
    Check(kProcessCurrentTaskOffset == 0x38, "AiProcess current task offset");
    Check(kGameObjectProcessOffset == 0xFC, "GameObject AiProcess offset");
    Check(kNextStateTargetGone == 1, "target-gone state");
    Check(kNextStateMatched == 2, "matched state");

    return OpenShimTest::ExitCode();
}
