// Tests for the AI enemy/location memory rules (include/ai_memory_policy.h).

#include "ai_memory_policy.h"

#include "test_check.h"

#include <cstring>

using OpenShimTest::Check;
using namespace BZROpenShim::AiMemoryPolicy;

namespace
{
    void TestSight()
    {
        const Point own[2] = { { 0.0f, 0.0f }, { 400.0f, 0.0f } };
        Check(Sighted(100.0f, 0.0f, own, 2), "100 m from an own object is sighted");
        Check(Sighted(40.0f, 110.0f, own, 2), "inside the radius in both axes");
        Check(!Sighted(0.0f, 121.0f, own, 2), "121 m out is not sighted");
        Check(Sighted(400.0f, 120.0f, own, 2), "the second own point sees too");
        Check(!Sighted(220.0f, 0.0f, own, 2), "midway between two own points, out of reach of both");
        Check(!Sighted(10.0f, 0.0f, nullptr, 0), "no own objects: nothing is seen");
        Check(!Sighted(10.0f, 0.0f, own, 0), "an empty own list sees nothing");
    }

    void TestObserve()
    {
        Entry e[kMaxEntries];
        int n = 0;
        std::memset(e, 0, sizeof(e));
        const int a = Observe(e, n, kMaxEntries, "supplydepot", true, 100.0f, 100.0f, 1000);
        Check(a == 0 && n == 1, "first sighting is a new entry");
        Check(e[0].isStructure == 1 && e[0].sightings == 1, "structure flag and first count");
        Check(std::strcmp(e[0].label, "supplydepot") == 0, "label copied");
        Check(e[0].firstSeenMs == 1000 && e[0].lastSeenMs == 1000, "first and last seen set");

        // Same label 10 m away: merged (moved, counted again, first seen kept).
        const int b = Observe(e, n, kMaxEntries, "supplydepot", true, 110.0f, 100.0f, 5000);
        Check(b == 0 && n == 1, "same label nearby merges");
        Check(e[0].firstSeenMs == 1000 && e[0].lastSeenMs == 5000 && e[0].sightings == 2, "merge refreshes the sighting");
        Check(e[0].x == 110.0f, "merge keeps the latest place");

        // Same label 30 m away: a second entry (another building of that kind).
        const int c = Observe(e, n, kMaxEntries, "supplydepot", true, 140.0f, 100.0f, 6000);
        Check(c == 1 && n == 2, "the same label far apart is a second entry");

        // Different label at the same place: separate entry.
        const int d = Observe(e, n, kMaxEntries, "wingman", false, 110.0f, 100.0f, 7000);
        Check(d == 2 && n == 3 && e[2].isStructure == 0, "a craft is remembered separately");

        // Empty label is ignored.
        Check(Observe(e, n, kMaxEntries, "", true, 1.0f, 1.0f, 8000) == -1 && n == 3, "no label: ignored");
    }

    void TestCapacityAndPrune()
    {
        Entry e[3];
        int n = 0;
        std::memset(e, 0, sizeof(e));
        Observe(e, n, 3, "wingman", false, 0.0f, 0.0f, 100);
        Observe(e, n, 3, "wingman", false, 500.0f, 0.0f, 200);
        Observe(e, n, 3, "wingman", false, 1000.0f, 0.0f, 300);
        Check(n == 3, "full ledger");
        // A 4th distinct sighting evicts the stalest (lastSeen 100).
        Observe(e, n, 3, "wingman", false, 1500.0f, 0.0f, 400);
        Check(n == 3, "capacity kept");
        Check(e[0].lastSeenMs == 400 && e[1].lastSeenMs == 200 && e[2].lastSeenMs == 300, "the stalest entry was replaced");

        // Prune: window 1000 ms at now = 2000 drops sightings older than 1000.
        Entry p[4];
        int pn = 0;
        std::memset(p, 0, sizeof(p));
        Observe(p, pn, 4, "wingman", false, 0.0f, 0.0f, 500);
        Observe(p, pn, 4, "wingman", false, 500.0f, 0.0f, 1500);
        Observe(p, pn, 4, "wingman", false, 900.0f, 0.0f, 2000);
        Check(Prune(p, pn, 2500, 1000) == 1 && pn == 2, "one entry aged out");
        Check(p[0].lastSeenMs == 1500 && p[1].lastSeenMs == 2000, "the rest stay in order");
        Check(Prune(p, pn, 2500, 1000) == 0, "nothing else to prune");
        Check(Prune(p, pn, 5000, 1000) == 2 && pn == 0, "all aged out");
        Entry none[1];
        int nn = 0;
        Check(Prune(none, nn, 1, 1) == 0, "empty ledger prunes nothing");
    }

    void TestQueries()
    {
        Entry e[8];
        int n = 0;
        std::memset(e, 0, sizeof(e));
        Observe(e, n, 8, "turret", true, 100.0f, 0.0f, 1000);
        Observe(e, n, 8, "wingman", false, 50.0f, 0.0f, 1000);
        Observe(e, n, 8, "factory", true, 900.0f, 0.0f, 1000);

        Check(Fresh(1000, 1999, 1000), "inside the fresh window");
        Check(Fresh(1000, 2000, 1000), "window edge is still fresh");
        Check(!Fresh(1000, 2001, 1000), "past the window is stale");
        Check(!Fresh(5000, 1000, 1000), "clock before the sample is stale");

        Check(CountFresh(e, n, 1500, 1000) == 3, "all fresh");
        Check(CountFresh(e, n, 2500, 1000) == 0, "none fresh later");
        Check(CountFresh(e, n, 1500, 1000, 1) == 2, "two structures");
        Check(CountFresh(e, n, 1500, 1000, 0) == 1, "one craft");

        // Nearest structure from (0,0): the turret at 100 m, not the wingman at 50 m.
        const int ns = NearestStructure(e, n, 0.0f, 0.0f, 1500, 1000, 500.0f);
        Check(ns == 0 && std::strcmp(e[ns].label, "turret") == 0, "nearest structure skips craft");
        Check(NearestStructure(e, n, 0.0f, 0.0f, 1500, 1000, 90.0f) == -1, "beyond max distance: none");
        Check(NearestStructure(e, n, 0.0f, 0.0f, 2500, 1000, 500.0f) == -1, "stale entries are not returned");
        const int any = Nearest(e, n, 0.0f, 0.0f, 1500, 1000, 500.0f);
        Check(any == 1 && std::strcmp(e[any].label, "wingman") == 0, "any-kind nearest is the craft");
        // From (800,0): the factory at 100 m is the nearest structure.
        const int far = NearestStructure(e, n, 800.0f, 0.0f, 1500, 1000, 500.0f);
        Check(far == 2 && std::strcmp(e[far].label, "factory") == 0, "nearest structure from the other side");

        const Point pts[3] = { { 0.0f, 0.0f }, { 300.0f, 0.0f }, { 0.0f, 300.0f } };
        float cx = 0.0f, cz = 0.0f;
        Check(Centroid(pts, 3, cx, cz) && cx == 100.0f && cz == 100.0f, "centroid of own points");
        Check(!Centroid(pts, 0, cx, cz), "no points: no centroid");
    }
}

int main()
{
    TestSight();
    TestObserve();
    TestCapacityAndPrune();
    TestQueries();
    return OpenShimTest::ExitCode();
}
