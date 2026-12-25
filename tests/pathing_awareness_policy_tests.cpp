// Tests for the pathing-awareness layer rules (include/pathing_awareness_policy.h).

#include "pathing_awareness_policy.h"

#include "test_check.h"

#include <cstring>

using OpenShimTest::Check;
using namespace BZROpenShim::PathingAwarenessPolicy;

namespace
{
    void TestFootprints()
    {
        Check(FootprintRadius("recycler") > FootprintRadius("turret"), "a recycler is a bigger footprint than a turret");
        Check(FootprintRadius("armory") == 38.0f, "armory footprint estimate");
        Check(FootprintRadius("wingman") == kCraftClearance, "unknown craft uses the craft clearance");
        Check(FootprintRadius(nullptr) == 0.0f, "no label: nothing");
        Check(!IsBlockingLabel("scrap"), "scrap never blocks");
        Check(!IsBlockingLabel("repairkit") && !IsBlockingLabel("ammopack"), "pods never block");
        Check(!IsBlockingLabel("geyser") && !IsBlockingLabel("spawnpnt"), "geysers and spawn markers never block");
        Check(IsBlockingLabel("wingman"), "craft block");
        Check(IsBlockingLabel("factory"), "buildings block");
        Check(!IsBlockingLabel(""), "empty label never blocks");
    }

    void TestOverlap()
    {
        const Obstacle obs[2] = { { 100.0f, 100.0f, 30.0f }, { 0.0f, 0.0f, 10.0f } };
        Check(Overlaps(100.0f, 100.0f, 6.0f, obs, 2), "inside a footprint overlaps");
        Check(Overlaps(100.0f + 35.0f, 100.0f, 6.0f, obs, 2), "30 + 6 reaches 36 > 35: overlaps");
        Check(!Overlaps(100.0f + 37.0f, 100.0f, 6.0f, obs, 2), "37 out: clear");
        Check(PointClear(500.0f, 500.0f, obs, 2), "far away is clear");
        Check(!PointClear(0.0f, 12.0f, obs, 2), "within radius + margin of the second obstacle");
        Check(PointClear(50.0f, 50.0f, nullptr, 0), "no obstacles: clear");
    }

    void TestApproachSlots()
    {
        // A building at the origin, unit to the east (unit is at +200 on x).
        const Obstacle building[1] = { { 0.0f, 0.0f, 40.0f } };
        Candidate slots[8] = {};
        const int n = RankApproachSlots(200.0f, 0.0f, 0.0f, 0.0f, 40.0f, building, 1, slots, 8);
        Check(n > 0, "a ring of clear slots exists around one building");
        if (n > 0)
        {
            // Nearest to the unit is on the unit's side of the building (x > 0).
            Check(slots[0].x > 0.0f, "nearest approach slot is on the unit's side");
            bool allClear = true;
            for (int i = 0; i < n; ++i)
                if (!PointClear(slots[i].x, slots[i].z, building, 1))
                    allClear = false;
            Check(allClear, "every returned slot is clear of the building");
            for (int i = 1; i < n; ++i)
                Check(DistSq(slots[i - 1].x, slots[i - 1].z, 200.0f, 0.0f) <=
                          DistSq(slots[i].x, slots[i].z, 200.0f, 0.0f),
                      "slots are sorted nearest first");
            const float reach = kCraftClearance + kMinClearance;
            Check(std::fabs(std::sqrt(DistSq(slots[0].x, slots[0].z, 0.0f, 0.0f)) - (40.0f + reach)) < 0.05f,
                  "first ring sits at footprint + clearance + margin");
        }

        // No obstacles: slots still sampled around the target.
        Candidate open[4] = {};
        Check(RankApproachSlots(10.0f, 10.0f, 100.0f, 100.0f, 5.0f, nullptr, 0, open, 4) == 4,
              "open field returns the requested number of slots");
        Check(RankApproachSlots(0.0f, 0.0f, 0.0f, 0.0f, 5.0f, nullptr, 0, nullptr, 4) == 0,
              "null output is rejected");
    }

    void TestDetour()
    {
        // Unit at origin heading east to (300, 0); a tank sits right ahead.
        const Obstacle blocker[1] = { { 30.0f, 0.0f, 12.0f } };
        Candidate detour{};
        int side = 0;
        Check(ChooseDetour(0.0f, 0.0f, 300.0f, 0.0f, 1, blocker, 1, detour, side),
              "a detour point exists around the blocker");
        Check(side == 1 && detour.z > 0.0f && detour.x > 0.0f, "side +1 steps to the left (+z) and still forward");
        Check(PointClear(detour.x, detour.z, blocker, 1), "the detour point is clear");

        // The left side is walled off: the opposite side is chosen.
        const Obstacle wall[2] = { { 30.0f, 35.0f, 30.0f }, { 30.0f, 0.0f, 12.0f } };
        Candidate d2{};
        int s2 = 0;
        Check(ChooseDetour(0.0f, 0.0f, 300.0f, 0.0f, 1, wall, 2, d2, s2), "a detour exists with one side blocked");
        Check(s2 == -1 && d2.z < 0.0f, "falls back to the other side");

        // Both sides blocked: no detour.
        const Obstacle boxed[3] = { { 15.0f, 35.0f, 40.0f }, { 15.0f, -35.0f, 40.0f }, { 30.0f, 0.0f, 12.0f } };
        Candidate d3{};
        int s3 = 0;
        Check(!ChooseDetour(0.0f, 0.0f, 30.0f, 0.0f, 1, boxed, 3, d3, s3), "boxed in: no detour");
        Check(!ChooseDetour(0.0f, 0.0f, 0.0f, 0.0f, 1, blocker, 1, d3, s3), "already at the destination: no detour");
    }

