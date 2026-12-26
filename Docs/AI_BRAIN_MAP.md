# AI brain map — Redux 2.2.301 native AI and the OpenShim hooks for it

Research notes for the AI wishlist (enemy/location memory, howitzer siege when
the target is unreachable, build-when-rich, gun towers at choke points, silo
placement). Addresses are the unpacked `game_orig.exe.unpacked.exe` (Redux
2.2.301, image base 0x400000, .text 0x401000..0x869000). Method: RTTI/vtable
dump (`tools/re/redux_rtti.py`), string cross-reference scan, Ghidra 12.2
decompiles (`tools/re/redux_decomp.py`), plus zword sweep. "ESTIMATE" marks an
inferred field meaning.

## 1. The three layers of the AI

| Layer | Where | What it does |
|---|---|---|
| Per-unit processes | `AiProcess` subclasses (TankEnemy/TankFriend, APCEnemy, TurretTank*, GunTower*, RocketTank*, SAV, Artillery*, Bomber*, Gech*, MUF*, Rig*, TurretCraft, Minelayer*, Person*, Soldier*, Scavenger*, Scout*, Tug*, Wingman, Recycler*, FactoryProcess, ArmoryProcess, PowerUpProcess) | carry out the unit's current order (what/who/where record at GameObject +0xA8/+0xC8) and internal states |
| Script/mission tasks | `AiTask` → `UnitTask` → `AttackTask`, `DefendTask`, `GotoTask` → `HuntTask`, `PatrolTask`, `GoNear` (`ScavGotoScrap/Drop/Repair`), `GoPoints` (`LayMinesTask`), `FollowTask`, `CircleTask`, `CoastTask`, `RescueTask`, `RecycleTask`, `SitTask`, `SitSpinTask`, `GoNearAndSit`, `GotoGeyser`, `Rotate` (`Task`), driven by the `AiMission` machine (`[AiMission]`/`[AiTasks]` in `.aip`, `CurrentAiMission` 0x00915694, `AiMission::End` 0x0045DAF0, vtables: AiProcess 0x008753D8, AiMission 0x008752EC, AiTask 0x0087547C, UnitTask 0x00889F14, AttackTask 0x00876358, DefendTask 0x008785F4, GotoTask 0x0087A61C, HuntTask 0x0087AEBC, PatrolTask 0x008855EC, FollowTask 0x00879AE4, RecycleTask 0x008868BC, RescueTask 0x00886AE8, ScavGotoScrap 0x0088696C, ScavGotoDrop 0x00886878, ScavGotoRepair 0x00886928) | used by campaign missions and special scripts |
| Skirmish brain | **"Schedule"** — `Schedule\Ai.cpp`, `ai_team.cpp`, `Mapgrid_Goal.cpp`, `Escort_Goal.cpp`, `scheduler.cpp`, `Squad.cpp`, `ScheduleGlue.cpp`, `Aibuild.cpp` (strings 0x8930d4..0x895300) | the per-team skirmish AI: `.aip` plan (build wants + credits) → **mapgrid of grid cells with goals** → **squads** → **scheduler matching squads to goals** → orders |

OpenShim already owns pieces of the plan layer and several per-unit hooks
(`ai_commander.cpp` want factors/expansion/silos/barracks, `ai_plan_scale.cpp`
plan-want service, `ai_odf_tuning.cpp` combat tuning + scavenger pathing,
`ai_credit_resync.cpp` + `ai_credit_stranded` fixes, `ai_native_orders.cpp`
SDK Defend/Hold/Follow, `howitzer_attack_approach.cpp` player howitzer
approach, `modern_rts_ai.cpp` scavenger behaviours, `rts_commands.cpp` RTS
scan). The scheduler brain below is the part not yet hooked.

## 2. The Schedule brain (new map)

### AI_Team per-team state machine — `FUN_00696380` (Schedule\ai_team.cpp)
`param_1` = team-index array, `param_2` = team. Round-robin by a global step
counter `DAT_00931014`: only the team `DAT % 0x10` runs, step = `DAT / 0x10`
(so every 16 steps each team takes one phase). Per-team latches at
`AI_Team+0x9c` (mapgrid computed), `+0x98` (squads updated), scheduler
(`AI_Team+0xa4`) `+0x9c` (troops allocated), `+0x98` (groups sent); when all
latches are set the cycle resets and the strategy phase runs.

Per fleet-ticks it calls, in order:
1. `FUN_00695ff0` — **AI_Team_Compute_Mapgrid** (debug string 0x894570, printed
   when `*(team+0x60)+0x408 > 2`)
