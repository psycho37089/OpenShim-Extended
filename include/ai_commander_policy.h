// ai_commander_policy.h
// BZR Open Shim - AI commander: pure decision functions.
//
// No engine calls, no globals: every input is a plain struct so the tests can
// pin the logic (tests/ai_commander_policy_tests.cpp) and the live collector
// stays a thin adapter. Numbers here are feature tuning values, bounded and
// documented - the design's "scores are data" rule (Docs/AI_INSTANT_ACTION_V2_DESIGN.md
// section 4.3) moves them into tunable tables as the commander matures; until
// then they live here with their rationale.
//
// See Docs/AI_COMMANDER_M1_SPIKE.md for how the factors reach the plan: the
// plan-wants service in ai_plan_scale scales every want by
// clamp(original * user_scale * account_factor, 0, cap).
#pragma once

#include <cstdint>
#include <cstring>

namespace BZROpenShim
{
    namespace AiCommander
    {
        // ---- State the collector feeds in -------------------------------------
        // Everything below was actually observed by our side (fair-scouting
        // rule, design 4.6): contacts only enter the model when an own object
        // could have seen them - see the collector's kContactRadius note.
        struct TeamState
        {
            int scrap = 0;
            int pilots = 0;
            int pilotsMax = 0;

            // Own objects by role (from the live object scan).
            int scavengers = 0;
            int buildings = 0;       // non-turret buildings, all kinds
            int turrets = 0;
            int army = 0;            // combat units (craft whose class is a war machine)

            // Plan wants (level 0 economy / level 1 defense / level 2 offense),
            // as the plan currently asks after every other writer has run.
            int scavengersWanted = 0;
            int turretsWanted = 0;
            int armyWanted = 0;

            // Expansion inputs (live ask 2026-12-23, widened 2026-12-24): own
            // producer buildings (factory = ODF stem with "muf", armory = stem
            // with "slf") and ALL free geysers on the map, filled by the
            // collector's geyser census (a geyser counts free while no team's
            // recycler, factory or armory stands within kGeyserClaimCm of it).
            // Map-wide on purpose: with [Gameplay] ScrapRegen a producer on a
            // geyser trickles scrap, so every open geyser is income ("it should
            // see any open geysers and think that's a source of scrap").
            int factories = 0;
            int armories = 0;
            int silos = 0;
            int barracks = 0;
            int freeGeysers = 0;

            // Economy ceilings (2026-12-24): the team's scrap cap (Team+0x170
            // maxScrap) and the pilot cap (Team+0x178 maxPilot = 10 + 5 per
            // barracks). scrapAtCeiling / pilotsAtCeiling are true after
            // kCeilingScans consecutive scans at the cap ("keeps hitting it") -
            // the silo and barracks expansion wants read them.
            int scrapMax = 0;
            int scrapAtCeiling = 0;
            int pilotsAtCeiling = 0;

            // Contacts at the BASE in the recent window (see collector): enemies
            // within kContactRadius of an own building or turret. Enemies meeting
            // the army away from home do not count (2026-12-24: the whole-match
            // thr=1 watch that kept the calm-gated expansion off).
            int contactsNearBase = 0;
            int contactsAgeMs = 1 << 30;  // since the newest such contact; huge = none ever

            // Recent losses, fed by the collector from count drops between
            // scans: unitsLostRecent counts combat units (army) lost,
            // buildingsLostRecent counts buildings + turrets lost. Both are
            // kept for 60 s after the last loss (kLossMemoryMs in the
            // collector), so they read as "what we just lost in this raid".
            int unitsLostRecent = 0;
            int buildingsLostRecent = 0;
        };

