// Tests for the AI siege rules (include/ai_siege_policy.h).

#include "ai_siege_policy.h"

#include "test_check.h"

#include <cmath>

using OpenShimTest::Check;
using namespace BZROpenShim::AiSiegePolicy;

int main()
{
    Check(CanAttackFrom(0.0f) && CanAttackFrom(kAttackRange - 0.01f), "in reach up to the attack range");
    Check(!CanAttackFrom(kAttackRange + 0.5f), "past the attack range: drive in first");
    Check(kAttackRange <= kShellReach, "attack range sits inside the shell reach");
    Check(kShellReach >= 570.0f, "shell reach is the ballistic 574 m, not the 400 m rangeScan");
    // 1.1.0.269: real shell reach - flat v^2/g = 574 m, less on higher ground.
    Check(std::fabs(ShellMaxRange(0.0f) - 573.98f) < 0.1f, "flat shell reach is v^2/g = 574 m");
    Check(ShellCanReach(540.0f, 0.0f) && ShellCanReach(560.0f, 0.0f), "flat targets inside the 2% margin reach");
    Check(!ShellCanReach(573.0f, 0.0f) && !ShellCanReach(575.0f, 0.0f), "573-575 m flat is past the margin (live 1.1.0.268 miss)");
    Check(std::fabs(ShellMaxRange(20.0f) - 553.6f) < 0.2f, "target 20 m higher: 553.6 m reach");
    Check(!ShellCanReach(550.0f, 20.0f), "higher target at 550 m is out of reach");
    Check(ShellCanReach(530.0f, 20.0f), "higher target at 530 m is in reach");
    Check(!ShellCanReach(584.0f, -20.0f) && ShellCanReach(576.0f, -20.0f), "lower target: reach grows to ~594 m (582 m with margin)");
    Check(ShellMaxRange(600.0f) == 0.0f, "target above the apex: no reach");

    // Target at the origin, howitzer 500 m east: the first candidate is on
    // the howitzer's side at the standoff distance (320 m).
    Candidate c[kMaxCandidates];
    const int n = CandidateWaypoints(0.0f, 0.0f, 500.0f, 0.0f, c, kMaxCandidates);
    Check(n == 15, "3 distances x 5 angles");
    Check(std::fabs(c[0].x - kStandoffRange) < 0.01f && std::fabs(c[0].z) < 0.01f, "direct line standoff point");
    Check(std::fabs(c[0].dist - kStandoffRange) < 0.01f, "standoff distance recorded");
    // Second candidate: rotated -20 deg about the target: x = S*cos20, z = -S*sin20.
    Check(std::fabs(c[1].x - kStandoffRange * std::cos(0.34906585f)) < 0.05f &&
              std::fabs(c[1].z + kStandoffRange * std::sin(0.34906585f)) < 0.05f,
          "first rotation candidate");
    // Second ring (scale 0.85).
    Check(std::fabs(c[5].dist - kStandoffRange * 0.85f) < 0.01f, "shorter ring second");
    // All candidates sit on their ring distance from the target.
    for (int i = 0; i < n; ++i)
    {
        const float r = std::sqrt(c[i].x * c[i].x + c[i].z * c[i].z);
        Check(std::fabs(r - c[i].dist) < 0.05f, "candidate is exactly at its ring distance");
        Check(c[i].dist <= kAttackRange, "every candidate is inside the attack range");
    }
    // Degenerate: howitzer on the target's spot -> still returns a full list.
    const int n2 = CandidateWaypoints(10.0f, 10.0f, 10.0f, 10.0f, c, kMaxCandidates);
    Check(n2 == 15, "same spot still yields candidates");
    Check(CandidateWaypoints(0.0f, 0.0f, 1.0f, 0.0f, nullptr, 4) == 0, "no output buffer: none");
    Check(CandidateWaypoints(0.0f, 0.0f, 1.0f, 0.0f, c, 3) == 3, "buffer capped");
    // West-side approach stays on the west side.
    const int n3 = CandidateWaypoints(0.0f, 0.0f, -500.0f, 0.0f, c, kMaxCandidates);
    Check(n3 == 15 && std::fabs(c[0].x + kStandoffRange) < 0.01f, "west approach candidate");
    return OpenShimTest::ExitCode();
}