2. `FUN_00696170` — **AI_Team_Update_Squads** (debug 0x89458c)
3. `FUN_006a8300` — **scheduler->Allocate_Remaining_Troops** (debug 0x8945a4)
4. `FUN_006a8420` — **scheduler->Send_Groups_On_Missions** (debug 0x8945e9)
5. cycle housekeeping: `FUN_006a7f10`, `FUN_006a7e90` (scheduler reset/prep),
   `FUN_00694cc0`, `FUN_00697290` (strategy re-evaluation)
   (`recompute_strategy_period` AIP parameter, strings 0x89410c)

AI_Team fields seen: `+0x04` valid/active, `+0x10` ESTIMATE flag, `+0x60`
mapgrid object (with `+0x408` ESTIMATE debug level / count, `+0x84` period,
`+0x88` last-run stamp), `+0x98`/`+0x9c` cycle latches, `+0xa4` scheduler,
`+0x24` goal count (compared with scheduler `+0x38`), `+0x44` group id counter
(used by the sender).

### Goals and the mapgrid — `Mapgrid_Goal.cpp`, `Escort_Goal.cpp`
Goal base vtable 0x008948F0 (`FUN_00698c10` = valid/active check:
`*(this+8) < *(this+0x10)`), Mapgrid_Goal vtable 0x00894C2C (`FUN_0069d8a0`
= active check; for **goal type 3 (SEIGE)** it gates on a timer at `+0x80`
against `DAT_008a2a98`: a siege goal waits before it can match again),
Escort_Goal vtable 0x00894830.

Goal type names (`0x8946c0` debug / `0x894ba0` enum strings) in numeric order:
`NO_GOAL 0, ATTACK_TROOPS 1, DEFEND_BASE 2, SEIGE 3, EXPLORATION 4,
MANUALLY SCRIPTED 5, PERIMETER 6, RESOURCE_GOAL 7, RECON_GOAL 8, ESCORT 9`
(type 3 == SEIGE is confirmed by `FUN_0069d8a0`).

Mapgrid cell debug output (strings 0x8946a0..0x8947f0, one block per
`(team, gx, gy)`): **Goal Type, Priority, Threat, Enemy Units, Our Units,
Ground Strength, Enemy Buildings / Ours, Distance from Base, Scripted Value,
SCOUTED / UNEXPLORED / IN BASE, SQUAD n / None**. So the grid already carries a
per-cell goal + scouted state + threat/building strength: the AI's "map
memory" is this grid, recomputed by AI_Team_Compute_Mapgrid every cycle.

### Scheduler — `scheduler.cpp`, `Squad.cpp`
- `FUN_006a7180` = the **match allocator**: walks goals (list at
  `scheduler+0x1c` via `FUN_0069d590`), skips goals with no squad
  (`+0x38`?)/no strength (`+0x14`), keeps the best priority (`scheduler+0x80`,
  `+0x78`), allocates a 0x28-byte match (`FUN_006a8850`), sets its group id
  from `team+0x44` and inserts it with `FUN_006a8630`; runs at most 150
  iterations or until `scheduler+0x38 >= team+0x24`; debug "ALLOCATING match
  @%d" (0x89509c).
- `FUN_006a8420` = **send groups on missions**: walks the group list
  (`scheduler+0x1c`) and calls the match's virtual `+0x28` (the mission send),
  debug "Sending group %d" (0x89521c).
- Other scheduler debug strings mark the phases (0x894f2a "Preparing Goals",
  0x895048 "Pre-computing a match", 0x8950f8 "Updating Squads", 0x895128
  "Merging squad %d into squad %d.", 0x895148 "Using squad %d for goal",
  0x895264 squad free, 0x895290 "Freed Squad").
- Scheduler fields seen: `+0x1c` goal/group list, `+0x24` count, `+0x38`
  allocation cursor, `+0x0c` phase, `+0x40` back pointer to the AI owner,
  `+0x44` group id counter, `+0x78` best priority, `+0x98`/`+0x9c` latches,
  `+0x60` AI_Team back pointer ESTIMATE.

### `.aip` parameters parsed by the AIP reader (`FUN_00693fe0`, strings 0x893fe4..0x894354)
Strategy knobs (these are the stock dials the wishlist items compete with):
- priorities: `attack_enemy_base_priority`, `escort_priority`,
  `threat_priority`, `distance_priority`, `defend_buildings_priority`,
  `perimeter_priority`, `persistence_priority`, `exploration_priority`,
  `scripted_priority`, `ground_unit_threat`
