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

    // Silo sites stand AT the scrap piles (1.1.0.266), three rings per pile
    // (1.1.0.273); bearing 0 faces the base.
    Point outSilo[kMaxSiloCandidates];
    const Point scrap[2] = { { 400.0f, 0.0f }, { 120.0f, 0.0f } };
    const int s = SiloNearScrapSites(0.0f, 0.0f, scrap, 2, outSilo, kMaxSiloCandidates);
    Check(s == 48, "two piles x eight bearings x three rings");
    Check(std::fabs(outSilo[0].x - (120.0f - kSiloRingDist)) < 0.01f && std::fabs(outSilo[0].z) < 0.01f,
          "primary silo site faces the base at the nearest scrap pile");
    const float r1 = std::sqrt((outSilo[1].x - 120.0f) * (outSilo[1].x - 120.0f) + outSilo[1].z * outSilo[1].z);
    Check(std::fabs(r1 - kSiloRingDist) < 0.02f, "silo alternate stays on the pile ring");
    const float r7 =
        std::sqrt((outSilo[7].x - 120.0f) * (outSilo[7].x - 120.0f) + outSilo[7].z * outSilo[7].z);
    Check(std::fabs(r7 - kSiloRingDist) < 0.02f && outSilo[7].x > 120.0f,
          "last bearing is the opposite side of the pile");
    Check(std::fabs(outSilo[8].x - (400.0f - kSiloRingDist)) < 0.02f && std::fabs(outSilo[8].z) < 0.02f,
          "then the next pile at its inner ring");
    Check(std::fabs(std::sqrt((outSilo[16].x - 120.0f) * (outSilo[16].x - 120.0f) + outSilo[16].z * outSilo[16].z) -
                    (kSiloRingPads[1])) < 0.02f,
          "after every pile's inner ring, the mid ring comes (pile radius 0 + pad 26)");
    // A far pile (300 m south): the ring sits at the pile, not clamped near the base.
    const Point farScrap[1] = { { 0.0f, -300.0f } };
    Check(SiloNearScrapSites(0.0f, 0.0f, farScrap, 1, outSilo, kMaxSiloCandidates) == 24 &&
              std::fabs(std::sqrt(outSilo[0].x * outSilo[0].x + (outSilo[0].z + 300.0f) * (outSilo[0].z + 300.0f)) -
                        kSiloRingDist) < 0.02f &&
              outSilo[0].z > -300.0f,
          "far pile: ring at the pile facing the base");
    Check(std::fabs(std::sqrt(outSilo[8].x * outSilo[8].x + (outSilo[8].z + 300.0f) * (outSilo[8].z + 300.0f)) -
                    kSiloRingPads[1]) < 0.02f,
          "second ring of the far pile is the mid pad");
    // Scrap at the base spot itself still gets its pile rings.
    Check(SiloNearScrapSites(0.0f, 0.0f, onBase, 1, outSilo, kMaxSiloCandidates) == 24,
          "scrap at the base: rings still offered");
    // 1.1.0.273: scrap leftovers inside the base (< 120 m) are skipped when a
    // farther pile exists - silos belong way out.
    const Point nearFar[2] = { { 60.0f, 0.0f }, { 300.0f, 0.0f } };
    Check(SiloNearScrapSites(0.0f, 0.0f, nearFar, 2, outSilo, kMaxSiloCandidates) == 24 &&
              std::fabs(outSilo[0].x - (300.0f - kSiloRingDist)) < 0.02f,
          "piles inside the base are skipped for the farther pile");
    Check(SiloNearScrapSites(0.0f, 0.0f, scrap, 2, outSilo, 3) == 3, "silo candidates capped by buffer");
    // A pile is a CLUSTER of chunks: one pile, ring at radius + pad, clear of
    // every chunk by the standing clearance. (1.1.0.267)
    const Point pile[4] = { { 112.0f, 0.0f }, { 128.0f, 0.0f }, { 120.0f, 8.0f }, { 120.0f, -8.0f } };
    Check(SiloNearScrapSites(0.0f, 0.0f, pile, 4, outSilo, kMaxSiloCandidates) == 24,
          "a scrap pile cluster is one pile with eight bearings x three rings");
    const float ring2 = 8.0f + kSiloRingPad;
    Check(std::fabs(outSilo[0].x - (120.0f - ring2)) < 0.05f && std::fabs(outSilo[0].z) < 0.05f,
          "clustered pile: ring at pile radius + pad, facing the base");
    float minChunk = 1.0e9f;
    for (int c = 0; c < 4; ++c)
    {
        const float dx = outSilo[0].x - pile[c].x, dz = outSilo[0].z - pile[c].z;
        const float d = std::sqrt(dx * dx + dz * dz);
        if (d < minChunk)
            minChunk = d;
    }
    Check(minChunk >= 12.0f, "clustered pile site clears every chunk by the 12 m standing clearance");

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
