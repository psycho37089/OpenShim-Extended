// Tests for the armory pod spread rules (include/armory_spread_policy.h).

#include "armory_spread_policy.h"

#include "test_check.h"

using OpenShimTest::Check;
using namespace BZROpenShim::ArmorySpreadPolicy;

namespace
{
    void TestPodOrderIds()
    {
        Check(IsPodOrder(10), "GET_REPAIR is a pod order");
        Check(IsPodOrder(11), "GET_RELOAD is a pod order");
        Check(!IsPodOrder(4), "ATTACK is not");
        Check(!IsPodOrder(0), "idle is not");
    }

    void TestLabel()
    {
        Check(LabelIsArmory("armory"), "armory label");
        Check(!LabelIsArmory("repairdepot"), "repairdepot is not an armory");
        Check(!LabelIsArmory("servicedepot"), "servicedepot is not an armory");
        Check(!LabelIsArmory(""), "empty label is not an armory");
        Check(!LabelIsArmory(nullptr), "null label is not an armory");
    }

    void TestMargin()
    {
        Check(BetterArmory(0.25f, 1.0f), "half the distance: yes");
        Check(BetterArmory(0.8f, 1.0f), "20% closer: yes");
        Check(!BetterArmory(0.81f, 1.0f), "exactly 10% closer: no (strict)");
        Check(!BetterArmory(0.9f, 1.0f), "10% closer: no");
        Check(!BetterArmory(1.0f, 1.0f), "equal distance: no");
        Check(!BetterArmory(2.0f, 1.0f), "farther: no");
    }
}

int main()
{
    TestPodOrderIds();
    TestLabel();
    TestMargin();
    return OpenShimTest::ExitCode();
}