        // ---- Own-object census (role buckets) ----------------------------------
        // The arena scan buckets every own object by its ODF stem. Tokens are
        // substrings the shipped stems actually contain (census 2026-12-12 of
        // ReduxAssets + the CR set, 1,429 ODFs; pinned by
        // tests/ai_commander_policy_tests.cpp). The previous list ("hngr",
        // "splt") matched no shipped stem, so the AI's own hangars (sbhang,
        // classLabel "repairdepot"), supply depots (sbsupp) and gun towers
        // (sbtowe, classLabel "turret") all counted as Army live, inflating
        // the army figure the offense lever and banking read. Campaign-only
        // exotics (cr16hng, cr16tow, avland, cblasr) stay Army until the M2
        // class-flag test.
        enum class Role
        {
            Scavenger,
            Constructor,
            Building,
            Turret,      // static defense: turrets (svturr) and gun towers (sbtowe)
            Mine,        // minelayers/mines: never counted as army (see collector)
            Consumable,  // resupply pods/dispensers: never counted (see below)
            Army,
        };

        // Turrets (svturr/avturr...) and gun towers (sbtowe/abtowe..., classLabel
        // "turret") are one static-defense family: both count as defense and
        // both are held by banking.
        inline bool IsTurretFamilyName(const char* name)
        {
            return std::strstr(name, "turr") != nullptr || std::strstr(name, "towe") != nullptr;
        }

        inline Role ClassifyName(const char* name)
        {
            if (std::strstr(name, "scav")) return Role::Scavenger;
            if (std::strstr(name, "cnst")) return Role::Constructor;
            if (IsTurretFamilyName(name)) return Role::Turret;
            if (std::strstr(name, "mine")) return Role::Mine;
            // Resupply pods and dispensers (prepa/pammo/ammo: aprepa, apammo,
            // spammo, sspammo, naprepa, gammo...): brief-lived team objects
            // that must not count as army. Without this a pod expiring between
            // scans registers as a combat loss, and the loss levers keep the
            // offense wants raised on nothing. Census 2026-12-13: "prepa"
            // and "ammo" match only these stems (668 base names + the CR set).
            if (std::strstr(name, "prepa") || std::strstr(name, "ammo")) return Role::Consumable;
            if (std::strstr(name, "recy") || std::strstr(name, "muf") ||
                std::strstr(name, "barr") || std::strstr(name, "slf") ||
                std::strstr(name, "bhang") || std::strstr(name, "silo") ||
                std::strstr(name, "supp") || std::strstr(name, "mbld") ||
                std::strstr(name, "pow") || std::strstr(name, "comm") ||
                std::strstr(name, "com2") || std::strstr(name, "com7") ||
                std::strstr(name, "hqcp") || std::strstr(name, "shld"))
                return Role::Building;
            return Role::Army;
        }

        // ---- Difficulty profile (design section 5; data, not code) -----------
        // Values are the design table's cells for the knobs the commander reads
        // today. -1 fields = "same as Medium" (not yet used by the commander).
        struct DifficultyProfile
        {
            // How far need factors may push wants above their plan value.
            float offenseCap = 2.5f;
            float defenseCap = 1.5f;
            float economyCap = 1.25f;
            // The reaction band: threats younger than this raise defense.
            int threatMemoryMs = 30000;
            // Army appetite: offense factor rises while the army is below this
            // fraction of the army want.
            float armyFillTarget = 0.7f;
        };

        inline DifficultyProfile ProfileFor(int difficulty)
        {
            // 0 Very Easy .. 4 Very Hard (-1 callers resolve to the game level
            // before calling; Medium is the shipped default).
            DifficultyProfile p;
            switch (difficulty)
            {
            case 0: p.offenseCap = 1.5f; p.defenseCap = 1.25f; p.economyCap = 1.1f;  p.threatMemoryMs = 15000; p.armyFillTarget = 0.5f;  break;
            case 1: p.offenseCap = 2.0f; p.defenseCap = 1.35f; p.economyCap = 1.15f; p.threatMemoryMs = 20000; p.armyFillTarget = 0.6f;  break;
            case 2: break; // Medium: the defaults above
            case 3: p.offenseCap = 3.0f; p.defenseCap = 1.75f; p.economyCap = 1.35f; p.threatMemoryMs = 45000; p.armyFillTarget = 0.8f;  break;
            default: p.offenseCap = 3.5f; p.defenseCap = 2.0f; p.economyCap = 1.5f;  p.threatMemoryMs = 60000; p.armyFillTarget = 0.9f; break;
            }
            return p;
        }

