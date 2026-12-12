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

## API sketch (ai_plan_scale.h)

```cpp
struct PlanWant { int level; int classId; int type; int* addr; };
int  VisitTeamPlanWants(uint32_t teamAI, bool (*fn)(const PlanWant&, void*), void* ctx);
int  OriginalOf(int* addr);            // remembered .aip amount, -1 if unseen
void WriteWant(int* addr, int value);  // through the shared bookkeeping
void SetTeamNeedFactor(int team, int level, float factor);  // commander input
```

## M1 acceptance (live)

Same map + Easy, two runs (with and without the fix), comparing at +3/+6/+10 min:
scavenger count (expect ≤ ~8), first turret time, first army unit time, first attack time,
scrap never pinned at 0 for >60 s after +4 min. A run identical to the previous one to the
second means the changed path never executed.
