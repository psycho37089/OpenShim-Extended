// Tests for the AI siege rules (include/ai_siege_policy.h).

#include "ai_siege_policy.h"

#include "test_check.h"

#include <cmath>

using OpenShimTest::Check;
using namespace BZROpenShim::AiSiegePolicy;

int main()
{
    Check(CanAttackFrom(0.0f) && CanAttackFrom(380.0f), "in reach up to the attack range");
    Check(!CanAttackFrom(380.5f), "past the attack range: drive in first");

    // Target at the origin, howitzer 500 m east: the first candidate is on
    // the howitzer's side at the standoff distance (320 m).
    Candidate c[kMaxCandidates];
    const int n = CandidateWaypoints(0.0f, 0.0f, 500.0f, 0.0f, c, kMaxCandidates);
    Check(n == 15, "3 distances x 5 angles");
    Check(std::fabs(c[0].x - 320.0f) < 0.01f && std::fabs(c[0].z) < 0.01f, "direct line standoff point");
    Check(std::fabs(c[0].dist - 320.0f) < 0.01f, "standoff distance recorded");
    // Second candidate: rotated -20 deg about the target: x = 320*cos20, z = -320*sin20.
    Check(std::fabs(c[1].x - 320.0f * std::cos(0.34906585f)) < 0.05f &&
              std::fabs(c[1].z + 320.0f * std::sin(0.34906585f)) < 0.05f,
          "first rotation candidate");
    // Second ring (scale 0.85): distance 272 m.
    Check(std::fabs(c[5].dist - 272.0f) < 0.01f, "shorter ring second");
    // All candidates sit on their ring distance from the target.
    for (int i = 0; i < n; ++i)
    {
        const float r = std::sqrt(c[i].x * c[i].x + c[i].z * c[i].z);
        Check(std::fabs(r - c[i].dist) < 0.05f, "candidate is exactly at its ring distance");
        Check(c[i].dist <= 380.0f, "every candidate is inside the attack range");
    }
    // Degenerate: howitzer on the target's spot -> still returns a full list.
    const int n2 = CandidateWaypoints(10.0f, 10.0f, 10.0f, 10.0f, c, kMaxCandidates);
    Check(n2 == 15, "same spot still yields candidates");
    Check(CandidateWaypoints(0.0f, 0.0f, 1.0f, 0.0f, nullptr, 4) == 0, "no output buffer: none");
    Check(CandidateWaypoints(0.0f, 0.0f, 1.0f, 0.0f, c, 3) == 3, "buffer capped");
    // West-side approach stays on the west side.
    const int n3 = CandidateWaypoints(0.0f, 0.0f, -500.0f, 0.0f, c, kMaxCandidates);
    Check(n3 == 15 && std::fabs(c[0].x + 320.0f) < 0.01f, "west approach candidate");
    return OpenShimTest::ExitCode();
}
