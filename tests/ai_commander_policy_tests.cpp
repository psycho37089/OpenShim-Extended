#include "ai_commander_policy.h"

#include <cmath>
#include <cstdio>
#include "test_check.h"

using OpenShimTest::Check;
using namespace BZROpenShim::AiCommander;

namespace
{
    bool Near(float a, float b)
    {
        return std::fabs(a - b) < 1e-4f;
    }

    // A quiet, well-running AI: economy at its want, no contacts, army filled.
    TeamState Healthy()
    {
        TeamState s;
        s.scrap = 400;
        s.pilots = 6;
        s.pilotsMax = 20;
        s.scavengers = 7;
        s.buildings = 6;
        s.turrets = 4;
        s.army = 12;
        s.scavengersWanted = 7;
        s.turretsWanted = 10;
        s.armyWanted = 12;
        s.contactsNearBase = 0;
        s.contactsAgeMs = 1 << 30;
        return s;
    }

    void TestProfiles()
    {
        const DifficultyProfile ve = ProfileFor(0);
        const DifficultyProfile m = ProfileFor(2);
        const DifficultyProfile vh = ProfileFor(4);
        CHECK(ve.offenseCap < m.offenseCap);
        CHECK(m.offenseCap < vh.offenseCap);
        CHECK(ve.threatMemoryMs < vh.threatMemoryMs);
        CHECK(ve.armyFillTarget <= m.armyFillTarget);
        CHECK(m.armyFillTarget <= vh.armyFillTarget);
        // An out-of-range difficulty must not lose capability (callers resolve
        // -1 to the game level before this is reached).
        CHECK(ProfileFor(99).offenseCap >= vh.offenseCap);
    }

    void TestHealthyStaysAtPlan()
    {
        const NeedFactors f = ComputeNeedFactors(Healthy(), ProfileFor(2));
        CHECK(Near(f.economy, 1.0f));
        CHECK(Near(f.defense, 1.0f));
        CHECK(Near(f.offense, 1.0f));
    }

    void TestMissingScavengersRaiseEconomy()
    {
        TeamState s = Healthy();
        s.scavengers = 2; // 5 of 7 missing
        const DifficultyProfile p = ProfileFor(2);
        const NeedFactors f = ComputeNeedFactors(s, p);
        CHECK(f.economy > 1.0f);
        CHECK(f.economy <= p.economyCap + 1e-4f);
        const float missing = 1.0f - 2.0f / 7.0f;
        CHECK(Near(f.economy, 1.0f + missing * (p.economyCap - 1.0f)));
    }

    void TestThreatRaisesDefense()
    {
        TeamState s = Healthy();
        s.contactsNearBase = 3;
        s.contactsAgeMs = 0;
        const DifficultyProfile p = ProfileFor(2);
        const NeedFactors f = ComputeNeedFactors(s, p);
        CHECK(Near(f.defense, p.defenseCap)); // freshest contact = full cap
        s.contactsAgeMs = p.threatMemoryMs / 2;
        const NeedFactors f2 = ComputeNeedFactors(s, p);
        CHECK(f2.defense > 1.0f && f2.defense < p.defenseCap);
        s.contactsAgeMs = p.threatMemoryMs + 1; // memory expired
        const NeedFactors f3 = ComputeNeedFactors(s, p);
        CHECK(Near(f3.defense, 1.0f));
    }

    void TestArmyInvestment()
    {
        TeamState s = Healthy();
        s.army = 2; // well below the fill target of 12
        const DifficultyProfile p = ProfileFor(2);
        const NeedFactors withScrap = ComputeNeedFactors(s, p);
        CHECK(withScrap.offense > 1.0f);
        CHECK(withScrap.offense <= p.offenseCap + 1e-4f);
        s.scrap = 0;
        const NeedFactors broke = ComputeNeedFactors(s, p);
        CHECK(Near(broke.offense, 1.0f));
        s.scrap = 400;
        s.army = 12; // filled
        const NeedFactors full = ComputeNeedFactors(s, p);
        CHECK(Near(full.offense, 1.0f));
    }

    void TestCapsHold()
    {
        TeamState s = Healthy();
        s.scavengers = 0;
        s.contactsNearBase = 9;
        s.contactsAgeMs = 0;
        s.army = 0;
        s.scrap = 900;
        for (int d = 0; d <= 4; ++d)
        {
            const DifficultyProfile p = ProfileFor(d);
            const NeedFactors f = ComputeNeedFactors(s, p);
            CHECK(f.economy <= p.economyCap + 1e-4f);
            CHECK(f.defense <= p.defenseCap + 1e-4f);
            CHECK(f.offense <= p.offenseCap + 1e-4f);
            CHECK(f.economy >= 1.0f && f.defense >= 1.0f && f.offense >= 1.0f);
        }
    }

    void TestHysteresis()
    {
        CHECK(Near(ApplyHysteresis(1.0f, 1.1f, 0.2f), 1.0f)); // inside band: held
        CHECK(Near(ApplyHysteresis(1.0f, 1.3f, 0.2f), 1.3f)); // outside: target
        CHECK(Near(ApplyHysteresis(1.5f, 1.35f, 0.2f), 1.5f)); // inside, downward
        CHECK(Near(ApplyHysteresis(1.5f, 1.1f, 0.2f), 1.1f)); // outside, downward
    }

