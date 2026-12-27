#pragma once

// Pure policy for the startup CPU-affinity pin ([Performance] CpuAffinity,
// src/patches/cpu_affinity.cpp, tests/cpu_affinity_policy_tests.cpp).
//
// Redux's frame loop is one hot thread: sim + the Ogre scene walk. Windows
// bounces it between cores and logical siblings; pinning the process to one
// physical core keeps its working set on one core's caches and off CPU 0
// (the interrupt magnet). On a hybrid CPU (Intel P/E) the pick is a core of
// the highest EfficiencyClass - Win32 documents a higher value as "greater
// performance and less efficiency", i.e. P-cores.
//
// Text values ([Performance] CpuAffinity in openshim.ini):
//   (absent) / "off" / "none" -> Off: DEFAULT, leave the process affinity
//                         alone (1.1.0.258: opt-in - the pin made shell/menu
//                         transitions lag on the 16-core Ryzen dev box)
//   "auto" / "on"       -> Auto: one fastest-class physical core; the last such
//                         core not holding logical CPU 0 when one exists
//   "N" (N >= 1)       -> Explicit: single logical CPU N (< logicalCount)
// Anything else (including "0") reads as Off: unrecognised text never pins.

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace BZROpenShim
{
    namespace CpuAffinityPolicy
    {
        enum class Mode
        {
            Off = 0,
            Auto = 1,
            Explicit = 2
        };

        struct Core
        {
            uint32_t mask = 0;            // logical processors of one physical core (group 0)
            uint8_t efficiencyClass = 0;  // PROCESSOR_RELATIONSHIP.EfficiencyClass
        };

        struct Plan
        {
            Mode mode = Mode::Off;
            uint32_t mask = 0;  // SetProcessAffinityMask value; 0 = do not touch
            unsigned cpu = 0;   // lowest logical CPU in mask (for the log line)
            bool ok = false;
        };

        inline char LowerAscii(char ch)
        {
            return (ch >= 'A' && ch <= 'Z') ? static_cast<char>(ch + 32) : ch;
        }

        // Parses the option text; cpuOut is the explicit logical CPU when the
        // mode comes back Explicit. Pure ASCII, no allocation.
        inline Mode ParseMode(const char* text, unsigned logicalCount, unsigned& cpuOut)
        {
            cpuOut = 0;
            if (!text)
                return Mode::Off; // 1.1.0.258: absent key = off (opt-in row)
            while (*text == ' ' || *text == '\t')
                ++text;
            char buf[32] = {};
            size_t n = 0;
            while (text[n] != '\0' && text[n] != ' ' && text[n] != '\t' && n < sizeof(buf) - 1)
            {
                buf[n] = LowerAscii(text[n]);
                ++n;
            }
            buf[n] = '\0';
            if (std::strcmp(buf, "auto") == 0 || std::strcmp(buf, "on") == 0)
                return Mode::Auto;
            if (buf[0] == '\0' || std::strcmp(buf, "off") == 0 || std::strcmp(buf, "none") == 0 ||
                std::strcmp(buf, "false") == 0)
                return Mode::Off;
            unsigned long value = 0;
            bool digits = buf[0] != '\0';
            for (size_t i = 0; buf[i] != '\0'; ++i)
            {
                if (buf[i] < '0' || buf[i] > '9')
                {
                    digits = false;
                    break;
                }
                value = value * 10 + static_cast<unsigned long>(buf[i] - '0');
                if (value > 63)
                {
                    digits = false;
                    break;
                }
            }
            if (digits && value >= 1 && value < logicalCount)
            {
                cpuOut = static_cast<unsigned>(value);
                return Mode::Explicit;
            }
            return Mode::Off;
        }

        // Auto pick: highest efficiency class (P-cores on a hybrid CPU), then
        // the last core of that class that does not hold logical CPU 0; if all
        // of them hold it (single-core machine) the last top-class core anyway.
        inline Plan AutoPlan(const Core* cores, size_t count, unsigned logicalCount)
        {
            Plan plan;
            plan.mode = Mode::Auto;
            if (!cores || count == 0 || logicalCount == 0)
                return plan;
            const uint32_t valid = logicalCount >= 32 ? 0xFFFFFFFFu : ((1u << logicalCount) - 1u);
            bool have = false;
            uint8_t best = 0;
            for (size_t i = 0; i < count; ++i)
            {
                if ((cores[i].mask & valid) == 0)
                    continue;
                if (!have || cores[i].efficiencyClass > best)
                {
                    best = cores[i].efficiencyClass;
                    have = true;
                }
            }
            if (!have)
                return plan;
            const Core* pick = nullptr;
            const Core* pickAny = nullptr;
            for (size_t i = 0; i < count; ++i)
            {
                const uint32_t m = cores[i].mask & valid;
                if (m == 0 || cores[i].efficiencyClass != best)
                    continue;
                pickAny = &cores[i];
                if ((m & 1u) == 0)
                    pick = &cores[i];
            }
            if (!pick)
                pick = pickAny;
            plan.mask = pick->mask & valid;
            plan.ok = plan.mask != 0;
            unsigned cpu = 0;
            uint32_t m = plan.mask;
            while ((m & 1u) == 0)
            {
                m >>= 1;
                ++cpu;
            }
            plan.cpu = cpu;
            return plan;
        }

        // Builds the plan from the option text (nullptr = key absent -> auto).
        inline Plan BuildPlan(const char* text, const Core* cores, size_t count, unsigned logicalCount)
        {
            unsigned cpu = 0;
            const Mode mode = ParseMode(text, logicalCount, cpu);
            if (mode == Mode::Explicit)
            {
                Plan plan;
                plan.mode = Mode::Explicit;
                if (cpu == 0 || cpu >= logicalCount)
                    return plan;
                plan.mask = 1u << cpu;
                plan.cpu = cpu;
                plan.ok = true;
                return plan;
            }
            if (mode == Mode::Auto)
                return AutoPlan(cores, count, logicalCount);
            return Plan{};
        }
    }
}