        // ---- Need factors -----------------------------------------------------
        struct NeedFactors
        {
            float economy = 1.0f;
            float defense = 1.0f;
            float offense = 1.0f;
        };

        // Loss response floors (design 4.3 "loss component"): what was just
        // lost keeps a replacement appetite alive even after the contacts that
        // did it age out. Buildings/turrets destroyed recently keep the
        // defense wants up while the line is rebuilt; combat losses keep the
        // army replacement appetite up while there is scrap. Floors, not caps:
        // 1.0 (inactive) unless losses are in memory. The smallest lift
        // (0.125 at Very Easy) clears the collector's 0.10 hysteresis band,
        // pinned by the tests, so a fresh loss always shows and the floor
        // decays back to plan when the loss memory (60 s) expires.
        inline NeedFactors ComputeLossFloors(const TeamState& s, const DifficultyProfile& p)
        {
            NeedFactors floors;
            if (s.buildingsLostRecent > 0)
                floors.defense = 1.0f + 0.5f * (p.defenseCap - 1.0f);
            if (s.unitsLostRecent > 0 && s.scrap > 0)
                floors.offense = 1.0f + 0.25f * (p.offenseCap - 1.0f);
            return floors;
        }

        // Income emergency (2026-12-22; live Very Hard evidence: a raided AI
        // burned its whole trickle on plan-amplified turret wants - turr
        // 9/35, army 0/15 - while its scavengers sat at 0-3/10 and its
        // income died; the player out-grew it 249->336 objects vs 36->15).
        // While the income engine itself is broken - scavengers under half
        // the plan want and less scrap than a fighting reserve - the
        // amplified defense/offense wants collapse to plan values so every
        // drip can serve scavenger replacements. Turrets do not save a base
        // whose income is dead. Recovery releases the amplification on the
        // next scan once half the scavengers are back or scrap is healthy.
        // Both values are ESTIMATES - no stock countervalue exists.
        inline constexpr float kEmergencyScavFrac = 0.5f;
        inline constexpr int kEmergencyScrapFloor = 40;
        inline bool EconomyEmergency(const TeamState& s)
        {
            return s.scavengersWanted > 0 &&
                   static_cast<float>(s.scavengers) <
                       static_cast<float>(s.scavengersWanted) * kEmergencyScavFrac &&
                   s.scrap < kEmergencyScrapFloor;
        }

