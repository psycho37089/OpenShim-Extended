# Instant Action AI v2 — design (draft for review)

Status: **draft for user review**, 2026-12-12. Queue item 25 (`Docs/FEATURE_WORK_QUEUE.md`).
Grounding sources: the 41-plan census (`A:\battlezone-98-redux\reference\ai-survey\`),
`reverse_engineering/notes/skirmish_phase0_re_20261207.md`, `Docs/AI_PLAN_SCALE.md`,
`references/ai-build-stall.md`, and the native-skirmish rows in `Docs/ACTIVE_PATCHES.md`.

---

## 0. Requirements (user, 2026-12-12 — binding)

> "how smart can we make the AI? in easy they only built 1 structure because we made it. we
> need to make the ai make its own choices and have it build and send out units. like a player
> would. but is it possible to scale it based on difficulty"

> "make sure the AI uses its resources if player has an edge the AI should use those same
> benefits. and i want the AI to always be different depending on what the player does. and i
> want it to build buildings turrets based on its needs."

Decoded into design constraints:

1. **Player-like agency.** The AI decides for itself: what to build, when, and where; it sends
   units out; it does not wait to be fed by us. (The current "one structure" outcome is our
   provisioning starving it — see §2.3.)
2. **Difficulty scales pressure, never existence.** Every level plays the full game (economy,
   base, armies). Levels change economy rate, tempo, aggression, composition and micro — not
   whether the AI is allowed to function.
3. **Resource parity.** The AI uses its resources like the player uses theirs, and every benefit
   the player has (shim features included) has an AI-side counterpart. This generalizes the
   standing project rule (any player feature ships with the AI side in the same change).
4. **Adaptation.** The AI is "always different depending on what the player does": its posture,
   construction and army composition follow what it observes of the player, so no two matches
   play out the same.
5. **Needs-based construction.** Buildings and turrets are chosen from the AI's *current needs*
   (threat, income, army gap, losses), not from a fixed script.

## 1. Goals and non-goals

**Goals.** In single-player Instant Action (and native skirmish): an AI team that runs a
complete game loop — harvests, expands, builds a base that answers its situation, composes an
army, attacks in waves, repairs/retreats, reinforces, and changes its behaviour as the match
develops against what the player does. All of it driven by shipped-data-grounded rules with
per-difficulty profiles.

**Non-goals (explicit).** Not multiplayer (balance-changing; stays SP-only like every gameplay
feature). No cheating beyond the defined difficulty profile (no omniscient resources, no free
units). Not a rewrite of the stock per-unit combat AI — the commander gives orders; the stock
movement/combat behaviours (plus our shipped squad features) execute them. Campaign,
Soviet campaign and MP AI are deferred (user, 2026-12-12).

## 2. Grounding — what we build on

### 2.1 The stock machine (verified)
- IA assigns `inst01.aip` to the AI team (`SetAIP` 0x005CB2D0, called by `Inst01Mission`;
  `skirmish_phase0_re_20261207.md`). The plan language (priorities, accounts, UCP, force
  matching) and its corpus are fully censused in `reference/ai-survey/`.
- The engine's brain already contains: a goal scheduler with ten priority categories, force
  matching, per-team account credit (with the stall defect we fixed as `AiCreditResync`), a
  40-node build queue (`teamAI+0x26C`), and the production machinery behind `StartBuild`
  (0x005AECB0).
- Difficulty already touches the engine: `BuildScrapCost` 0x004E1B90 / `BuildPilotCost`
  0x004E1C10 are difficulty-adjusted; `Craft::DamageAlloc` adjusts damage by difficulty; a
  0.5–2.0 "enemy scale" exists (we already reuse it for AI start scrap).
- Economy is shipped-data: scrap pools (`scrapValue`), scavenger capacity, `Team::AddScrap`
  clamps, team slot ranges for building types (power 45–54, gun tower 80–89, etc.).

### 2.2 What we already own (reusable primitives)
`Skirmish::Init` (spawns AI recycler + build tree + scrap + plan on any strategy map),
`AiCreditResync`, `AIStrandedCredit`, `AIConstructionCounterRepair`, `RtsAutoResupply` (AI
units already get Get Repair / Get Reload), squad formations / combat AI / focus fire, smart
scavengers + scav threat avoidance, the 250 ms object scan, the command-issuing hooks
(`SetCommand` paths used by RTS features), `Team::FindSlot` cache pattern, terrain floor
queries, map `[AiPaths]`.

### 2.3 Why "Easy = one structure" (diagnosis, to fix in M0)
Four compounding causes, all ours to fix: (a) the skirmish screen scales **starting** scrap
0.5× on Very Easy / 0.75× on Easy; (b) `inst01.aip` wants at most 6 of anything, so even a
rich AI drifts; (c) maps vary in scrap pools, and nothing guarantees the AI's economy; (d)
**AIPlanScale multiplied the economy account** — live-measured 2026-12-12 (multst01, Easy,
`skirm_sv.aip`): the scavenger wants 2→10 and 5→25 turned both AI teams into a ~25-strong
scavenger swarm that spent every scrap earned (team scrap pinned at 0–1 for 8 minutes, 4
buildings, zero turrets, zero combat units, no attacks). Fixed in `c0617eb1b`: the scaler now
leaves level 0 (the economy account in every shipped and generated plan) at plan values;
defense and offense accounts still scale. None of these is an engine limit — the campaign AI
builds bases fine.

### 2.4 Precedent
Campaign Reimagined's `aiCore` (Lua) already proves a scripted commander runs in this engine
(builds and fights on strategy maps). We build ours natively so it does not depend on CR, but
its existence de-risks the approach.

## 3. Architecture

Three layers, shipped in order — each useful alone:

- **L0 — Provisioning (fix starvation).** Guarantee every AI team can play: recycler, build
  tree, working economy (scavengers can reach pools; per-map pool census; if a map's economy is
  hopeless, a documented floor), and a plan for every faction (CCA/BV currently have no
  skirmish plan). Difficulty never removes these.
- **L1 — Commander (the new brain).** A per-team decision loop (runs on the existing tick
  cadence, ~2 Hz, with hysteresis) owning economy, construction, military and adaptation. It
  issues stock orders; the plan system becomes a *doctrine hint and fallback*, not the driver
  (exact split in §7).
- **L2 — Micro.** Stock per-unit behaviour + our shipped features; commander-level additions:
  retreat-to-repair wiring into `RtsAutoResupply`, escort/regroup orders, target hints.

## 4. L1 commander in detail

### 4.1 What it knows (state model)
Refreshed every cycle from the arena scan (everything we already read): own objects by class
(recycler, factory, power, extractor, turrets, armory, silo, comm, barracks; units by family),
own scrap + pilots + production queues, scrap pools (known/unknown), enemy objects **that we
have seen** (positions cached with timestamps), recent damage events at own buildings, own
losses and enemy losses (kills), player's observed composition (unit classes seen), attack
history (when/where/how big was each enemy push). The intent model (§4.4) is built on this.

### 4.2 Economy manager
- Keep scavengers working: assign to the best pool (distance, remaining scrap, safety via
  `ScavThreatAvoid` behaviour), replace losses as production allows, scale scav count with
  income needs.
- Expansion: when income is capped or pools deplete, build an **economy outpost** (extractor +
  power) on a free geyser — placement runs the same open-ground checks as the skirmish
  recycler spawn (floor query, slope limit, clearance).
- Budget rule: maintain a repair/scrap reserve before discretionary military spending;
  difficulty profiles set reserve and how fast the AI reinvests.

### 4.3 Construction manager — needs-based (requirement #5)
No fixed build order. Every cycle, for each candidate building type, compute a **need score**
and start the highest affordable one:
- **Threat component** (turrets): enemy contacts near the base in the last N seconds → turret
  need scales with push size; placement samples the *observed attack vectors* (where enemies
  came from) and the approach terrain — turrets go where attacks actually arrive.
- **Income component** (extractor/power): scrap-per-minute below the difficulty's target, or
  pools depleting → economy need (outpost expansion, more scavengers).
- **Military component** (factory/barracks/armory): army value vs the player's observed army
  value below the posture's target ratio → production need; queue depth vs appetite.
- **Loss component**: units/buildings lost recently → replenishment need; a destroyed turret's
  spot re-evaluates (rebuild if the vector is still hot, else re-point).
- **Root rule**: the recycler/factory exists before anything else; a small "starter set"
  (power, extractor, 1–2 turrets) is guaranteed before the score system takes over, so early
  game is never random.
Scores are data (per faction × difficulty weights), not code branches — tunable like the .aip
priorities are.

### 4.4 Military manager — adaptation (requirement #4)
- **Intent model:** rolling estimates of (i) player aggression (pushes per interval, size),
  (ii) player composition (what classes we've seen + what we saw their base contain), (iii)
  player economy emphasis (new pools they took, scav counts seen), (iv) map control (who has
  contact/can see whose base).
- **Posture state machine** with hysteresis (so it doesn't flap): `defend` (under pressure),
  `develop` (quiet: expand + mass), `pressure` (probe, take map, deny pools), `push` (committed
  attack), `regroup` (after losses). Transitions are data-driven by the intent model:
  e.g. repeated player pushes → defend, turret response at the attack vector, counter-push
  window when a push is wiped; quiet player + our army advantage → push their economy first;
  player expanding → contest the expansion.
- **Composition:** desired mix computed from posture + counters to the player's observed mix
  (AA vs air, artillery vs static, tanks vs ground); unit choices bias the build queue.
- **Waves:** form groups from available units (squad features group them), pick a target
  (economy-first vs defended-base-first by difficulty), launch staggered waves with
  reinforcement; abort and regroup when losses exceed the profile's tolerance; damaged units
  peel off to repair (auto-supply) and rejoin.
- **Different every match (requirement #4, variety half):** adaptation already differentiates;
  on top, seed a per-match **personality** from the map + session entropy (weighting between
  aggressive/economic/turtling tendencies, bounded), and jitter wave timings within the
  profile — two runs of the same map do not play the same. Variety is measured, not assumed:
  the M4 harness compares two same-seed-except-entropy runs and reports diverging wave
  timings/compositions.

### 4.5 Parity — the AI uses the same benefits (requirement #3)
Standing rule (project): every player-facing benefit ships with its AI counterpart in the same
change. Current ledger for the AI v2 scope:

| Player benefit | AI side today | Action for AI v2 |
|---|---|---|
| Extended unit/building caps (OpenShim) | AI was never capped (player-team-only gates); with caps lifted the AI can also exceed 10 | none (verify in M0) |
| Auto Resupply (RtsAutoResupply) | ships for AI teams (level dial applies to AI) | keep; commander wires retreat→service |
| Build queue (RTS) | UI convenience; AI builds natively | commander uses the same affordability rule (StartBuild test) |
| Squad formations / combat AI / focus fire | engine-wide hooks | none |
| Repair/reload pods (stock) | AI can request, rarely does | commander issues Get Repair/Reload (auto-supply) |
| Unlimited minelayer mines / persistent mines | byte-patch = global (AI too) | none |
| AIPlanScale | applies to every AI team | superseded by difficulty profiles (§5), keep as fallback |
| Difficulty benefits (costs/damage scaling) | engine applies by team | profile defines what each level means for BOTH sides |
| Player economy rules (scavengers, pools, no cheats) | same for AI | commander budgets with the same rules |

New features that grant the player an edge must add their AI counterpart here (this table is
maintained with the design).

### 4.6 Perception and scouting — fair at every level (user, 2026-12-12)

The commander is not omnipotent on any difficulty. Its knowledge is built only from what its
side has actually observed:

- **Contact model.** A contact is an enemy object seen by an own unit's or building's sight
  (the same kind of detection the engine already gives units — the Daywrecker research
  documents that stock AI sees a bomb the way it sees a pilot: view cone + proximity). The
  commander's world model stores `{handle, class, position, last_seen_time}` per contact;
  nothing enters it that no own object has seen.
- **Memory decays.** A contact not refreshed within the memory window (per difficulty) drops
  to a stale guess (last position, degraded confidence) and is then forgotten. Enemy
  buildings seen once keep only their last-seen state.
- **Scouting is real work.** To learn the map the AI dispatches scout groups to unexplored
  regions and known or likely enemy areas, on a schedule; contacts arrive only when a scout
  actually sees. A player who hides an expansion, keeps forces out of sight, or kills the
  scouts keeps that information. The AI's response is then only as good as its scouting.
- **Higher difficulty = smarter, not seeing.** Difficulty improves (a) decision cadence,
  (b) scouting dispatch (earlier, wider coverage, revisits), (c) memory window (Very Hard
  remembers stale contacts longer), (d) inference from the same data (e.g. reconstruct a
  likely route from a decayed contact). It never adds knowledge the side has not earned by
  observing and never reads the player's queues, plans or hidden objects.
- **Test guardrail.** The knowledge builder is a pure function (policy header): a test asserts
  it can only admit objects present in the observation input (the sight lists), so
  omnipotence cannot creep in silently. Live logs count contacts vs observed events for the
  fairness audit.

## 5. Difficulty profiles (requirement #2)

Five levels (Very Easy → Very Hard; the stock scale — manual: "default level is Medium"). The
profile changes *pressure*, is data-driven, and never removes viability:

| Knob | Very Easy | Easy | Medium | Hard | Very Hard |
|---|---|---|---|---|---|
| Start scrape scale | 0.75× (floor: viable) | 0.85× | 1.0× | 1.25× | 1.5–2.0× |
| Economy target (scrap/min aim, scav count) | low | low+ | medium | high | high+ |
| Decision latency (re-eval delay) | ~4 s | ~3 s | ~2 s | ~1.5 s | ~1 s |
| Build tempo (order spacing, parallel builds) | slow, 1 at a time | slow | normal | fast | fastest |
| Turret appetite (how threats weigh) | cautious, few | few+ | medium | many | aggressive placement |
| Attack interval / wave size | long / small | long / small+ | medium | short / large | shortest / largest |
| Composition bias | light units | light+ | mixed | heavies earlier | heavies + counters |
| Micro toggles (retreat threshold, focus fire) | retreats early | normal | normal | late retreat | late + focus fire |
| Adaptation speed (intent model half-life) | slow | slow+ | normal | fast | fastest |
| Scouting & inference (dispatch, coverage, memory) | late, small, short memory | late, small+, short+ | normal | early, wide, longer memory | earliest, widest, longest, route reconstruction |

Start-scrap note: the current 0.5× at Very Easy is part of the "one structure" bug. New floor
rule: start scrap may scale, but never below what the guaranteed starter set costs (power +
extractor + turrets + a first combat unit), so every level builds a functioning base.

Difficulty wiring: the existing skirmish-screen AI difficulty rows (0..4, `-1` = game
difficulty) select the profile. Profiles live in data (§7 open: ini table vs Options rows).

## 6. Milestones

- **M0 — Ground truth + provisioning fix.** Live-measure the stock difficulty formulas
  (`BuildScrapCost` per level, damage adjustment per level, enemy scale targets) in a
  controlled session; census scrap pools on the stock skirmish maps; fix starvation (start
  scrap floor, plan presence for all four factions); document numbers in a note.
- **M1 — Commander skeleton + economy.** Team tick, state model, scavenger dispatch/replace;
  visible result: the AI keeps harvesting and rebuilding scavengers on its own.
- **M2 — Needs-based construction.** Need scores + placement + starter set; AI builds power/
  extractors/turrets/factories from its situation.
- **M3 — Intent model + postures.** Defend/develop/pressure transitions; first attack waves
  with regrouping.
- **M4 — Composition, counters, difficulty profiles, personality.** Full loop; variety harness
  (two runs diverge); profiles table wired to the difficulty dial.
- **M5 — Ship.** Options/ini surface, docs (`Docs/AI_COMMANDER.md`), policy tests for the
  decision functions (pure logic, like our other policy headers), live-test checklist, release.

Testing per repo convention: policy tests in the CMake lane for every decision function;
live harness runs (skirmish bench on 2–3 stock maps, N minutes, metrics: builds by type,
waves, income, losses); "a run identical to the previous one means the changed path never
executed" discipline for everything.

## 7. Open questions (for review)

1. **Hybrid vs replace.** Recommend hybrid: commander drives build picks and orders; the plan
   stays as doctrine/fallback (and as the CR-off path). Alternative: commander rewrites the
   plan's wants dynamically (uses the engine scheduler fully). Decide in M1 spike.
2. **Perception fairness — RESOLVED (user, 2026-12-12).** Fair scouting on all difficulties:
   the AI acts only on what its own units and buildings have actually observed, and contacts
   decay. Higher difficulties get *smarter* (faster decisions, more active scouting, longer
   memory, better inference from the same data), never omnipotent. See §4.6.
3. **Config home.** Profiles as ini tables first (no UI churn), Options rows later on the
   Gameplay page.
4. **AI 2 / teams.** The skirmish screen's second AI (off/ally/enemy) should get the same
   commander with its own profile — confirm it's in scope for M4.

## 8. Where it lands

New module `src/patches/ai_commander.cpp` (+ `include/ai_commander_policy.h` for the pure
decision functions) wired into the existing tick; skirmish integration for team setup; data in
`resources/`; docs per above. Reuses, does not duplicate: the 250 ms scan, credit resync,
auto-supply, squad features, skirmish provisioning.