- force ratios / caps: `max_matching_force_ratio`, `min_matching_force_ratio`,
  `generic_ground_ratio`, `max_building_defense_force`,
  `min_building_defense_force`, `max_exploration_force`,
  `min_exploration_force`, `max_perimeter_force`, `min_perimeter_force`,
  `min_escort_force`, `max_escort_force`
- goal caps: `MAX_DEFEND_BASE_GOALS`, `MAX_ATTACK_TROOPS_GOALS`,
  `MAX_SEIGE_GOALS`, `MAX_EXPLORATION_GOALS`, `MAX_SCRIPTED_GOALS`,
  `MAX_PERIMETER_GOALS`, `MAX_RECON_GOAL_GOALS`, `MAX_RESOURCE_GOAL_GOALS`,
  `MAX_OTHER_GOAL_GOALS`, `MAX_ESCORT_GOAL_GOALS`
- scheduling: `relaxation_cycles`, `relaxation_coefficient`,
  `recompute_strategy_period`
- build/force data: `unit_construction_program[%d].account_name / .budget /
  .max_reserve` (`FUN_00693900`), accounts with `priority`, `build_type`,
  `item_name`, `build_amount`; `My_Matchings[%d].unit_name/.multiplier`;
  `My_Building_Matchings[%d].unit_name/.multiplier/.build_pos` (**the plan can
  place buildings at explicit positions**).

### Build planner (AIBuild) — known rows
- `AI_Process` `FUN_0068f970` (per AI team each frame; debug "AI::AI_Process
  Begins/Ends" 0x893140) calls the planner tick `AiBuildPlannerTick` 0x006927b0
  at 0x68f9fb.
- Credit accounts on the AI object `AiTeamTable[team]` (pointer variable at
  0x00920F04): `+0xBC` total, `+0xC0` account slices, `+0xB8` prespent
  allowance, `+0x240` budget_valid, `+0x264` queued node count, `+0x26C` node
  array; `AiBuildCreditDistribute` 0x00692990; debit `AiBuildCreditDebit`
  (row); cost `AiTeamData`/`AIBuild_CostOfObject`; plan wants at `teamAI+0xB4`
  (32 levels; see ai_plan_scale.cpp).
- Facility placement: `AIBuild_CanUnitBuildHere` 0x00692150,
  `AIBuild_FindNormalFacilityLocation` 0x00692200 ("Begins" string 0x893724),
  `AIBuild_FindFacilityLocation` (entry just before the "Begins" string at
  0x89377c), `AIBuild_CanMineFitHere` (strings 0x8936e4); the site search is a
  spiral around the base centroid with no geyser/threat awareness (see
  skirmish-ai-stack.md).
- `AI_UnitAdd` / `AI_UnitRemove` (strings 0x89316c..0x89352c, refs around
  0x68fc46): the brain's unit roster (CC, combat, transport, building-associated
  units, construction crews); `AI_PartIntoTeam` adds units to teams.

## 3. Wishlist → planned hooks (all shim-side, all teams)

Rule: anything given to the player must also reach the AI; every feature is
policy + tests + a guarded row + an `OPENSHIM_DISABLE_*` switch and logs.

1. **Enemy/location memory (`ai_memory`)** — a fair-sight ledger, per team:
   arena scan every 2 s records enemy units/structures that are near any own
   object (the documented v0 sight stand-in from ai_commander) into a decaying
   table {class, x, y, z, first/last seen, count}; window per difficulty
   (design §4.6: memory decays; Very Hard longer). Log `[AIMEM]`. Consumers:
   siege (2), tower placement (4), rich push (3).
2. **Howitzer siege when the target is unreachable (`ai_siege`)** — extend
   `howitzer_attack_approach.cpp` to AI howitzers (`ArtilleryEnemy`, label
   `howitzer`, AI team): when idle/without target, pick the nearest remembered
   enemy structure (memory) or visible one within `siegeRadius`; if the stock
   ballistic reach test (`0x0056AF20`) misses, drive with the stock GotoTask /
   path-validated waypoint (pathing awareness) until in reach, deploy, attack;
   never chase a target a path cannot reach (`FindPlanForObject` BAD_PATH →
   skip to next). Same option serves player + AI. Log `[AISIEGE]`.