    void TestObjectRoles()
    {
        // Census pins: every token must match stems the game actually ships
        // (ReduxAssets + the CR set, 2026-12-12 - 1,429 ODFs). The old list's
        // "hngr"/"splt" matched no shipped stem, so the AI's own hangar
        // (repair depot) and supply depot counted as army units live.
        CHECK(ClassifyName("svscav") == Role::Scavenger);
        CHECK(ClassifyName("svcnst") == Role::Constructor);
        CHECK(ClassifyName("svturr") == Role::Turret);
        CHECK(ClassifyName("sbtowe") == Role::Turret);   // gun tower
        CHECK(ClassifyName("abtowe02") == Role::Turret); // gun tower, build stage
        CHECK(ClassifyName("svmine") == Role::Mine);
        CHECK(ClassifyName("svrecy") == Role::Building);
        CHECK(ClassifyName("svmuf") == Role::Building);
        CHECK(ClassifyName("sbbarr") == Role::Building);
        CHECK(ClassifyName("svslf") == Role::Building);
        CHECK(ClassifyName("sbhang") == Role::Building); // repair depot
        CHECK(ClassifyName("sbhanga") == Role::Building);
        CHECK(ClassifyName("sbsupp") == Role::Building); // supply depot
        CHECK(ClassifyName("sbsilo") == Role::Building);
        CHECK(ClassifyName("sbspow") == Role::Building);
        CHECK(ClassifyName("sbcomm") == Role::Building);
        CHECK(ClassifyName("svtank") == Role::Army);
        CHECK(ClassifyName("svfigh") == Role::Army);
        // "hchang" is a groundblast effect: the hangar token is "bhang" so a
        // bare "hang" match cannot file effects as buildings.
        CHECK(ClassifyName("hchang") != Role::Building);
        // Static defense: turrets and gun towers are one family for the want
        // sums and the banking hold.
        CHECK(IsTurretFamilyName("svturr") && IsTurretFamilyName("sbtowe"));
        CHECK(!IsTurretFamilyName("sbhang") && !IsTurretFamilyName("svscav"));
    }

    void TestBanking()
    {
        const DifficultyProfile p = ProfileFor(2);
        {
            TeamState s = Healthy();
            s.scrap = 2;
            s.army = 3; // under the want, cannot afford the next unit
            const BankState b = ComputeBankState(s, p);
            CHECK(b.saving && !b.threatened);
        }
        {
            TeamState s = Healthy();
            s.scrap = kBankReserveScrap; // can afford: no banking
            s.army = 3;
            CHECK(!ComputeBankState(s, p).saving);
        }
        {
            TeamState s = Healthy(); // army already at its want: nothing to save for
            s.scrap = 2;
            CHECK(!ComputeBankState(s, p).saving);
        }
        {
            TeamState s = Healthy();
            s.scrap = 2;
            s.army = 3;
            s.contactsNearBase = 2; // under attack: defenses keep the trickle
            s.contactsAgeMs = 0;
            const BankState b = ComputeBankState(s, p);
            CHECK(b.threatened && !b.saving);
        }
    }

    void TestBankingComposesWants()
    {
        BankState bank;
        bank.saving = true;
        // Scavengers: closed to the floor, never below what is alive.
        CHECK(ComposeWantTarget(0, true, false, 7, 2, bank) == kEconomyScavFloor);
        CHECK(ComposeWantTarget(0, true, false, 7, 5, bank) == 5);
        CHECK(ComposeWantTarget(0, true, false, 2, 5, bank) == 2); // already under the floor
        // Turrets: held at the current count, never below one.
        CHECK(ComposeWantTarget(1, false, true, 25, 5, bank) == 5);
        CHECK(ComposeWantTarget(1, false, true, 25, 0, bank) == 1);
        // Everything else passes through - other economy rows, other defense
        // rows, the whole offense account.
        CHECK(ComposeWantTarget(0, false, false, 6, 1, bank) == 6);
        CHECK(ComposeWantTarget(1, false, false, 4, 1, bank) == 4);
        CHECK(ComposeWantTarget(2, false, false, 5, 0, bank) == 5);
        // Not saving: passthrough everywhere.
        BankState off;
        CHECK(ComposeWantTarget(0, true, false, 7, 2, off) == 7);
        CHECK(ComposeWantTarget(1, false, true, 25, 5, off) == 25);
    }
}

int main()
{
    TestProfiles();
    TestHealthyStaysAtPlan();
    TestMissingScavengersRaiseEconomy();
    TestThreatRaisesDefense();
    TestArmyInvestment();
    TestCapsHold();
    TestHysteresis();
    TestObjectRoles();
    TestBanking();
    TestBankingComposesWants();
    if (OpenShimTest::FailureCount() != 0)
    {
        std::fprintf(stderr, "ai_commander_policy_tests: %d check(s) failed\n", OpenShimTest::FailureCount());
        return 1;
    }
    std::printf("ai_commander_policy_tests: all checks passed\n");
    return 0;
}
