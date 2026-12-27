// CpuAffinityPolicy: option text parsing and the auto core pick.
#include "cpu_affinity_policy.h"
#include "test_check.h"

#include <cstdio>

using namespace BZROpenShim::CpuAffinityPolicy;
using OpenShimTest::Check;

namespace
{
    void ParseTests()
    {
        unsigned cpu = 99;
        Check(ParseMode(nullptr, 16, cpu) == Mode::Off && cpu == 0, "absent text: off (opt-in)");
        Check(ParseMode("", 16, cpu) == Mode::Off, "empty text: off");
        Check(ParseMode("auto", 16, cpu) == Mode::Auto, "auto word");
        Check(ParseMode("on", 16, cpu) == Mode::Auto, "on word");
        Check(ParseMode("  AUTO  ", 16, cpu) == Mode::Auto, "auto word, padded, case-insensitive");
        Check(ParseMode("off", 16, cpu) == Mode::Off, "off");
        Check(ParseMode("none", 16, cpu) == Mode::Off, "none");
        Check(ParseMode("0", 16, cpu) == Mode::Off, "zero reads as off");
        Check(ParseMode("garbage", 16, cpu) == Mode::Off, "unknown text never pins");
        Check(ParseMode("3", 16, cpu) == Mode::Explicit && cpu == 3, "explicit logical CPU");
        Check(ParseMode(" 5 ", 16, cpu) == Mode::Explicit && cpu == 5, "explicit, padded");
        Check(ParseMode("16", 16, cpu) == Mode::Off, "out-of-range index: off");
        Check(ParseMode("999", 16, cpu) == Mode::Off, "huge index: off");
        Check(ParseMode("1x", 16, cpu) == Mode::Off, "trailing junk: off");
    }

    void AutoTests()
    {
        // Hybrid 12th-gen-like: 2 P-cores (HT: mask 0x3, 0xC, class 1) and 4
        // E-cores (0x30, 0xC0, 0x300, 0xC00, class 0), 16 logical CPUs.
        const Core hybrid[] = {{0x03, 1}, {0x0C, 1}, {0x030, 0}, {0x0C0, 0}, {0x300, 0}, {0xC00, 0}};
        Plan p = AutoPlan(hybrid, 6, 16);
        Check(p.ok && p.mode == Mode::Auto, "hybrid: plan built");
        Check(p.mask == 0x0C, "hybrid: last P-core, not the one holding CPU 0");
        Check(p.cpu == 2, "hybrid: lowest logical CPU of that core");
        Check((p.mask & 1u) == 0, "hybrid: CPU 0 never in the mask");

        // All-same AMD-like: 4 cores x 2 threads, no efficiency classes.
        const Core amd[] = {{0x03, 0}, {0x0C, 0}, {0x30, 0}, {0xC0, 0}};
        p = AutoPlan(amd, 4, 8);
        Check(p.ok && p.mask == 0xC0 && p.cpu == 6, "amd-like: last core, away from CPU 0");

        // Single physical core (mask holds CPU 0): still pinned to it.
        const Core single[] = {{0x01, 0}};
        p = AutoPlan(single, 1, 1);
        Check(p.ok && p.mask == 0x01 && p.cpu == 0, "single core: pinned to CPU 0");

        // Mask bits beyond logicalCount are dropped before the pick: a core
        // whose whole mask lies above the count is skipped, and the pick's
        // mask only carries valid logical CPUs.
        const Core clipped[] = {{0x01, 0}, {0x1E, 0}, {0x30, 0}};
        p = AutoPlan(clipped, 3, 4);
        Check(p.ok && p.mask == 0x0E && p.cpu == 1, "mask clipped to logicalCount");

        // No topology: nothing applied.
        p = AutoPlan(nullptr, 0, 8);
        Check(!p.ok && p.mode == Mode::Auto && p.mask == 0, "no cores: not applied");
        const Core empty[] = {{0, 0}};
        p = AutoPlan(empty, 1, 8);
        Check(!p.ok, "empty mask: not applied");
    }

    void BuildPlanTests()
    {
        const Core cores[] = {{0x03, 1}, {0x0C, 1}, {0x30, 0}};
        Plan p = BuildPlan(nullptr, cores, 3, 8);
        Check(!p.ok && p.mode == Mode::Off && p.mask == 0, "absent option: off, nothing pinned");
        p = BuildPlan("auto", cores, 3, 8);
        Check(p.ok && p.mode == Mode::Auto && p.mask == 0x0C, "auto option: auto plan");

        p = BuildPlan("off", cores, 3, 8);
        Check(!p.ok && p.mode == Mode::Off && p.mask == 0, "off: no mask");

        p = BuildPlan("3", cores, 3, 8);
        Check(p.ok && p.mode == Mode::Explicit && p.mask == 0x08 && p.cpu == 3, "explicit CPU 3");

        p = BuildPlan("0", cores, 3, 8);
        Check(!p.ok, "explicit 0 is off");

        p = BuildPlan("8", cores, 3, 8);
        Check(!p.ok, "explicit index == count: off");
    }
}

int main()
{
    ParseTests();
    AutoTests();
    BuildPlanTests();
    return OpenShimTest::ExitCode();
}
