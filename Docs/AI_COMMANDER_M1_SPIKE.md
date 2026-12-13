# AI commander — M1 spike: how the commander touches the plan

Status: working note for M1 (spike result, to be folded into `AI_INSTANT_ACTION_V2_DESIGN.md` §7.1).
Grounding: the 2026-12-12 live run (multst01, Easy) + `src/patches/ai_plan_scale.cpp` (the plan walk it
already owns) + the design §4.3/§4.4/§4.6.

## What the live run proved

- The plan system works: the engine builds from the plan (recycler → scavengers → factory →
  constructor → barracks), and the goal scheduler runs (turrets appeared at ~10 min on the
  pre-fix plan).
- The failure mode was **composition**, not machinery: the ×5 pass multiplied the economy
  account (scavenger wants 2→10, 5→25), so the AI spent every scrap on harvesters for ten
  minutes and never reached its army wants. Fixed for the scale pass in `c0617eb1b`.
- With one writer of the want amounts, the AI follows. So the commander's first job is to be
  **another writer of the same table with the same discipline**, not a parallel system.

## Decision: hybrid, single writer

The commander does not issue its own construction orders in M1. It computes **need factors**
and applies them through the one module that already owns the plan amounts
(`AiPlanScale`), which becomes a small *plan-wants service*:

```
effective want = clamp(original_aip_amount * user_scale * need_factor, 0, kMaxAmount)
```

- `original_aip_amount` — remembered on first sight, keyed by address (already implemented;
  this is what makes repeated ticks non-compounding).
- `user_scale` — `[Gameplay] AIPlanScale` (the user's multiplier; 1 = off).
- `need_factor` — per team, per account (level), computed by the commander from its state
  model; 1.0 = no change. Bounded (e.g. 0.5 .. 3.0), quantised, with hysteresis.

One write site (the service's tick) ⇒ no races, no double-remember, and the commander's
effect survives later parse rebuilds exactly like the scale does.

### Why per-account first, per-item later

The account (level) split on the live table is exact and data-driven:
level 0 = economy (scavengers, factory, constructor, barracks), level 1 = defense
(turrets, fighters), level 2 = offense (tank wants + the RATIO_* matching block).
Per-account factors already express the M1 levers (threat → defense ↑, army gap →
offense ↑, low harvester count → economy ↑). Per-item targeting (per classId, via the
prereq id) lands when the id→name resolver is wired (the shim already resolves the
prereq table for the AIPRES probe; Steam-build addresses get derived the same way).

### Fairness guard

The need computation consumes only the commander's contact list (objects seen by own
sight — §4.6). M1-v0 approximation, documented in code: an enemy object counts as a
contact only when it stands within **150 m of any own building or unit** (a conservative
stand-in for "one of ours could see it"; the full sight model replaces it in M3). The
knowledge builder stays a pure function so its test can assert no input without an
observation can produce a contact.

## API sketch (ai_plan_scale.h) — as built

```cpp
struct PlanWant { int level; int classId; int type; int* addr; };
int  VisitTeamPlanWants(uint32_t teamAI, bool (*fn)(const PlanWant&, void*), void* ctx);
int  OriginalOf(int* addr);            // remembered .aip amount, -1 if unseen
void WriteWant(int* addr, int value);  // through the shared bookkeeping
int  CurrentScale();                   // the live AIPlanScale multiplier
bool AipPrereqNameForId(uint16_t id, char* out, size_t cap);  // bzr_hooks.h
```

The commander (ai_commander.cpp) recomputes and writes `original * scale *
factor` per want on every apply pass (250 ms), matching the scale pass's own
write when every factor is 1.0 — so the two writers agree by construction and
a plan value is restored the moment a need passes. Its state scan (own
objects by role, scrap, pilots, contacts within 150 m of an own object, plan
want sums by role via the prereq resolver) runs at 2 s. [Gameplay]
AiCommander = 1 enables it; default off until the economy fix verifies live.

## 1.0.0.107 additions (2026-12-13)

- **Loss response** (design §4.3 "loss component"): the collector counts drops
  between scans — combat units (army) and buildings+turrets — and keeps them
  for 60 s (`kLossMemoryMs`) after the last loss. Policy floors: a recent
  structure loss floors defense at 1 + 0.5·(cap−1); recent combat losses (with
  scrap to spend) floor offense at 1 + 0.25·(cap−1). Floors, not caps. All
  machine-generated object churn is excluded first: resupply pods/dispensers
  (`prepa`/`ammo` stems — `spammo`, `ssprepa`, `napammo`, `gammo`…) are
  Role::Consumable and never counted, so a pod expiring cannot read as a
  combat loss. Hysteresis band lowered 0.15 → 0.10 (`kHysteresisBand`, now in
  the policy header) so every floor lift (smallest 0.125 at Very Easy) clears
  it in one hop; tests pin that invariant for all five profiles.
- **Banking reacts to losses too**: `threatened` now also covers a structure
  lost in the last 60 s, so the trickle keeps going to the rebuild even after
  contacts age out of `threatMemoryMs`.
- **Gun towers in the skirmish plans** (`tools/gen_skirmish_aips.py`): the
  Defense account now wants the faction gun tower (`abtowe`/`sbtowe`/`cbtowe`/
  `bbtowe`, NUMBER_TO_HAVE 2 at scale 1) on top of the turret+fighters rows. All four faction towers ship
  in `bzone.zfs` (`abtowe`, `sbtowe`, `cbtowe`, `bbtowe`; `svcnst` buildItem2 =
  `sbtowe`), resolve in the prereq universe (id 39/49 live), and are the
  sturdiest static defense (5000 hp vs the turret's 2200). Stock `INST01.AIP`
  wanted 6 turrets and no towers; the regenerated plans keep the stock shape
  and add the tower line. Regenerating needs a rebuild to ship: the plans are
  embedded via `skirmish_aip.rc` and written to `openshim/_generated/skirmish_aip`.
- **`-1` ("Game setting") now reads the game's live difficulty**: new
  `kind: data` engine-address row `GameDifficultySetting` (`0x025CFA1C`,
  writers `0x007ABA00`/`0x007B69C0` via property "difficultySetting", readers
  `BuildScrapCost 0x004E1B90` and the damage scaler `0x004DC2F0`; live-read 1
  on the Steam build) plus `EngineGlobals::GameDifficulty()` (0..4, −1 =
  unbound). Both `Skirmish::AiStartScrap` and the commander's profile
  resolution use it when the ini row is −1; unbound keeps the shipped
  fallbacks (unscaled scrap / Medium profile).

## M1 acceptance (live)

Same map + Easy, two runs (with and without the fix), comparing at +3/+6/+10 min:
scavenger count (expect ≤ ~8), first turret time, first army unit time, first attack time,
scrap never pinned at 0 for >60 s after +4 min. A run identical to the previous one to the
second means the changed path never executed.