3. **Build-when-rich (`ai_commander_policy.h`)** — when scrap is above a
   reserve + surplus threshold and the base is calm, raise the offense want
   factor (and optionally producer wants) instead of banking at the cap; a
   `RichSurplus` policy rule with tests; it already owns the want-writer path.
   Log fields in `[AICOMM]` (`rich` factor). Ties to `ai_credit_resync` (a rich
   AI whose credit total leaked must be restored first).
4. **Gun towers at choke points (`ai_tower_sites`)** — hook the facility
   placement for the turret class (`AIBuild_FindNormalFacilityLocation`
   0x00692200 / the class-aware finder): replace the plain spiral pick for
   `turret`-family requests with a scored candidate list: points on the
   threat approach corridors (from `ai_memory` contact history: bearing of
   recurring contacts from the base centroid), 60-160 m from the base, clear
   of obstacles (pathing policy footprints), engine-buildable
   (`AIBuild_CanUnitBuildHere`), path-reachable; fall back to stock when no
   candidate qualifies. Log `[AITOWER]`.
5. **Silo placement (`ai_silo_sites`)** — same placement hook for the silo
   class: choose the point near the densest scrap cluster (arena census of
   `scrap` objects clustered within the field radius) that is buildable, clear
   and path-reachable from the base, so scavenger drop-off distance falls and
   the scrap cap rises where the scrap is. Log `[AISILO]`.

## 4. Tools

- `tools/re/redux_rtti.py "Class,Class" [slots]` — RTTI hierarchy + vtable
  slots (addresses) for any class in the Redux exe.
- `tools/re/redux_decomp.py out.txt` — Ghidra 12.2 headless decompile of the
  addresses in `A:/hermes-scratch/redux_addrs.txt` (analysis cached after the
  first run; venv312 + `GHIDRA_INSTALL_DIR`).
- zword store/sweep: `tools/re/zword/game_orig_sweep.tsv` (26,454 fns) for
  fast lookups; `A:/hermes-scratch/zw.sh` for a single decompile.
- Existing AI probes: `scripts/bz_ai_planner_probe.py`,
  `scripts/bz_ai_plan_wants.py`; live markers in openshim.log: `[AICOMM]`,
  `[AICREDIT]`, `[AICRESTORE]`, `[SCAVPATH]`, `[SKIRMISH] status`.

## Wishlist status

