#include "load_sentinel_policy.h"

#include "test_check.h"

using OpenShimTest::Check;
using namespace BZROpenShim::LoadSentinelPolicy;

namespace
{
    void TestGrowthAlert()
    {
        Check(ShouldAlertGrowth(30, 60), "a 30-object jump in a 60-object world calls out the class");
        Check(ShouldAlertGrowth(300, 1300), "the 2026-12-16 flood class trips it hard");
        Check(!ShouldAlertGrowth(29, 60), "a steady base's trickle never trips it");
        Check(!ShouldAlertGrowth(40, 20), "small worlds (<=60 objects) never trip it");
        Check(!ShouldAlertGrowth(0, 1500) && !ShouldAlertGrowth(-5, 1500), "no growth, no alert");
    }

    void TestCapLevels()
    {
        Check(CapLevel(999) == 0 && CapLevel(0) == 0, "below the warn line stays quiet");
        Check(CapLevel(1000) == 1 && CapLevel(1199) == 1, "1000 objects warns once");
        Check(CapLevel(1200) == 2 && CapLevel(1900) == 2, "1200 objects warns loudly");
    }
}

int main()
{
    TestGrowthAlert();
    TestCapLevels();
    if (OpenShimTest::FailureCount() != 0)
    {
        std::fprintf(stderr, "load_sentinel_policy_tests: %d check(s) failed\n", OpenShimTest::FailureCount());
        return 1;
    }
    std::printf("load_sentinel_policy_tests: all checks passed\n");
    return 0;
}
