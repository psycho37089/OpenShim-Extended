// cpu_affinity.cpp
// BZR Open Shim - [Performance] CpuAffinity: pin the game process to one
// physical CPU core when the game starts. Rules: include/cpu_affinity_policy.h
// (tests/cpu_affinity_policy_tests.cpp).
//
// Redux's frame loop is a single hot thread (sim + Ogre scene walk). The pin
// keeps it on one core's caches instead of letting the scheduler hop it
// between cores / SMT siblings, and away from logical CPU 0 (interrupts).
// Auto picks the highest-efficiency-class core that does not hold CPU 0, so a
// hybrid Intel part lands on a P-core and an all-same AMD part on the last
// core. 1.1.0.258: opt-in - absent key = off (Options > OpenShim > Experimental
// & Diagnostics > CPU Affinity); kill switches: [Performance] CpuAffinity = off,
// or the environment flag OPENSHIM_DISABLE_CPU_AFFINITY.

#include "cpu_affinity.h"

#include "bzr_options_ui.h"
#include "cpu_affinity_policy.h"
#include "shim_log.h"

#include <windows.h>
#include <cstdint>
#include <string>

namespace BZROpenShim
{
    namespace
    {
        constexpr size_t kMaxCores = 64;
        // 256 core records of 48 bytes on x86 (GetLogicalProcessorInformationEx).
        constexpr DWORD kTopologyBytes = 16384;

        // Collects the physical cores of processor group 0 (the x86 game runs in
        // group 0 on every Windows 10/11 machine with 64 or fewer logical CPUs).
        size_t CollectCores(CpuAffinityPolicy::Core* cores, size_t cap, unsigned& logicalCountOut)
        {
            logicalCountOut = 0;
            DWORD bytes = 0;
            GetLogicalProcessorInformationEx(RelationProcessorCore, nullptr, &bytes);
            if (bytes == 0 || bytes > kTopologyBytes)
                return 0;
            static uint8_t buffer[kTopologyBytes];
            if (!GetLogicalProcessorInformationEx(
                    RelationProcessorCore,
                    reinterpret_cast<PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX>(buffer), &bytes))
                return 0;
            size_t count = 0;
            // 1.1.0.254: the walk bounds by the two DWORD header (Relationship +
            // Size), not sizeof(SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX) - that
            // struct's union is larger than a RelationProcessorCore record (48 B
            // on x86), so the old bound dropped the last physical core (live
            // 1.1.0.253 logged '15 physical cores' on a 16-core CPU and picked
            // CPU 28 instead of 30).
            DWORD offset = 0;
            while (offset + 8 <= bytes)
            {
                auto* entry =
                    reinterpret_cast<PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX>(buffer + offset);
                if (entry->Size < 8 || offset + entry->Size > bytes)
                    break;
                if (entry->Relationship == RelationProcessorCore && count < cap)
                {
                    uint32_t mask = 0;
                    for (WORD g = 0; g < entry->Processor.GroupCount; ++g)
                    {
                        if (entry->Processor.GroupMask[g].Group == 0)
                            mask |= static_cast<uint32_t>(entry->Processor.GroupMask[g].Mask);
                    }
                    cores[count].mask = mask;
                    cores[count].efficiencyClass = entry->Processor.EfficiencyClass;
                    ++count;
                }
                offset += entry->Size;
            }
            logicalCountOut = static_cast<unsigned>(GetActiveProcessorCount(ALL_PROCESSOR_GROUPS));
            if (logicalCountOut == 0)
            {
                SYSTEM_INFO info = {};
                GetSystemInfo(&info);
                logicalCountOut = info.dwNumberOfProcessors;
            }
            return count;
        }

        const char* ModeName(CpuAffinityPolicy::Mode mode)
        {
            switch (mode)
            {
            case CpuAffinityPolicy::Mode::Auto:
                return "auto";
            case CpuAffinityPolicy::Mode::Explicit:
                return "explicit";
            case CpuAffinityPolicy::Mode::Off:
            default:
                return "off";
            }
        }
    }

    void ApplyCpuAffinityAtStartup()
    {
        if (EnvFlagEnabled("OPENSHIM_DISABLE_CPU_AFFINITY"))
        {
            LogShimA(LogLevel::Info, "perf",
                     "[PERF] affinity: disabled by OPENSHIM_DISABLE_CPU_AFFINITY");
            return;
        }

        std::string text;
        const bool present = TryGetUserConfigString("Performance", "CpuAffinity", text);
        const char* option = present ? text.c_str() : "<absent>";

        CpuAffinityPolicy::Core cores[kMaxCores] = {};
        unsigned logical = 0;
        const size_t count = CollectCores(cores, kMaxCores, logical);
        const auto plan =
            CpuAffinityPolicy::BuildPlan(present ? text.c_str() : nullptr, cores, count, logical);

        if (!plan.ok || plan.mask == 0)
        {
            LogShimA(LogLevel::Info, "perf",
                     "[PERF] affinity: %s (option=%s) cores=%u logical=%u -> not changed",
                     ModeName(plan.mode), option, static_cast<unsigned>(count), logical);
            return;
        }

        if (!SetProcessAffinityMask(GetCurrentProcess(), static_cast<DWORD_PTR>(plan.mask)))
        {
            LogShimA(LogLevel::Warn, "perf",
                     "[PERF] affinity: %s (option=%s) mask=0x%X -> SetProcessAffinityMask failed err=%lu",
                     ModeName(plan.mode), option, plan.mask, GetLastError());
            return;
        }

        DWORD_PTR processMask = 0;
        DWORD_PTR systemMask = 0;
        GetProcessAffinityMask(GetCurrentProcess(), &processMask, &systemMask);
        LogShimA(LogLevel::Info, "perf",
                 "[PERF] affinity: %s (option=%s) -> pinned to logical CPU %u mask=0x%X (of %u logical, %u physical cores; readback=0x%X)",
                 ModeName(plan.mode), option, plan.cpu, plan.mask, logical,
                 static_cast<unsigned>(count), static_cast<unsigned>(processMask));
    }
}