        // The M1 levers, in order of certainty:
        //  - scavengers below the plan's economy want while scrap is low: the
        //    economy is below its own plan - push economy up to replace losses
        //    (never above economyCap; the plan already wants what it wants).
        //  - a fresh contact near the base: raise defense toward defenseCap.
        //  - army below the target fill of its want while scrap is healthy:
        //    raise offense toward offenseCap (this is the "send units" lever:
        //    the same wants the engine already builds from, now defended with
        //    the scrap the fixed scaler freed).
        // Hysteresis is the caller's job (hold the previous factor until the
        // state crosses a band) so the factors do not flap every cycle.
        inline NeedFactors ComputeNeedFactors(const TeamState& s, const DifficultyProfile& p)
        {
            NeedFactors f;

            // Economy: only when scavengers are actually missing (losses), not
            // to grow beyond the plan.
            if (s.scavengersWanted > 0 && s.scavengers < s.scavengersWanted)
            {
                const float missing = 1.0f - static_cast<float>(s.scavengers) / static_cast<float>(s.scavengersWanted);
                f.economy = 1.0f + missing * (p.economyCap - 1.0f);
            }

            // Defense: threats pull turrets/fighters up.
            if (s.contactsNearBase > 0 && s.contactsAgeMs <= p.threatMemoryMs)
            {
                const float closeness = 1.0f - static_cast<float>(s.contactsAgeMs) / static_cast<float>(p.threatMemoryMs);
                f.defense = 1.0f + closeness * (p.defenseCap - 1.0f);
            }

            // Offense: invest in the army while it is under-filled, if there is
            // scrap to spend (a poor AI saving every coin is not "using its
            // resources"; a broke one cannot build).
            if (s.armyWanted > 0 && s.scrap > 0)
            {
                const float fill = static_cast<float>(s.army) / static_cast<float>(s.armyWanted);
                if (fill < p.armyFillTarget)
                {
                    const float deficit = 1.0f - fill / p.armyFillTarget;
                    f.offense = 1.0f + deficit * (p.offenseCap - 1.0f);
                }
            }

            // Loss response (design 4.3 "loss component"): the floors are
            // part of the computed target (see ComputeLossFloors), applied
            // before hysteresis - every floor lift clears the 0.10 band (the
            // smallest is 0.125), so a fresh loss moves the applied factor
            // right away and the decay back happens when the 60 s memory
            // expires.
            const NeedFactors lossFloors = ComputeLossFloors(s, p);
            if (f.defense < lossFloors.defense)
                f.defense = lossFloors.defense;
            if (f.offense < lossFloors.offense)
                f.offense = lossFloors.offense;

            // Income emergency: collapse the amplified (and loss-floored)
            // defense/offense wants to plan values while the economy itself
            // is broken (see EconomyEmergency). Hysteresis smooths the
            // entry/exit like any other factor move.
            if (EconomyEmergency(s))
            {
                f.defense = 1.0f;
                f.offense = 1.0f;
            }

            return f;
        }

        // ---- Banking: save for the next unit (user, live match 2026-12-12) ----
        // On a trickle income the AI used to spray every drip on the cheapest
        // want (scavenger replacements at 4 scrap each ate the whole programme
        // while the army never accumulated). The user's ask: the AI must wait
        // for scrap to regen and save for what it needs. Reserve values come
        // from the shipped ODFs' scrapCost (base/svtank.odf = 8,
        // base/svltnk.odf = 6, base/svturr.odf = 6, base/svscav.odf = 4), so
        // the reserve covers the dearest common line unit.
        constexpr int kBankReserveScrap = 8; // svtank scrapCost = 8 (shipped ODF)
        constexpr int kEconomyScavFloor = 3; // keep a working income while saving

        struct BankState
        {
            bool saving = false;     // banking toward an affordable army unit
            bool threatened = false; // recent contacts near the base
        };

        inline BankState ComputeBankState(const TeamState& s, const DifficultyProfile& p)
        {
            BankState b;
            // Threatened = contacts near the base recently OR structures lost
            // recently: a fresh hit is not calm. Banking waits until the loss
            // memory runs out (60 s after the last loss), so the trickle goes
            // to the rebuild first - contacts alone expire too fast to cover
            // the rebuild window.
            b.threatened = (s.contactsNearBase > 0 && s.contactsAgeMs <= p.threatMemoryMs) ||
                           s.buildingsLostRecent > 0;
            // Bank while the army is under its want and the next unit is
            // unaffordable. Not while threatened: the defense wants keep the
            // trickle then (gun towers now; the army when the base is calm).
            if (!b.threatened && s.armyWanted > 0 && s.army < s.armyWanted && s.scrap < kBankReserveScrap)
                b.saving = true;
            return b;
        }

