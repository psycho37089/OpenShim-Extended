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

    void TestIncomeEmergencyPrioritizesScavengers()
    {
        // Very Hard, raided and broke with the scavenger fleet dead: the
        // amplified turret/army wants must collapse so the trickle rebuilds
        // income first (live 2026-12-21 evidence).
        TeamState s = Healthy();
        const DifficultyProfile p = ProfileFor(4);
        s.scavengers = 0;           // scavengersWanted = 7
        s.scrap = 12;               // broke: under the 40 floor
        s.contactsNearBase = 4;     // under attack
        s.contactsAgeMs = 0;
        s.army = 0;
        s.buildingsLostRecent = 2;  // fresh losses would otherwise hold defense up
        const NeedFactors f = ComputeNeedFactors(s, p);
        CHECK(f.economy > 1.4f);            // income at its cap
        CHECK(Near(f.defense, 1.0f));       // turret wants back to plan
        CHECK(Near(f.offense, 1.0f));       // army wants back to plan
        // Half the fleet recovered, or a healthy bank, releases the amps.
        s.scavengers = 4;           // 4 >= 7*0.5
        const NeedFactors recovered = ComputeNeedFactors(s, p);
        CHECK(recovered.defense > 1.0f);
        s.scavengers = 0;
        s.scrap = 400;
        const NeedFactors rich = ComputeNeedFactors(s, p);
        CHECK(rich.defense > 1.0f && rich.offense > 1.0f);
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

    void TestLossResponse()
    {
        // Floors, not caps: with nothing else happening, a recent loss
        // lifts the matching factor to its floor and no further.
        const DifficultyProfile p = ProfileFor(2);
        {
            TeamState s = Healthy();
            const NeedFactors f = ComputeLossFloors(s, p);
            CHECK(Near(f.defense, 1.0f) && Near(f.offense, 1.0f));
        }
        {
            TeamState s = Healthy();
            s.buildingsLostRecent = 1; // a turret died in the last 60 s
            const NeedFactors f = ComputeNeedFactors(s, p);
            CHECK(Near(f.defense, 1.0f + 0.5f * (p.defenseCap - 1.0f)));
            CHECK(Near(f.offense, 1.0f)); // no cross-talk
        }
        {
            TeamState s = Healthy();
            s.unitsLostRecent = 2; // combat losses, scrap to replace them
            const NeedFactors f = ComputeNeedFactors(s, p);
            CHECK(Near(f.offense, 1.0f + 0.25f * (p.offenseCap - 1.0f)));
            s.scrap = 0; // broke: nothing to replace them with
            const NeedFactors broke = ComputeNeedFactors(s, p);
            CHECK(Near(broke.offense, 1.0f));
        }
        // The floors never exceed the profile caps, at any difficulty.
        for (int d = 0; d <= 4; ++d)
        {
            const DifficultyProfile pd = ProfileFor(d);
            TeamState s = Healthy();
            s.buildingsLostRecent = 9;
            s.unitsLostRecent = 9;
            const NeedFactors f = ComputeNeedFactors(s, pd);
            CHECK(f.defense <= pd.defenseCap + 1e-4f);
            CHECK(f.offense <= pd.offenseCap + 1e-4f);
        }
        // Band invariant (collector kHysteresisBand): every floor lift must
        // clear the dead band or a fresh loss would be swallowed by
        // hysteresis and never move the applied factor. The smallest is
        // Very Easy: defense 0.5*0.25 = 0.125, offense 0.25*0.5 = 0.125.
        for (int d = 0; d <= 4; ++d)
        {
            const DifficultyProfile pd = ProfileFor(d);
            const float dLift = 0.5f * (pd.defenseCap - 1.0f);
            const float oLift = 0.25f * (pd.offenseCap - 1.0f);
            CHECK(dLift > kHysteresisBand);
            CHECK(oLift > kHysteresisBand);
            // And the lift moves through the band in one hop.
            CHECK(Near(ApplyHysteresis(1.0f, 1.0f + dLift, kHysteresisBand), 1.0f + dLift));
            CHECK(Near(ApplyHysteresis(1.0f, 1.0f + oLift, kHysteresisBand), 1.0f + oLift));
            // And decays back in one hop once the memory expires.
            CHECK(Near(ApplyHysteresis(1.0f + dLift, 1.0f, kHysteresisBand), 1.0f));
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
        // Resupply pods and dispensers are not army: a pod expiring between
        // scans used to read as a combat loss (and they inflated the army
        // figure before). Tokens "prepa"/"ammo" cover every pod stem in the
        // base set and the CR set (census 2026-12-13).
        CHECK(ClassifyName("spammo") == Role::Consumable);
        CHECK(ClassifyName("sprepa") == Role::Consumable);
        CHECK(ClassifyName("sspammo") == Role::Consumable); // CR set
        CHECK(ClassifyName("ssprepa") == Role::Consumable);
        CHECK(ClassifyName("napammo") == Role::Consumable);
        CHECK(ClassifyName("apsammo") == Role::Consumable);
        CHECK(ClassifyName("gammo") == Role::Consumable);   // dispenser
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
        {
            TeamState s = Healthy();
            s.scrap = 2;
            s.army = 3;
            s.buildingsLostRecent = 1; // just lost a structure: not calm either
            const BankState b = ComputeBankState(s, p);
            CHECK(b.threatened && !b.saving);
        }
        {
            TeamState s = Healthy();
            s.scrap = 2;
            s.army = 3;
            s.unitsLostRecent = 3; // field losses alone do not threaten the base
            const BankState b = ComputeBankState(s, p);
            CHECK(!b.threatened && b.saving);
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
    void TestExpansion()
    {
        // Producer-class name test: factories (*muf), armories (*slf).
        CHECK(ProducerClassOfName("svmuf") == 1);
        CHECK(ProducerClassOfName("avmuf") == 1);
        CHECK(ProducerClassOfName("svslf") == 2);
        CHECK(ProducerClassOfName("svrecy") == 0);
        CHECK(ProducerClassOfName("svscav") == 0);

        // 60% surplus rule (1.1.0.192, user): rich at 60% of the scrap cap.
        CHECK(!RichForBuild(0, 100));
        CHECK(!RichForBuild(59, 100));
        CHECK(RichForBuild(60, 100));
        CHECK(RichForBuild(150, 100));
        CHECK(RichForBuild(120, 200));
        CHECK(!RichForBuild(119, 200));
        CHECK(SurplusScrap(150, 100) == 90);
        CHECK(SurplusScrap(60, 100) == 0);
        CHECK(SurplusScrap(59, 100) == 0);
        CHECK(SurplusScrap(55, 55) == 22);         // cap 55: 60% keep 33
        CHECK(SurplusScrap(0, 100) == 0);
        CHECK(RichForBuild(30, 0));                // no cap known: fixed reserve applies
        CHECK(!RichForBuild(29, 0));

        // No expansion while not calm, in an emergency, without surplus or without a free geyser.
        CHECK(ExpansionProducerWant(1, 1, 4, 5, false, 400, 100, false) == 1);
        CHECK(ExpansionProducerWant(1, 1, 4, 5, true, 400, 100, true) == 1);
        CHECK(ExpansionProducerWant(1, 1, 4, 5, true, 59, 100, false) == 1);     // 59%: below the surplus line
        CHECK(ExpansionProducerWant(1, 1, 4, 0, true, 400, 100, false) == 1);

        // Calm + surplus (60% of cap) + free geysers: the want rises with the free geysers, capped.
        CHECK(ExpansionProducerWant(1, 1, 4, 2, true, 400, 100, false) == 3);
        CHECK(ExpansionProducerWant(1, 1, 4, 5, true, 400, 100, false) == 4);   // cap holds
        CHECK(ExpansionProducerWant(1, 4, 4, 2, true, 400, 100, false) == 4);   // at cap, never below plan
        // Never below the plan target.
        CHECK(ExpansionProducerWant(2, 0, 4, 1, true, 400, 100, false) == 2);
        // Rebuild after a loss: the destroyed producer counts back (3 of a cap of 4 -> wants 4).
        CHECK(ExpansionProducerWant(1, 3, 4, 1, true, 400, 100, false) == 4);
        // The 60% line counts (>=): cap 200 opens at 120.
        CHECK(ExpansionProducerWant(1, 1, 4, 1, true, 120, 200, false) == 2);
        CHECK(ExpansionProducerWant(1, 1, 4, 1, true, 119, 200, false) == 1);
        CHECK(ExpansionProducerWant(1, 1, 4, 1, true, 32, 55, false) == 1);   // 58%
        CHECK(ExpansionProducerWant(1, 1, 4, 1, true, 33, 55, false) == 2);   // 60% exactly
        // Unknown cap (0): the old fixed surplus still applies.
        CHECK(ExpansionProducerWant(1, 1, 4, 1, true, kExpansionSurplusScrap, 0, false) == 2);
        CHECK(ExpansionProducerWant(1, 1, 4, 1, true, kExpansionSurplusScrap - 1, 0, false) == 1);

        // Silos (2026-12-24): only while scrap keeps hitting the cap, calm, no
        // emergency: one more per scan, capped at 6.
        CHECK(ExpansionSiloWant(1, 1, false, true, false) == 1);    // no ceiling hit -> plan
        CHECK(ExpansionSiloWant(1, 1, true, false, false) == 1);    // not calm
        CHECK(ExpansionSiloWant(1, 1, true, true, true) == 1);      // income emergency
        CHECK(ExpansionSiloWant(1, 1, true, true, false) == 2);
        CHECK(ExpansionSiloWant(1, kExpansionMaxSilos, true, true, false) == kExpansionMaxSilos);
        CHECK(ExpansionSiloWant(1, 0, true, true, false) == 1);
        CHECK(ExpansionSiloWant(2, 0, true, true, false) == 2);     // never below plan
        CHECK(kExpansionMaxSilos == 6);
        // Armories stop at 2 (user ask 2026-12-24); factories keep growing.
        CHECK(kExpansionMaxArmories == 2);
        CHECK(kExpansionMaxFactories == 6);

        // Barracks (2026-12-24): only while pilots keep hitting the pilot cap.
        CHECK(ExpansionBarracksWant(1, 1, false, true, false) == 1);
        CHECK(ExpansionBarracksWant(1, 1, true, false, false) == 1);
        CHECK(ExpansionBarracksWant(1, 1, true, true, true) == 1);
        CHECK(ExpansionBarracksWant(1, 1, true, true, false) == 2);
        CHECK(ExpansionBarracksWant(1, kExpansionMaxBarracks, true, true, false) == kExpansionMaxBarracks);
        CHECK(kExpansionMaxBarracks == 6);

        // Time growth (user ask 2026-12-24): +1.0x per 30 min, capped 2.0x.
        CHECK(TimeGrowthFactor(0) == 1.0f);
        CHECK(TimeGrowthFactor(15) == 1.5f);
        CHECK(TimeGrowthFactor(30) == 2.0f);
        CHECK(TimeGrowthFactor(600) == 2.0f);
    }
}

int main()
{
    TestProfiles();
    TestHealthyStaysAtPlan();
    TestMissingScavengersRaiseEconomy();
    TestThreatRaisesDefense();
    TestArmyInvestment();
    TestIncomeEmergencyPrioritizesScavengers();
    TestCapsHold();
    TestLossResponse();
    TestHysteresis();
    TestObjectRoles();
    TestBanking();
    TestBankingComposesWants();
    TestExpansion();
    if (OpenShimTest::FailureCount() != 0)
    {
        std::fprintf(stderr, "ai_commander_policy_tests: %d check(s) failed\n", OpenShimTest::FailureCount());
        return 1;
    }
    std::printf("ai_commander_policy_tests: all checks passed\n");
    return 0;
}
