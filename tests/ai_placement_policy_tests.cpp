// Tests for the AI expansion placement rules (include/ai_placement_policy.h).

#include "ai_placement_policy.h"

#include "test_check.h"

#include <cmath>

using OpenShimTest::Check;
using namespace BZROpenShim::AiPlacementPolicy;

int main()
{
    Point out[kMaxCandidates];

    // Empty input: no sites.
    Check(CorridorSites(0.0f, 0.0f, nullptr, 0, out, kMaxCandidates) == 0, "no threats: no corridor sites");
    Check(SiloNearScrapSites(0.0f, 0.0f, nullptr, 0, out, kMaxCandidates) == 0, "no scrap: no silo sites");

    // Nearest threat wins: base at origin, threats 300 m east and 150 m north.
    const Point threats[2] = { { 300.0f, 0.0f }, { 0.0f, -150.0f } };
    const int n = CorridorSites(0.0f, 0.0f, threats, 2, out, kMaxCandidates);
    Check(n == 5, "five corridor candidates");
    // 150 * 0.45 = 67.5 m toward the nearer threat (south, -z).
    Check(std::fabs(out[0].x) < 0.01f && std::fabs(out[0].z + 67.5f) < 0.01f, "primary corridor site on the threat line");
    // Nearer alternate: 67.5 - 18 = 49.5 m, farther: 67.5 + 18 = 85.5 m.
    Check(std::fabs(out[1].z + 49.5f) < 0.01f, "shorter corridor alternate");
    Check(std::fabs(out[2].z + 85.5f) < 0.01f, "farther corridor alternate");
    // Rotated alternate sits at the same 67.5 m radius.
    const float rotR = std::sqrt(out[3].x * out[3].x + out[3].z * out[3].z);
    Check(std::fabs(rotR - 67.5f) < 0.05f && out[3].x > 0.0f, "rotated corridor alternate stays on the ring");

    // Clamping: a far threat (500 m) caps the site at 90 m; a near one (30 m)
    // floors it at 40 m.
    const Point farThreat[1] = { { 500.0f, 0.0f } };
    Check(CorridorSites(0.0f, 0.0f, farThreat, 1, out, kMaxCandidates) == 5, "far threat sites");
    Check(std::fabs(out[0].x - kCorridorMaxDist) < 0.01f, "corridor distance capped");
    const Point nearThreat[1] = { { 30.0f, 0.0f } };
    Check(CorridorSites(0.0f, 0.0f, nearThreat, 1, out, kMaxCandidates) == 5, "near threat sites");
    Check(std::fabs(out[0].x - kCorridorMinDist) < 0.01f, "corridor distance floored");
    // A threat on the base spot itself yields no corridor.
    const Point onBase[1] = { { 0.0f, 0.0f } };
    Check(CorridorSites(0.0f, 0.0f, onBase, 1, out, kMaxCandidates) == 0, "threat at the base: no corridor");

    // Silo sites: scrap 120 m east -> 120 * 0.5 = 60 m toward it.
    const Point scrap[2] = { { 400.0f, 0.0f }, { 120.0f, 0.0f } };
    const int s = SiloNearScrapSites(0.0f, 0.0f, scrap, 2, out, kMaxCandidates);
    Check(s == 5, "five silo candidates");
    Check(std::fabs(out[0].x - 60.0f) < 0.01f && std::fabs(out[0].z) < 0.01f, "primary silo site toward nearest scrap");
    Check(std::fabs(out[1].x - 48.0f) < 0.01f, "shorter silo alternate");
    Check(std::fabs(out[2].x - 72.0f) < 0.01f, "farther silo alternate");
    // Clamp: scrap 300 m away -> capped at 90 m; scrap 20 m away -> floored at 40.
    const Point farScrap[1] = { { 0.0f, -300.0f } };
    Check(SiloNearScrapSites(0.0f, 0.0f, farScrap, 1, out, kMaxCandidates) == 5 &&
              std::fabs(out[0].z + kSiloMaxDist) < 0.01f,
          "silo distance capped");
    const Point nearScrap[1] = { { 20.0f, 0.0f } };
    Check(SiloNearScrapSites(0.0f, 0.0f, nearScrap, 1, out, kMaxCandidates) == 5 &&
              std::fabs(out[0].x - kSiloMinDist) < 0.01f,
          "silo distance floored");
    Check(SiloNearScrapSites(0.0f, 0.0f, onBase, 1, out, kMaxCandidates) == 0, "scrap on the base: no silo site");
    Check(SiloNearScrapSites(0.0f, 0.0f, scrap, 2, out, 3) == 3, "silo candidates capped by buffer");
    Check(CorridorSites(0.0f, 0.0f, threats, 2, nullptr, 4) == 0, "no buffer: no corridor sites");

    // Base centroid offset is honoured (site is relative to the given base).
    const Point east[1] = { { 1100.0f, 500.0f } };
    Check(CorridorSites(1000.0f, 500.0f, east, 1, out, kMaxCandidates) == 5, "offset base works");
    Check(std::fabs(out[0].x - (1000.0f + 45.0f)) < 0.01f && std::fabs(out[0].z - 500.0f) < 0.01f,
          "offset corridor site");

    // NearestPointIndex itself.
    Check(NearestPointIndex(0.0f, 0.0f, threats, 2) == 1, "nearest index picks the closer point");
    Check(NearestPointIndex(0.0f, 0.0f, nullptr, 3) == -1, "no points: -1");
    return OpenShimTest::ExitCode();
}