        // Compose one want's final amount: base = orig * scale * factor (the
        // caller computes it). Banking closes the discretionary wants so the
        // trickle accumulates; the scavenger floor and a minimum of one
        // turret keep the economy and the defense alive.
        inline int ComposeWantTarget(int level, bool isScavenger, bool isTurret, int baseTarget, int currentCount,
                                     const BankState& bank)
        {
            int target = baseTarget < 1 ? 1 : baseTarget;
            if (!bank.saving)
                return target;
            if (level == 0 && isScavenger)
            {
                int floor = currentCount > kEconomyScavFloor ? currentCount : kEconomyScavFloor;
                if (target > floor)
                    target = floor;
            }
            else if (level == 1 && isTurret)
            {
                const int held = currentCount < 1 ? 1 : currentCount;
                if (target > held)
                    target = held;
            }
            return target;
        }

        // ---- Expansion: spend the surplus on producers near free geysers ----
        // Live ask (user, 2026-12-23): the enemy ran one factory and one armory
        // (the skirmish plans ask for exactly one of each; amounts of 1 are
        // unique items and the plan scaler leaves them alone) while the map
        // carried 24 geysers and the economy wants were already met. While the
        // base is calm, the economy is not in an emergency and scrap has piled
        // past the reserve, the commander raises the plan's PRODUCER wants
        // (factory "muf", armory "slf") toward one more per free geyser on the
        // map, up to a cap - the engine builds from the same wants.
        // Values are ESTIMATES (tuning knobs); reference costs from the shipped
        // ODFs: factory scrapCost 10 (svmuf.odf), armory 6 (svslf.odf).
        // 30, not 100 (2026-12-24): the live watch held scrap at 7-10 with the base wanting; a 100 reserve never opened. 30 buys 3+ producers (factory 10, armory 6, silo 4) and the income-emergency check still holds expansion off when poor.
        // 30, not 100 (2026-12-24): the live watch held scrap at 7-10 with the
        // base wanting; a 100 reserve never opened. 30 buys 3+ producers
        // (factory 10, armory 6, silo 4) and the income-emergency check still
        // holds expansion off when poor.
        inline constexpr int kExpansionSurplusScrap = 30;
        // 1.1.0.192 (user: "make the AI consider surplus 60% to build"): a team
        // is RICH once its scrap has reached 60% of its scrap cap. The cap
        // counts every silo of the team (and, with sharing, the summed shared
        // cap), so the rule grows with the economy instead of a fixed number.
        // SurplusScrap is the part of the scrap above that 60% line.
        inline constexpr int kSurplusBuildPct = 60;
        inline int SurplusScrap(int scrap, int scrapMax)
        {
            if (scrap <= 0)
                return 0;
            const int keep = scrapMax > 0 ? (scrapMax * kSurplusBuildPct) / 100 : 0;
            return scrap > keep ? scrap - keep : 0;
        }
        inline bool RichForBuild(int scrap, int scrapMax)
        {
            if (scrapMax > 0)
                return static_cast<long long>(scrap) * 100 >= static_cast<long long>(scrapMax) * kSurplusBuildPct;
            return scrap >= kExpansionSurplusScrap;
        }
        // Growth rules (user ask 2026-12-24): factories are the priority growth
        // (one per free geyser, up to 6); armories stop at 2; silos come only
        // when scrap keeps hitting the scrap cap (up to 6); barracks only when
        // pilots keep hitting the pilot cap (up to 6).
        inline constexpr int kExpansionMaxFactories = 6;
        inline constexpr int kExpansionMaxArmories = 2;
        inline constexpr int kExpansionMaxSilos = 6;
        inline constexpr int kExpansionMaxBarracks = 6;
        inline constexpr int kCeilingScans = 2;                   // consecutive scans at a cap = "keeps hitting"
        // 1.1.0.163: metres, the ScrapRegen default (60 m). Was 6000.0f, which
        // the metre-space squared compare read as 6 km: every geyser on any
        // map counted as claimed and freeGeysers stayed 0 (no geyser-driven
        // expansion).
        inline constexpr float kGeyserClaimCm = 60.0f;            // "in use" radius, the ScrapRegen default (60 m)