### F1 enemy / location memory - shipped 1.1.0.188
- Rules: `include/ai_memory_policy.h` (namespace `AiMemoryPolicy`, tests
  `tests/ai_memory_policy_tests.cpp`): per-team ledger of up to 64 entries
  {label, structure flag, x, z, first/last seen, sightings}; a sighting is
  recorded only when the enemy is within `kSightRadius` 120 m of any own object
  (fair sight, same stand-in as the commander's contacts); merged by label
  within `kMergeRadius` 25 m; forgotten after `kMemoryWindowMs` 3 min; a full
  ledger drops its stalest entry.
- Collector: `src/patches/ai_memory.cpp` (+ `include/ai_memory.h`), Tick called
  from the per-frame shim tick after `AiCommander::Tick` (autosave.cpp), one
  arena pass every 2 s over teams 2..15; enemies = teams not allied via
  `Team::dwAllies` (+0x17C). `AiMemory::Reset()` on AI-table change (new
  mission). Kill switch `OPENSHIM_DISABLE_AI_MEMORY`.
- Queries for the later features: `AiMemory::Count`, `Snapshot`,
  `NearestEntry`, `NearestStructure(team, x, z, now, freshMs, maxDist, ...)`.
- Logs: `[AIMEM] team T new [label] at (x, z) structure=0|1` (budgeted) and
  every ~30 s `[AIMEM] team T: N memories (F fresh, S structures); nearest
  structure [label] D m from base (x, z)` (base = centroid of the team's own
  objects).

### F2 howitzer siege - shipped 1.1.0.189
- Rules: `include/ai_siege_policy.h` (`AiSiegePolicy`, tests
  `tests/ai_siege_policy_tests.cpp`): `kAttackRange` 240 m, `kStandoffRange`
  200 m, `kMaxSearchRange` 650 m; `CandidateWaypoints(tx, tz, fromX, fromZ,
  ...)` returns 15 firing positions (standoff, 0.85x, 1.15x rings at 0, +-20,
  +-40 degrees around the howitzer's approach line).
- Glue: `ScanAiSiege` in `src/patches/rts_commands.cpp`, called beside
  `ScanDeployedHowitzers` (gated on the howitzer auto-fire option). For each
  AI team (2..15) howitzer that is IDLE (so aiCore's own fire missions are
  untouched): nearest remembered structure from `AiMemory::NearestStructure`
  (90 s fresh window); live object at the remembered place within 18 m ->
  ATTACK (`kCmdAttack`); deployed howitzers only get the attack order; farther
  out -> candidates validated by `ChooseOrderTarget` + `ProbeCraftPlan`
  (engine plan, BAD_PATH / out-of-reach slots skipped) -> Go To (shim-issued
  mark, so pathing awareness helps). No reachable firing position -> skip,
  15 s cooldown. Kill switch `OPENSHIM_DISABLE_AI_SIEGE`. Logs `[RTS] ai siege
  attack|move|no firing position`.

### Service stay - shipped 1.1.0.189
- User ask: units using the supply depot or hangar stay until filled, then
  return to what they were doing; deployed units (turrets, howitzers) excluded.
- Rules: `include/service_stay_policy.h` (`ServiceStayPolicy`, tests
  `tests/service_stay_policy_tests.cpp`): shipped depot range 50 m
  (bbsupp/bbshang supplyRange/repairRange), full = hull and ammo at max
  (`kFullEps` 0.5), give up after 20 s without refill progress or 60 s total,
  60 s cooldown after a give-up.
- Glue: `TryAutoResupplyUnit` -> a non-deployed unit inside the 50 m range of
  its team's supply depot (ammo) or repair depot/hangar (hull) enters a stay:
  other resupply actions and the order-resume wait until fully filled; the
  saved order (CaptureOrderForResume / savedWhat) then resumes. Logs
  `[RTS] service stay`, `[RTS] service filled`, `[RTS] service stay gave up`.

### F3 build-when-rich - surplus 60% rule (1.1.0.192, user)
- `include/ai_commander_policy.h`: `kSurplusBuildPct` 60, `RichForBuild(scrap,
  scrapMax)` (scrap >= 60% of the scrap cap; cap includes every silo and, with
  sharing, the summed shared cap), `SurplusScrap(scrap, scrapMax)` (part above
  the line). `ExpansionProducerWant` now takes scrapMax and opens at the 60%
  line (was a fixed 30 scrap); silo and barracks expansion open when rich too
  (`scrapAtCeiling || rich`, `pilotsAtCeiling || rich`). `[AICOMM]` log gained
  `rich %d`.
- Scope: these are the shim commander's plan-want writes, so they act on
  native-plan AI modes (Basic aip / Dynamic units). For Advanced (mode full)
  teams the brain is CR's aiCore, which reads the team's scrap directly and
  already spends what it can afford; 1.1.0.191's shared pool + summed caps
  is what lets it see and hold the surplus. A direct shim-side build order
  for full-mode teams is the remaining piece.

### F3 direct build orders for aiCore (full mode) teams - 1.1.0.193
- `ScanAiRichBuild` in `src/patches/rts_commands.cpp` (dispatcher flag
  `g_AiExpandActive`, enabled by `[Gameplay] AiCommander` + single player;
  kill switch `OPENSHIM_DISABLE_AI_EXPAND`). For AI teams WITHOUT a native
  AI_Team object (table slot 0 = aiCore teams): scrap >= 60% of scrap cap
  (RichForBuild line, cap includes shared caps) and >= 12 scrap, constructor
  rig idle + not busy (+0x228 == 0) with both command records idle -> pick
  the next building in the team's interest by own counts: factory (<6) ->
  armory (<2) -> silo (<6) -> barracks (<6), ODF = faction letter from the
  team's own building ODF (a/s/c/b) + muf/slf/bsilo/barr; class pointer via
  `GameObjectClassFindByName`; site = rings 36..152 m x 16 angles around the
  base centroid accepted by the rig's own GetCommand (CMD_DROPOFF 8, strict
  power filter) and `ProbeCraftPlan`; order = `SetCommand(0x15 BUILD, pos,
  GameObjectClass*)` (modes above 0x1A are class pointers, FUN_0049d0e0).
  15 s cooldown per team / 30 s after a failure. Logs: `[RTS] ai expand team
  N rig=0x.. build <odf> class=0x.. at (x, z) scrap A/B (rich, fac f arm a
  silo s barr b)`, plus `no site`, `class not found`, `BUILD order refused`.
  Not yet live-verified.

### Still to do in wishlist order
- F4 gun towers at choke points, F5 silo placement near scrap fields.
- F4 gun towers at choke points (threat bearings from the ledger).
- F5 silo placement near scrap fields.
