#pragma once
// load_sentinel_policy.h
// Pure rules for the live-load sentinel (diagnostics only). No Windows or
// engine calls, so tests/load_sentinel_policy_tests.cpp runs them directly.
// The engine side is src/patches/load_sentinel.cpp.

namespace BZROpenShim
{
    namespace LoadSentinelPolicy
    {
        // A class that gained at least this many live objects in one 30 s
        // census window, while the whole world holds at least the second
        // number, is called out. Chosen against the 2026-12-16 paratrooper
        // flood (+300 in ~12 s; world totals 1200-1900) and small honest
        // bases (tens of objects): steady bases never trip it.
        inline constexpr int kGrowthAlertDelta = 30;
        inline constexpr int kGrowthAlertTotal = 60;

        inline bool ShouldAlertGrowth(int delta, int totalAlive)
        {
            return delta >= kGrowthAlertDelta && totalAlive >= kGrowthAlertTotal;
        }

        // Live-object totals seen in the 2026-12-16 meltdowns: ~1300 objects
        // / ~960 persons froze the frame below 1 fps. Warn early, loudly
        // later; 0 = quiet.
        inline constexpr int kCapWarnLevel1 = 1000;
        inline constexpr int kCapWarnLevel2 = 1200;

        inline int CapLevel(int totalAlive)
        {
            if (totalAlive >= kCapWarnLevel2)
                return 2;
            if (totalAlive >= kCapWarnLevel1)
                return 1;
            return 0;
        }
    }
}