        // Time growth (user ask 2026-12-24 "the longer the player waits the AI
        // needs to get stronger"): every plan want is scaled by this factor as
        // the match runs. ESTIMATES (tuning): +1.0x per 30 minutes, capped 2.0x.
        inline constexpr float kTimeGrowthPerMin = 1.0f / 30.0f;
        inline constexpr float kTimeGrowthMax = 2.0f;
        inline float TimeGrowthFactor(int elapsedMinutes)
        {
            if (elapsedMinutes <= 0)
                return 1.0f;
            const float g = 1.0f + kTimeGrowthPerMin * static_cast<float>(elapsedMinutes);
            return g > kTimeGrowthMax ? kTimeGrowthMax : g;
        }

        // 1 = factory, 2 = armory, 0 = neither (ODF stems: *muf / *slf).
        inline int ProducerClassOfName(const char* name)
        {
            if (!name)
                return 0;
            if (std::strstr(name, "muf"))
                return 1;
            if (std::strstr(name, "slf"))
                return 2;
            return 0;
        }

        // The wanted count for one producer class: the plan target or the
        // expansion level, whichever is higher. Expansion is only bought while
        // calm, outside an income emergency, with scrap past the reserve, and
        // never past the cap or the free geysers that can host it.
        inline int ExpansionProducerWant(int planTarget, int owned, int cap, int freeGeysers, bool calm, int scrap,
                                         int scrapMax, bool emergency)
        {
            if (!calm || emergency || !RichForBuild(scrap, scrapMax) || freeGeysers <= 0)
                return planTarget;
            int desired = owned + freeGeysers;
            if (desired > cap)
                desired = cap;
            if (desired < planTarget)
                desired = planTarget;
            return desired;
        }

        // Silos (2026-12-24): only while scrap keeps hitting the scrap cap
        // (scrapAtCeiling from the collector), calm, no income emergency: one
        // more scrap silo (scrapHold 20, scrapCost 4 per sbsilo.odf) up to 6.
        // A silo raises the cap, so a full bank repeats the want until the cap
        // stops being hit.
        inline int ExpansionSiloWant(int planTarget, int owned, bool scrapAtCeiling, bool calm, bool emergency)
        {
            if (!calm || emergency || !scrapAtCeiling)
                return planTarget;
            int desired = owned + 1;
            if (desired > kExpansionMaxSilos)
                desired = kExpansionMaxSilos;
            if (desired < planTarget)
                desired = planTarget;
            return desired;
        }

        // Barracks (2026-12-24): only while pilots keep hitting the pilot cap
        // (pilotsAtCeiling), calm, no income emergency: one more barracks
        // (sbbarr; maxPilot = 10 + 5 per barracks) up to 6.
        inline int ExpansionBarracksWant(int planTarget, int owned, bool pilotsAtCeiling, bool calm, bool emergency)
        {
            if (!calm || emergency || !pilotsAtCeiling)
                return planTarget;
            int desired = owned + 1;
            if (desired > kExpansionMaxBarracks)
                desired = kExpansionMaxBarracks;
            if (desired < planTarget)
                desired = planTarget;
            return desired;
        }

        // Hysteresis band for the applied need factors (the collector stores
        // the applied value and only moves it when the target leaves this
        // dead band around it - keeps the commander from rewriting wants every
        // cycle on noise). 0.10, not higher: every loss floor lift (the
        // smallest is 0.125 at Very Easy) must clear it, so a fresh loss
        // always shows and the factor decays back when the loss memory
        // expires. Pinned by tests/ai_commander_policy_tests.cpp.
        constexpr float kHysteresisBand = 0.10f;

        // Hysteresis helper: the caller stores the applied factor and only
        // moves it when the new target leaves a dead band around it. Keeps the
        // commander from rewriting wants every cycle on noise.
        inline float ApplyHysteresis(float applied, float target, float band)
        {
            if (target > applied + band || target < applied - band)
                return target;
            return applied;
        }
    }
}
