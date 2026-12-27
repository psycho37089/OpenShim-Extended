#pragma once

// Startup CPU-affinity pin: [Performance] CpuAffinity (auto|off|<logical CPU>).
// Rules: include/cpu_affinity_policy.h; implementation src/patches/cpu_affinity.cpp.
// Called once from BZPlugin_Load (src/plugin/openshim_plugin.cpp) so the pin is
// in place before the game creates its threads and lasts the whole run.

namespace BZROpenShim
{
    void ApplyCpuAffinityAtStartup();
}