    void TestYield()
    {
        // Blocker 20 m east of the unit; yield pushes it sideways off the lane.
        Candidate y{};
        int side = 0;
        Check(ChooseYieldPoint(0.0f, 0.0f, 20.0f, 0.0f, 1, nullptr, 0, y, side), "a yield point exists");
        Check(side == 1 && y.z > 20.0f && y.x >= 20.0f, "the blocker is pushed sideways and slightly forward");
        const Obstacle fence[1] = { { 20.0f, 40.0f, 30.0f } };
        Candidate y2{};
        int s2 = 0;
        Check(ChooseYieldPoint(0.0f, 0.0f, 20.0f, 0.0f, 1, fence, 1, y2, s2), "a yield point exists with the +z side fenced");
        Check(s2 == -1 && y2.z < 0.0f, "the yield falls back to the free side");
        // Blocker on the unit: still deterministic (east -> +z side).
        Candidate y3{};
        int s3 = 0;
        Check(ChooseYieldPoint(5.0f, 5.0f, 5.0f, 5.0f, 1, nullptr, 0, y3, s3), "same spot still yields a point");
        Check(y3.x == 5.0f + kYieldAhead && y3.z == 5.0f + kYieldSide, "same spot pushes along the default direction");
    }

    void TestRigLane()
    {
        // Lane east from (0,0) to (100,0), corridor 12 m wide, 50 m ahead max.
        Check(InLane(0.0f, 0.0f, 100.0f, 0.0f, 20.0f, 0.0f, 12.0f, 50.0f), "on the lane ahead is in the lane");
        Check(InLane(0.0f, 0.0f, 100.0f, 0.0f, 20.0f, 11.0f, 12.0f, 50.0f), "near the lane edge is in the lane");
        Check(!InLane(0.0f, 0.0f, 100.0f, 0.0f, 20.0f, 13.0f, 12.0f, 50.0f), "outside the corridor is not");
        Check(!InLane(0.0f, 0.0f, 100.0f, 0.0f, -5.0f, 0.0f, 12.0f, 50.0f), "behind the unit is not in the lane");
        Check(!InLane(0.0f, 0.0f, 100.0f, 0.0f, 60.0f, 0.0f, 12.0f, 50.0f), "beyond the look-ahead is not");
        Check(InLane(0.0f, 0.0f, 30.0f, 0.0f, 25.0f, 0.0f, 12.0f, 50.0f), "a short lane ends at the destination");
        Check(!InLane(0.0f, 0.0f, 30.0f, 0.0f, 35.0f, 0.0f, 12.0f, 50.0f), "past a short destination is not in the lane");
        Check(!InLane(0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 12.0f, 50.0f), "no lane: nothing is in it");
        Check(kRigStallMs < kPathStallMs, "rigs get a shorter stall window than craft");
        Check(kRigLaneAheadMax > kCraftClearance, "the rig lane looks further than one clearance");
    }

    void TestTiming()
    {
        Check(!PathStalled(0, 999999), "no motion sample yet: not stalled");
        Check(!PathStalled(1000, 1000 + kPathStallMs - 1), "inside the stall window: wait");
        Check(PathStalled(1000, 1000 + kPathStallMs), "stalled for the full window");
        Check(!DetourWaitExpired(5000, 4999), "detour wait still running");
        Check(DetourWaitExpired(5000, 5000), "detour wait expired");
        Check(NextSide(1) == -1 && NextSide(-1) == 1 && NextSide(0) == 1, "sides alternate");
        Check(kDetourResumeMs > kPathStallMs, "the resume wait outlasts the stall window");
        Check(TargetClear(50.0f, 50.0f, nullptr, 0), "clear target accepted");
        const Obstacle b[1] = { { 50.0f, 50.0f, 20.0f } };
        Check(!TargetClear(55.0f, 50.0f, b, 1), "a target inside a footprint is rejected");
    }
}

int main()
{
    TestFootprints();
    TestOverlap();
    TestApproachSlots();
    TestDetour();
    TestYield();
    TestRigLane();
    TestTiming();
    return OpenShimTest::ExitCode();
}
