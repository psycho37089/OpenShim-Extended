// Tests for the service stay rules (include/service_stay_policy.h).

#include "service_stay_policy.h"

#include "test_check.h"

using OpenShimTest::Check;
using namespace BZROpenShim::ServiceStayPolicy;

int main()
{
    // Deficit tests: a unit is only "full" at max, not at a percentage.
    Check(NeedsRepair(50.0f, 100.0f), "half hull needs repair");
    Check(!NeedsRepair(99.8f, 100.0f), "within the half-point epsilon is full");
    Check(NeedsRepair(99.0f, 100.0f), "a whole point below max is not full");
    Check(!NeedsRepair(0.0f, 0.0f), "no hull capacity: nothing to repair");
    Check(NeedsReload(10, 50), "partial clip needs reload");
    Check(!NeedsReload(50, 50), "full clip is full");
    Check(!NeedsReload(0, 0), "unarmed unit (no ammo capacity) never needs reload");
    Check(FullyFilled(100.0f, 100.0f, 50, 50), "hull and ammo at max = filled");
    Check(!FullyFilled(100.0f, 100.0f, 49, 50), "one shell short = not filled");
    Check(!FullyFilled(99.0f, 100.0f, 50, 50), "hull short = not filled");
    Check(FullyFilled(100.0f, 100.0f, 0, 0), "unarmed unit full at max hull");

    // Depot range: the shipped 50 m circle (horizontal).
    Check(InRange(0.0f, 0.0f, 50.0f, 0.0f), "exactly 50 m is in range");
    Check(InRange(30.0f, 40.0f, 0.0f, 0.0f), "3-4-5 triangle at 50 m is in range");
    Check(!InRange(0.0f, 0.0f, 50.1f, 0.0f), "50.1 m is out of range");
    Check(!InRange(0.0f, 0.0f, 36.0f, 36.0f), "51 m diagonal is out of range");

    // Stay give-up: no gain for 20 s, or 60 s total.
    Check(!StayGaveUp(1000, 0, 0), "not staying: never gave up");
    Check(!StayGaveUp(10000, 1000, 5000), "gaining recently: stay");
    Check(!StayGaveUp(20000, 1000, 9000), "10 s without gain is still within the window");
    Check(StayGaveUp(21000, 1000, 1000), "20 s without gain: give up");
    Check(StayGaveUp(61000, 1000, 60000), "60 s stay: give up even while gaining");
    Check(!StayGaveUp(500, 1000, 1000), "clock before the stay start: no give-up");
    Check(StayBlocked(1000, 5000), "blocked during the cooldown");
    Check(!StayBlocked(6000, 5000), "free after the cooldown");
    Check(!StayBlocked(1000, 0), "no block recorded");

    return OpenShimTest::ExitCode();
}
