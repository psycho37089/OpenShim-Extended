# RTS command extras

`src/patches/rts_commands.cpp`, rules in `include/rts_commands_policy.h`
(host tests: `tests/rts_commands_policy_tests.cpp`). Options: Controls >
RTS Commands. Keys: Options > Input > RTS Actions (written to
`[Gameplay] Rts*Key`, like `RallyKey`).

| Feature | `[Gameplay]` row | Key (default) | Multiplayer |
| --- | --- | --- | --- |
| Target a selected unit | `RtsRemoteTarget` (off) | Shift+`RtsRemoteTargetKey` (Shift+T) | Runs (UNVERIFIED live) |
| Target the next own building | `RtsRemoteTarget` (off) | `RtsBuildingCycleKey` (B) | Runs (UNVERIFIED live) |
| Mixed-selection menu | `RtsSmartCommandMenu` (off) | stock menu keys | Runs (UNVERIFIED live) |
| Repair/Reload for the units that need it | `RtsSmartRepairReload` (off) | stock menu keys | Runs (UNVERIFIED live) |
| Area select | `RtsAreaSelect` (off) | `RtsAreaSelectKey` (X), Shift+X wide | Runs (UNVERIFIED live) |
| Hold | `RtsHold` (0) | `RtsHoldKey` (Z); Shift on the Defend entry | Off (single player only) |
| Quick commands | `RtsQuickCommands` (off) | `RtsQuickFollowKey` (Numpad1), `RtsQuickDefendKey` (Numpad2), `RtsQuickAttackKey` (Numpad3), `RtsQuickStopKey` (Numpad5) | Off (single player only) |
| Person orders | `RtsPersonOrders` (off) | smart reticle and satellite select, X and J; stock menu keys | Off (single player only) |
| Gun tower orders | `RtsGunTowerOrders` (off) | smart reticle and satellite select; Attack over an enemy | Off (single player only) |
| Select next idle unit | none (always on) | `RtsIdleUnitKey` (J), Shift+J all | Runs (UNVERIFIED live) |
| Idle unit alert | `RtsIdleUnitAlert` (off) | none (a sound) | Runs (live 2026-11-17: alert, 5 s limit, no start-up alerts) |
| Ammo-out and scrap-full alerts | `RtsAmmoAlert` (off), `RtsScrapFullAlert` (off) | none (a voice line) | Runs (UNVERIFIED live) |
| Build at Nav | `RtsBuildAtNav` (off) | stock menu keys (Go To Nav, then the nav) | Runs for local rigs (UNVERIFIED live) |
| Build ghost | `RtsBuildGhost` (off) | none (shows while placing) | Local visual (UNVERIFIED live) |
| Pending build ghost | `RtsPendingBuildGhost` (off) | none (shows until the rig starts building) | Local visual (UNVERIFIED live) |
| Power range | `RtsPowerRange` (off) | none (shows while placing a powered building) | Local visual (UNVERIFIED live) |
| Strict power placement | `RtsStrictPowerPlacement` (off) | none (refuses rim spots while placing a powered building) | Local placement fix (UNVERIFIED live) |
| Waypoint lines | `RtsWaypointLines` (off) | none (shows for the selection) | Local visual (UNVERIFIED live) |

The last five are the placement aids in `src/patches/rts_placement.cpp`,
drawn with the RTS marker rings; see Docs/RTS_MARKERS.md, "Placement aids".
Build at Nav's own placement check runs inside `SuppressRtsGhostRecord`, so
it never moves the build ghost.

Every address is a `scripts/patches.json` `engine_addresses` row. Each part
binds its own rows (`HookEngine::BindEngineRows`), and each redirected call
also checks that its E8 still targets the expected callee. A part that fails
to bind stays stock, and its option row reads Unavailable
(`MarkOptionHookFailed`). The rows were checked against the shipped GOG
2.2.301 exe on 2026-11-16. Decompile line numbers refer to the GOG
ghidrecomp corpus
(`openshim_re_corpus/bzr_gog_best_effort/.../FUN_<addr>-<addr>.c`).

## The stock rule that changed

`ControlPanel::Render` (0x004A08E0, the ControlPanel vtable's slot 6) builds
the unit menu of a selection as follows:

1. It copies the first unit's ModeList (`GameObject +0x1A4`, FUN_0049f430)
   into `ControlPanel +0x113C`, then calls `ModeList::Intersect` 0x0049F270
   with each further unit's list (FUN_004a08e0.c lines 796-809; the call is
   on line 808 at 0x004A2E33).
2. `Intersect` clears every slot whose mode differs and ANDs the enabled
   masks (FUN_0049f270.c lines 8-13). Slot k's enabled bit is `1 << k`
   (FUN_0049f230.c line 7). The menu table at `+0x102C + (k-1)*0x18` is
   filled from slots 1-10 (FUN_004a6f70.c lines 10-13).
3. A pick (the mouse, or number key k) calls `ControlPanel::DispatchMode`
   0x004A7140 (FUN_004a08e0.c line 1377). That function calls each
   commandable unit's `ExecuteMode` (vtable +0x2C) and ANDs the results
   (FUN_004a7140.c lines 12-24). A true result deselects (SelectNone at
   0x004A513C).

So a Ctrl+1 group of a wingman, walker, APC and howitzer keeps only the
entries all four share in the same slot. The fixture in the tests uses those
four ModeLists, and it loses Hunt (13), Follow Close (16) and Defend (17).
Get Repair (5) and Get Reload (6) show only when every unit needs them.

With the options on, the merge call at 0x004A2E33 goes to `MergeHook`.
`MergeHook` runs the stock rule and then `SmartIntersect`. A slot holding a
"smart" mode in only one list, or the same smart mode in both, is kept, and
its enabled bits are ORed:

- `RtsSmartCommandMenu`: Hunt, Follow Close and Defend.
- `RtsSmartRepairReload`: Get Repair and Get Reload.

Other modes keep the stock rule. The dispatch call at 0x004A512A goes to
`DispatchHook`. A smart mode reaches only the commandable units whose own
ModeList holds it in an enabled slot (`SendModeToUnit`). Skipped units keep
their orders and count as accepted, so the selection still clears as in
stock. Every other mode calls the stock `DispatchMode`.

The Defend submenu's target pick calls `ControlPanel::BroadcastCommand(0xF,
target)` 0x004A7050 at 0x004A3688 (FUN_004a08e0.c line 946). With the smart
menu on it goes to `BroadcastHook`, which calls the stock per-unit
`GameObject::SetCommand(what, who)` 0x004DBD60 only for units with a Defend
entry. 0x004DBD60 is the same call BroadcastCommand makes, at 0x004A70AE
(byte scan of the exe).

The slot conflict rule: two different smart modes in the same slot cannot
both be kept, so that slot falls back to the stock rule (dropped). A smart
mode facing a non-smart mode takes the slot; stock would have dropped both.
The tests pin both cases.

## Target keys

- **Shift+T** cycles the player's target (`GameObject::SetTarget` 0x0049F450,
  the handle at `+0x21C`) through the selected own units, the player
  excluded, starting after the current target. The selection is untouched.
  The keydown is swallowed, so stock T (frontal_target) never runs and never
  clears the target. Plain T stays stock.
- **B** cycles through the player team's objects that derive from `Building`,
  plus Recycler, Factory and Armory (Construction Rig excluded). The list
  comes from a `GameObject::objectList` snapshot, newest first (handle
  sequence, `HandleSequence`).

## Area select (X / Shift+X)

- **Family.** The reticle object (`Reticle +0xAC`) when it is an own
  commandable unit with a family, else the first selected unit. Families
  (exact RTTI names): Combat (Wingman, APC, Walker), TurretTank, Howitzer,
  Minelayer, Scavenger, Tug.
- **Centre.** The reticle object, else the reticle ground point
  (`Reticle +0xA8`, a VECTOR_3D*), else the first selected unit.
  `Reticle::Simulate` (FUN_005ba560.c lines 150-179) picks only in camera
  modes 0, 1, 2 and 7 and zeroes both fields otherwise. In satellite view the
  centre therefore falls back to the first selected unit (satellite = mode 3
  is UNVERIFIED).
- **Adding.** Own commandable units of that family within 100 m (200 m with
  Shift) on the horizontal x/z plane are added nearest first through
  `ControlPanel::SelectAdd` 0x004A6C70, which has no duplicate or room check.
  So `PlanAreaAdd` skips units already selected and stops at 91
  (`selectList` capacity), and the live count is re-read before each add.

## Stock satellite drag box (mouse box selection)

- **The box is `ControlPanel::SelectArea` 0x004A6B00**, entered from OverView
  FUN_00587EF0 at 0x005888A8 once the satellite drag exceeds 100 px; single
  caller. It runs `SelectNone` first, then walks the world object iterator
  (0x0094E2D4): own team only, **`call 0x0045BBA0` = the object team-slot read
  at `GameObject +0x178` with `test eax,eax; jl` skipping every negative slot**,
  then `CanCommand` (vtable +0x38), a world-to-screen projection
  (0x00497780 with the current camera 0x00917594) against the drag rect
  (0x0049F100), and appends via SetSelected + `selectNum++` with no room check.
- **The slot read was the page limit.** `unit_page_swap` parks off-page units
  with `teamSlot = -1`, so a drag box selected only the units shown on the
  current page. RtsAreaSelect (Rts commands) now redirects that one call site
  (row `ControlPanelSelectAreaSlotCall` 0x004A6B85, call at +3) to
  `BoxAreaSlotHook`: real slot stays; a parked `-1` slot answers 0 for an own,
  commandable unit of a paged category (same `IsPlayerTeam` +
  `IsSlotlessPagedUnit` + `SafeCanCommand` rule as the parked-unit pick), so
  the box proceeds and appends it. Live marker: `[RTS] area select: parked
  unit 0x... box-selected (slot -1 -> 0)`; install line `drag box yes`.
- **The category-key mirror needs an EMPTY selection** (`selectNum == 0`).
  A first version gated on `currentItem == -1` only; with a producer selected
  in the satellite (its build list up) `currentItem` is still `-1`, so
  pressing `1` to build ran `SelectType(0)` and selected every unit of that
  menu row ("select 1 in a factory selects all turrets", user 2026-12-16).
  `PollSatelliteCategoryKeys` now returns unless `selectNum == 0`, matching
  the normal view's rule that the number keys are category keys only with an
  empty selection.
- **A forged selection does not stick**: writing `selectNum` + a handle +
  `+0x18A` into an idle process is reverted within ~100 ms while the handle
  bytes survive, so live tests of selection gates must arrange a real
  selection (or key input); a `view = 3` write does hold long enough (~5 ms,
  reverted within 20 ms) for a byte-pulse frame, which is how the mirror was
  exercised from the cockpit.

## Idle units (J / Shift+J, and the alert)

- **Idle.** A unit is idle when its current command record (`GameObject
  +0xA8`) and its pending one (`+0xC8`) both have `what` (record `+0x04`) of
  0 (none), 1 (CMD_SELECT, which selecting a unit leaves in the pending
  record until the next AI tick) or 2 (CMD_STOP). The offsets are the waypoint-line ones in
  `include/rts_placement_policy.h`; `IsIdle` is in `rts_commands_policy.h`.
  A scavenger gathers on its own with both records at 0 (live, 2026-11-17),
  so for scavengers its AI process decides: busy while the
  `ScavengerProcess` (GameObject +0xFC; `ScavengerFriend` on the player's
  team, `ScavengerEnemy` on AI teams; curState +0x1C) is in RECYCLE (4) and
  its `RecycleTask` (process +0x58, curState +0x48) is new (0), searching
  (1), going to scrap (2), to the drop-off (3) or to repair (4). States 0
  and 1 last one tick, and a working scavenger passes through 1 after every
  pickup. Wait (5), done (6), stuck (7) and every other process state read
  idle, so a scavenger with no scrap left stays idle (`ScavengerGathering`;
  offsets from `Battlezone_Source\BZ1\research\SCAVENGER_RETARGET_RE_20261117.md`).
  `[RTS] scav state handle=<h> process=<rtti>/<state> recycle=<state>`
  logs each change. Live (2026-11-17): gathering read 4/2; with no reachable
  scrap left the scavenger went idle and stayed idle while the process cycled
  WAIT (1) and RECYCLE with the task done (6). Whether tugs and
  constructors read 0 while they work is UNVERIFIED; the `idle state` log
  line (below) is there to check it.
- **Eligible.** In the `GameObject::objectList` snapshot, on the player's
  team, commandable (`CanCommand`), not the player's own piloted object, and
  of a tracked family (`IdleTracksFamily`: Combat, TurretTank, Howitzer,
  Minelayer, Scavenger, Tug, ConstructionRig), which leaves buildings out. "Alive" is
  only "still in the object list" (UNVERIFIED that a dying unit leaves it
  at once).
- **Key.** J selects exactly one idle unit (`SelectNone`, then `SelectAdd`),
  the next in ascending handle order after the last one picked, wrapping; a
  last pick that is gone restarts at the first. Shift+J selects every idle
  unit up to 91. mnu_clik on success, mnu_buzz when none is idle. Why J:
  `input.map` binds A-I, K, L, N, P-T, V, W and `gamekey.map` M, O, R, U, Y
  (GOG 2.2.301, read-only), X and Z are area select and Hold, so J is the
  free letter.
- **Alert.** With `RtsIdleUnitAlert = 1` (default 0), `ping.wav` (stock
  `bzone.zfs`) plays when a unit goes from busy to idle. Scanned every
  250 ms in an interactive world; at most one alert per 5 s overall; a unit's
  first observed state never alerts, so spawned, built and just-enabled units
  stay quiet. Units that no longer qualify drop from the 512-entry table.
- **Log.** `[RTS] idle unit select n=<idle> picked=<handle>
  shift=<0|1>` per key press; `idle alert handle=<h> what=<cur>/<pending>`
  per alert; with the alert on, `idle state handle=<h> idle=<0|1>
  what=<cur>/<pending> family=<name>` once per unit and per flip (budget 300
  per mission).

## Ammo-out and scrap-full alerts

Two default-off voice alerts. Both run in the idle alert's 250 ms pass (in
an interactive world, outside the editor); the pass runs while any of the
three alerts is on and takes one `GameObject::objectList` snapshot.

- **Engine values.** No new hooks or addresses: the part binds its own copies
  of the `scripts/patches.json` rows `contextual_hud.cpp` uses
  (`HookEngine::BindEngineRows("RTS ammo/scrap alerts")`): `HudFadeGetAmmo`
  0x00417C80 and `HudFadeMaxAmmo` 0x0046D060 (thiscall on a complete
  GameObject), `HudFadeGetTeam` 0x00462370 (cdecl, the local `Team*`), and
  `HudFadeGetScrap` 0x005E10B0 / `HudFadeGetMaxScrap` 0x005E1190 (thiscall on
  that Team). Each call is SEH-guarded; a value over 100000000 is dropped,
  as in `contextual_hud.cpp`. If the rows do not bind, both options read
  Unavailable and `[RTS] ammo/scrap alerts: getter rows did not bind` is
  logged once.
- **Nation.** The first letter of the player's current object's ODF name
  (BZP `GetNation`), read with `TryGetCraftOdfName` (engine_flames.cpp, the
  GetOdf chain). `a` or `b` take the American clip, `s` or `c` the Soviet
  one, anything else (or an unreadable name) the American one. There is no
  CRA clip.
- **Ammo** (`RtsAmmoAlert`, default 0). Eligible: the idle features'
  `EvaluateOwnUnit` (player's team, commandable, not the player's own
  piloted object, a known family) and a family with weapons (Combat,
  TurretTank, Howitzer, Minelayer; `AmmoTracksFamily`). Units whose max ammo
  is 0 or less are skipped. Low = ammo under 5% of max (`AmmoLow`). The
  `AmmoTracker` (512 entries, units that leave the snapshot drop) alerts only
  on an observed not-low to low flip; a unit's first observation never
  alerts, and it re-arms only once seen at 5% or more. At most one ammo
  alert per 30 s overall; a flip inside that window stays low and does not
  alert later. Sound: `abetty5.wav` / `sbetty5.wav`. Their words are
  UNVERIFIED (no transcript).
- **Scrap** (`RtsScrapFullAlert`, default 0). Full = max scrap 30 or more and
  scrap at or above it (`ScrapFull`). `ScrapFullDetector` alerts on a
  not-full to full flip; its first observation never alerts, so a mission
  that starts full is silent, and it re-arms when scrap is seen below max.
  At most one per 60 s. Sound: `avrecyvn.wav` ("Scrap tank's full.") /
  `svrecyvn.wav` ("The scrap storage is full."); `cvrecyvn.wav` does not
  exist.
- **Reset.** Like the idle table: `ResetRtsCommands` (mission end/load) and
  turning an alert off queue a clear that the drain thread runs, so each
  mission's first observation is silent.
- **Log.** `[RTS] ammo alert handle=<h> ammo=<cur>/<max>` and `[RTS] scrap
  full alert scrap=<s>/<max>` per alert (budget 300 per mission); the start-up
  `[RTS] Baseline` line lists `RtsAmmoAlert` and `RtsScrapFullAlert`.

## Auto resupply (RtsAutoResupply)

A level dial (0 off / 1 / 2 / 3) that gives depleted units the stock
Get Repair / Get Reload order (Armory pods) or walks them to a service
depot, so supplies reach them without the player selecting each one.
Player and AI teams alike; every non-deployed unit may flee under fire
(2026-12-16).

- **Mechanics.** The menu's Get Repair / Get Reload (modes 5 and 6) set
  `CMD_GET_REPAIR` / `CMD_GET_RELOAD`; the unit's own process then commands
  the team's Armory (team slot 3) to launch a pod - `apammo` (500 ammo) or
  `aprepa` (1000 hull), 1 scrap each - and the pod is catapulted to the
  unit. No stock unit self-issues the order; only a player menu pick does.
  Everything after the order is stock, including the no-Armory fallback
  (a unit drives to an `'RKIT'` pod within 30 m).
- **Thresholds.** Reload and repair share the ladder: level 1 under 25 %
  (ammo and hull), 2 under 50 % / 50 %, 3 under 75 % / 75 %. Ammo 0 always
  counts as a reload deficit.
- **Pods (2026-12-25).** Pod reach is horizontal (a pod stacked on a turret
  or heap counts at any stack height up to 60 m; mid-flight arcs stay out).
  Inside the stock 30 m pod-fetch radius a matching pod is handed to the
  unit with the engine's own GivePower pickup callback (repair/ammo, sound,
  pod consumed) instead of relying on contact - works for deployed craft and
  for stacked pods. Beyond it the unit walks to the pod's ground spot.
- **APCs.** An APC's "ammo" is its soldier complement (no numeric ammo
  capacity): an idle healthy mobile APC whose team has a barracks or
  recycler gets the stock Get Reload order (mode 6) on a 60 s cooldown -
  the engine drives it to the nearer of barracks / deployed recycler and
  fills it (a full APC clears the order itself).
- **Scrap-pile release.** A mobile combat craft that has neither moved nor
  fired for 30 s with a scrap piece within 15 m goes back to hunting: idle
  ones get the Hunt order; a hunter stuck on its Hunt record is first moved
  60 m out of the pile and the keeper resumes the hunt when the move ends.
  Runs while Auto Resupply is on (it rides the resupply pass' move/fire
  stamps), every team and every AI mode.
  Repair wins when both apply; the pass re-runs after the service.
- **Rules.** Runs in the alerts' 250 ms pass (the same object snapshot).
  Eligible: an own armed unit (Combat, TurretTank, Howitzer, Minelayer) with
  ammo capacity (maxAmmo 0 units, e.g. a stock APC whose "ammo" is its
  passengers, are skipped) of a friendly or AI team (team 1+; neutrals,
  team 0, are never touched) that owns an `armory`-labelled building
  (classLabel, so `avslf` and kin) or a repair/supply depot; never the
  player's own piloted object.
  - **Pod walk** (2026-12-16 night): any friendly LANDED pod of the matching
    kind (`repairkit` for hull, `ammopack` for ammo) within the stock 30 m
    fallback radius is walked to (`SetCommand` go-to, same override/resume
    machinery) - at any order state when calm, and first in the under-fire
    nearest-service race. Live facts behind it: a catapulted pod only applies
    when a unit MOVES onto it (five pods sat uncollected on a deployed turret
    for minutes; 70+ pods littered a live map), so collecting a landed pod
    beats catapulting another and stops the litter. Log:
    `[RTS] auto resupply pod-walk`.
  - **Calm** (no damage in ~8 s): the nearest service wins exactly like the
    under-fire path - a landed-pod walk, a depot walk, or an armory pod call
    (two pod calls per trigger, ~15 s per-unit cooldown; pod calls leave
    orders in place, walks are restored by the resume). The v1 stillness gate
    is gone (user, 2026-12-16 night: "units need ammo or repair but dont move
    to the next spot to replentish" - movers never accumulated the 60 s).
  - **Under fire**: the nearest service wins across the landed-pod walk, a
    ground walk (`GameObject::SetCommand`) to the repair/supply depot, and
    the armory pod call. Any NON-DEPLOYED unit of any team walks, player and
    AI alike (user, 2026-12-16, full parity).
  - **Deployed defense craft** (turret / minelayer / howitzer, craft +0x228
    == 2): stay deployed - pod-only when the team has an armory, no calm
    gate (firing is not idleness), never a walk (a walk order packs it up);
    no armory means nothing. User standing rule (2026-12-16: "keep turrets
    that are deployed stationary like before ... this goes as well as the
    minelayer and howitzer"). The engine side skips re-dispatch while an
    uncollected matching pod already lies parked within 6 m of the craft -
    live evidence is that such a pod is never collected, and re-requesting
    only piled pods on it; log `[RTS] auto resupply waiting on parked pod`.


## Pathing awareness (1.1.0.180)


**1.1.0.187 - AI constructor assist.** Construction rigs (`Family::ConstructionRig`)
join the stall watch, AI teams only: rigs carry no ammo, so the resupply pass
never stamped them; the stall loop now keeps their own move stamps, uses a
shorter window (`kRigStallMs` 4 s), skips a busy rig (`+0x228 != 0`), and when
the rig is stalled with no touching obstacle first yields a friendly idle
mobile unit standing on the rig -> site line (`PathingAwarenessPolicy::InLane`,
50 m ahead, footprint + clearance wide) before the usual detour / re-plan /
resume. Reason: aiCore's ConstructorManager counts distance closed while a
rig travels on a GO order and gives the build up after `constructor_stuck`
(three fails, 120 s cool-down) - "constructor gave up on cbtowe" x9 in one
run. Logs `[RTS] rig detour / rig lane yield / rig re-plan`.

**1.1.0.186 - the player's manual move orders are never re-routed.** Layers 2
and 3 (stall detour / re-plan / yield) skip movers on the human player's own
team unless their current Go To is an order the shim issued itself (service
walks - auto resupply, retreat, pod walk, scrap nudge - marked on the unit's
track in `SafeSetCommandWhere`), and a unit on the player's team is never
yielded aside. Units the player places next to each other therefore stay where
placed, like the original game; AI teams keep every layer.

The stock planner (AiPath over the static terrain cell grid, blocked = cell
materials 5/6; `FindPlan` returns a straight `BAD_PATH` line when it fails) is
blind to buildings, craft and heaps, so units drive into pinches and wedge.
OpenShim adds four layers on its own 250 ms snapshot (`rts_commands.cpp`,
rules in `include/pathing_awareness_policy.h`, tested in
`tests/pathing_awareness_policy_tests.cpp`; kill switch
`OPENSHIM_DISABLE_PATH_AWARENESS`; SP only, rides the Auto Resupply pass'
move/fire stamps):

1. **"Fits?" clearance probe + approach slots.** Obstacles are built from the
   snapshot (classLabel -> footprint: recycler 48 m, factory 42, armory 38,
   construction rig 34, barracks 32, power plant / silos / depots 28, comm 24,
   gun towers / turret tanks / howitzers / minelayers 18, other craft 12 m;
   scrap, pods, geysers, spawn markers never block). A shim-issued destination
   is used as-is when it is clear AND the engine's own `FindPlanForObject`
   returns a non-BAD_PATH plan; otherwise up to 6 ring slots around it (16 per
   ring, first ring at footprint + hull clearance + margin, wider second ring)
   are ranked by distance to the unit and the first plan-valid clear one is
   used. Applied to resupply retreat walks (approach a building's open side),
   pod-walk spots (stacked pods / turret roofs) and the scrap-pile nudge.
2. **Sidestep unstick + resume.** A Go To order (what 3) that has not moved
   for 6 s and has an obstacle touching the unit gets one sidestep waypoint
   (`ChooseDetour`: perpendicular 35 m, ahead min(len/2, 30) m, alternating
   sides, clear side only); the original destination is stored and resumed
   when the record goes idle again or after 15 s (`[RTS] path detour ...`,
   `[RTS] path detour done ... -> resume dest`). No obstacle at hand means the
   path is stale: the destination is re-issued (engine re-plan) every 12 s
   (`[RTS] path re-plan`). Cooldown 8 s per unit.
3. **Yield.** When the blocker is an idle, mobile, non-deployed friendly craft
   (never the player's own craft, never enemy, never deployed), it is nudged
   sideways out of the lane (`ChooseYieldPoint`: 30 m sideways + 8 m forward,
   clear side; cooldown 15 s): `[RTS] yield handle=... aside (...) for mover`.
4. **Target feasibility.** Plan validation is the same `FindPlanForObject` /
   BAD_PATH probe the scavenger scoring already uses; it now gates every shim
   chosen destination (layers 1 and 2). Scavengers additionally reject
   BAD_PATH scrap targets and score by path length (`[SCAVPATH]`).


  - **Order resume** (user, 2026-12-16, player and AI alike): whenever an
    override replaces a unit's order (a retreat walk or a pod call), the
    pass remembers a TARGETED current order (ATTACK, FOLLOW, FORMATION,
    PICKUP, DROPOFF, DEFEND-with-target, RESCUE, SEND, GET_IN - current
    record +0xAC what, +0xB0 who) or a TARGETLESS **Hunt** (what 20), and
    re-issues it - targeted orders through `GameObjectSetCommandObj`
    (thiscall (obj, what, who)), Hunt through `SetCommand(obj, 20)` - once
    the deficit cleared and the record is idle-ish again. Live 2026-12-16
    night: scouts sent to hunt retreated to a hangar, got serviced, and
    stayed there because Hunt was not resumable. Position orders (Go To 3,
    Patrol 22) stay excluded: the destination lives in the unit's AiPath,
    not the record (verified live), so there is nothing to replay. A saved
    order older than 120 s is dropped. Log:
    `[RTS] resume order handle=... what=... who=... resumed=0|1`.
  - **Airborne engagement** (`RtsAirborneEngage`, default ON; 2026-12-16
    night): armed units (AmmoTracksFamily) take an attack order
    (`GameObjectSetCommandObj`, attack = Lua AiCommand 4) on the nearest
    HOSTILE AIRBORNE person within 150 m - airborne meaning its height above
    the engine's own `Terrain::FloorQuery` result exceeds 4 m. Applies to
    all real teams, not just the player's (standing parity rule). Why: in
    the Advanced skirmish mode Campaign Reimagined's aiCore rains `sssold`
    paratroopers onto the base (live 2026-12-16: 950+ live persons, fps
    under 10, the mission lost twice) and nothing engaged them. The 150 m
    reach is an ESTIMATE - stock has no falling persons, so there is no
    stock countervalue to match. Units already on an attack order are left
    alone; per-unit re-order cooldown 5 s. Log:
    `[RTS] airborne engage handle=... target=... dist=... family=...`.
  - **Deployed howitzer auto-fire** (`RtsHowitzerAutoFire`, default ON;
    2026-12-16 night, user ask: "once deployed to attack enemies in range"):
    a howitzer-family craft with the deploy state (craft +0x228 == 2) takes
    an attack order on the nearest hostile non-person object within its scan
    range - the SHIPPED 400 m (`odf_stats-craft.csv` rangeScan column, every
    howitzer craft row) - and the engine's own reload (ghartill shotDelay
    5.0) paces the volleys. Persons are excluded (shells are for materiel).
    All real teams, player and AI alike; units already attacking are left
    alone; 10 s re-order cooldown. Log:
    `[RTS] deployed howitzer engage handle=... target=... dist=...`.
  - **Hunt resumes after resupply** (folded into `RtsHuntKeeper`, 2026-12-17,
    user ask: "when they get more ammo and resupply ... return to hunt if hunt
    was their last order"). The engine ends a Get Repair / Get Reload trip by
    writing Stop (2), which the keeper used to read as the player parking the
    unit, and the service tails (what 10/11) never count as idle - so an APC
    sent for ammo stopped hunting for good. Marks now remember the service
    sighting: the first Stop after a service trip resumes the hunt, and a
    service tail lasting past the 10 s grace resumes too (grace is an
    estimate - the pod flight takes seconds). The APC raid order gets the same
    rule; `[RTS] hunt resumed ... (service=1)` marks the service resumes.
  - **Stuck hunters re-send themselves** (`RtsHuntKeeper`, 2026-12-21, user:
    "units get stuck and give up and be idle - I have to issue the command
    again"). Two rules. (a) A blocked hunt that the engine ends with its own
    Stop is no longer read as the player parking the unit: the command menu
    dispatch and the DEFEND broadcast stamp a time on every real player
    pick, and a Stop with no dispatch within 5 s before it
    (`Policy::kHuntPlayerParkWindowMs`, an ESTIMATE of dispatch-to-scan
    latency) resumes the hunt; a Stop right after a pick still parks it
    for good. Follow / formation / patrol always clear - the engine never
    writes those. (b) A hunter whose record still says Hunt (what 20) but
    that has neither moved nor fired for 8 s (`Policy::kHuntStuckWindowMs`,
    an estimate; motion comes from the shared per-unit `UnitTrack` the
    resupply pass refreshes, firing from ammo changes) gets the Hunt order
    re-sent - the player's manual re-issue, automated; the window restarts
    on each re-send, so it repeats at most once per 8 s (log
    `[RTS] hunt re-sent (stuck)`). The APC raid scan reads the same Stop
    rule and additionally falls through to re-send an attack while stuck on
    a blocked target so the unit re-paths.
  - **Hunt** (`RtsHuntBuildings`, default ON; 2026-12-17, user ask: "add a
    hunt option for APC's to look for buildings in the map and the option
    should be 7 like the others"; reworked the same evening - label is now
    just **Hunt** and the targets are enemy **buildings and units**, with the
    resupply return kept). The APC's unit menu carries one extra entry in the
    free slot 7 (labelled **Hunt**, stock mode id 0xB "Go To Geyser" -
    scavenger-only, so no APC menu carries it, and it opens no submenu; the
    shim relabels it while an APC is selected). Mode 12 was tried first and
    the 2026-12-17 crash dump shows the slot draw executing .rdata (a mode-id
    table overrun), so the entry moved to the vetted 0xB the MRU class
    already reuses. A pick marks every selected APC; the 2 s scan then sends
    each marked APC to the **nearest enemy target anywhere on the map - base
    structures AND units** (crafts: vehicles, turrets, deployed craft;
    persons, mines and pods stay out - `Policy::IsHuntTarget`) - and attacks
    it. When the target dies the next pass sends it to the next one, so the
    hunt keeps rolling until an explicit stance clears it - the same release
    rule as the hunt keeper (Stop/Follow/Formation/Patrol), plus deployment
    or death. A repair or reload trip pauses the hunt and the resume rule
    (the mark's `serviceSeen` sighting, below) sends it back out when the
    trip ends. The menu entry shows while the selection holds an APC and
    clears itself otherwise, never touching a cloak craft's stock slot 7.
    The stamp runs from two call sites - the menu merge (only reached with
    two or more selected units) and the pick computation after it at
    0x004A2E46 (every selection size; added 2026-12-17, when a single
    selected APC had shown no entry) - so one selected APC offers it too.
    The scan runs for every real team; the AI's own hunting stays with its
    planner. Log: `[RTS] hunt: N APC(s) marked`, `[RTS] hunt handle=0x... ->
    enemy 0x... dist=...`.
  - **Pilot behavior** (`RtsPilotOrders`, default ON; 2026-12-20, user ask: "pilots
    ... keep attacking and if they cant find a target to return to base ... return
    when they run out of ammo"): every free pilot (dropped from an APC or just
    idle) takes the nearest hostile inside 150 m; with nothing in reach, or once its
    rifle is dry, it walks back to the team's base building - recycler first, then
    factory or armory - and stands by within 40 m of it. 6 s per-pilot re-order
    cooldown; every team, player included. Both radii are estimates (stock has no
    such mechanic). Logs `[RTS] pilot engage` / `[RTS] pilot return`.

  - **Hunt keeper** (`RtsHuntKeeper`, default ON; 2026-12-16 night, user ask:
    "units sent to hunt must keep hunting - they attack and stop after the
    engagement"): a non-deployed armed unit observed on the targetless Hunt
    order (what 20) is remembered; whenever its record goes idle-ish again
    (what 0/1 - the fight is over, the repair or ammo trip is done) the pass
    puts it back on Hunt (re-issued through `SetCommand(obj, 20)`), at most
    every 4 s per unit. Explicit stances release the memory - Stop, Follow,
    Formation and Patrol clear it; a go-to, an attack and the service states
    (10/11) do not, because those are exactly the interruptions to bounce
    back from. Deployed craft forget the hunt (holding ground is deliberate)
    and are otherwise untouched. All real teams. Log:
    `[RTS] hunt resumed handle=... after what=...`.
  Minelayers with no mines left get the reload order after 3 s with no
  idle gate (`[RTS] minelayer dry`). The health getters are
  `HudFadeHealth` / `HudFadeMaxHealth` (the `contextual_hud` rows, bound
  beside the ammo rows).
- **Gates.** Single player only (the order changes the simulation) and runs
  only while the getter rows bound (`g_AlertsReady`). Log: the start-up
  `[RTS] Baseline` line and `[RTS] auto resupply level=... active=...` on
  change; `[RTS] auto resupply handle=... order=repair|reload ... deployed=`
  per issue and `[RTS] auto retreat handle=... kind=repair|supply` per walk
  (budget 300 per mission).
- **Live test owed.** Deplete a unit near your armory, set the dial, watch
  the pod launch and the log line; then verify an AI team does the same on
  its own armory.

## Hold (Z, and Shift on the Defend entry)

Hold registers `SetAiHold(handle, true)` (Docs/NATIVE_HOLD_DEFEND_FOLLOW.md),
then gives `GameObject::SetCommand(CMD_DEFEND)` 0x004DBCE0 (who = 0, the same
as Lua `Defend(h, 0)`). It goes to the selected own commandable units with a
Defend entry; others are skipped. The hold goes first so a unit the native
hold refuses keeps its orders; if the order then fails the hold is dropped.
The native hold needs the SitTask DoState hook and the DoSubTask
retarget-period hooks (`ai_native_orders.cpp` `AiHoldHooksReady`). Without
them neither path issues anything, the Shift+Defend click opens the stock
submenu, and the Hold option reads Unavailable.

- **Key path.** Keeps the selection.
- **Menu path.** Plays mnu_clik and deselects, as the other entries do.

**Why single player only.** The native hold table is process-local and not
saved, and peers never learn of it, so a held unit would act differently on
each machine. `RefreshRtsCommandsState` turns both paths off whenever
`IsSinglePlayerSession()` is false.

**Shift alternate (`RtsHold = 2`).** The swap is bound and confirmed in two
places:

- **Label.** The unit-menu entry label is
  `UiLocalize("names", modeName[mode])` at 0x004A57BE (FUN_004a08e0.c line
  1396; the row `ControlPanelModeLabelLocalizeCall` checks the bytes, and the
  E8 target 0x0081CB40). That call goes to `ModeLabelThunk`, which reads the
  mode from Render's frame (`[ebp-0x28C]`). It returns
  `ShimText("openshim_ui:rts_hold_label", "Hold")` only when the mode is
  Defend (17), Shift is down, the alternate is on and the session is single
  player. Otherwise it returns the stock string.
- **Click.** The Defend branch (`mode == 0x11`, FUN_004a08e0.c line 1370) is
  reached by both the mouse and the entry's number key. It calls
  `PlayGlobalSound("mnu_next.wav",0,0,0)` at 0x004A50B9, then sets the
  submenu and jumps to 0x004A5141. The row
  `ControlPanelDefendClickSoundCall` checks all 48 bytes, the `EB 6C` jump
  included. That call goes to `DefendClickThunk`. With Shift down it issues
  Hold, drops the return address and the four cdecl arguments, and resumes
  at 0x004A5141, so the submenu never opens. If no selected unit takes
  Defend, the stock submenu opens.
- **Never displaced.** No stock ModeList entry is replaced or displaced.
  CR's per-ODF Hunt->Hold replacement still works and does not conflict:
  that entry is a Hunt slot with its own mode, and this changes only how the
  Defend entry draws and clicks.
- **BZP.** BZP binds Shift+number to its line-up Go. With BZP loaded, Shift
  plus the Defend entry's number can fire both. Set `RtsHold = 1` (Options:
  Hold = Key Only) to keep only the Z key.

## Quick commands (Numpad 1 / 2 / 3 / 0)

`[Gameplay] RtsQuickCommands` (default off). Four plain keys give an order to
the selected own units without the command menu (research:
`Docs/FPS_QUICK_COMMANDS_RESEARCH.md`, PR #904):

| Key (ini) | Default | Order | ModeList entry the unit must hold |
| --- | --- | --- | --- |
| `RtsQuickFollowKey` | Numpad1 | CMD_FOLLOW (5) on the player's vehicle | Follow Me, mode 2 (`kModeFollowMe`) |
| `RtsQuickDefendKey` | Numpad2 | CMD_DEFEND (15) on the player's vehicle | Defend, mode 17 (`kModeDefend`) |
| `RtsQuickAttackKey` | Numpad3 | CMD_ATTACK (4) on the player's current target | Attack, mode 14 (`kModeAttack`) |
| `RtsQuickStopKey` | Numpad5 | CMD_STOP (2), no target | none (no mode constant; any commandable unit) |

- **Target.** The player's target is the handle at GameObject +0x21C
  (`kGameObjectTargetHandleOffset`, read as `DoRemoteTarget` does). Attack needs it
  to resolve and not to be the player's own vehicle, and the target must pass
  the stock explicit-attack rule: not on the player's team, and
  `GameObject::EnemyP` (the row `GameObjectEnemyP`) true, with team 0 allowed
  only under `AllowNeutralAttackOrders` (`AllowExplicitAttackTarget`, the
  rule the `ControlPanelEnemyPAttackOrderHook` uses). An ally or neutral
  target is refused with the buzz. A selected unit that is the target itself
  is counted as refused.
- **Each unit.** Own team, `CanCommand`, and (Follow, Defend, Attack) its
  ModeList holds the mode in an enabled slot (`UnitTakesMode`, as Hold does).
  The player's own vehicle is never ordered. The order is the stock
  `SetCommandObj` wrapper already used by the other paths
  (`SafeSetCommandObj` / `SafeSetCommand`), no new engine row.
- **After.** One command ping (`NotifyRtsMarkersCommand`, not for Stop), the
  order queue is cleared for the units ordered
  (`NoteRtsOrderQueuePlainOrder`), the selection is kept. If nothing was
  ordered (empty selection, no target, the target is the player, every unit
  refused) the stock `mnu_buzz.wav` plays.
- **Gate.** The same as the other RTS keys (live interactive world, no
  editor, no text field) plus `IsSinglePlayerSession()` and the option. The
  decision line `[RTS] quick commands enabled=%d sp=%d` is logged the first
  time the state is read and on every change; each press logs
  `[RTS] quick <name>: N unit(s) ordered, M refused` (budgeted).
- **Why the numpad.** The game reads `input.map` through DirectInput
  (`OIS.dll` imports DINPUT8), which does not see window messages, so
  swallowing `WM_KEYDOWN` cannot hide a stock bind: a Shift or Ctrl chord on a
  bound key would give the order and the stock action. The GOG `input.map`
  binds Numpad0 (`weapon_fire`, plain Insert, lines 282-284), Numpad4 and
  Numpad6 (LeftArrow/RightArrow steering, lines 223-231) and KeypadEnter
  (weapon cycle); the other numpad digits are free, hence the defaults
  Numpad1/2/3/5. `ReservedKeyReason` refuses VK 0x60, 0x64 and 0x66 (Enter is
  already refused). Keys are plain only (Shift, Ctrl and Alt chords are never
  taken). The four quick keys stay reserved for the clash checks (rally key,
  QuickSave, other RTS rows) even while `RtsQuickCommands` is off.
- **NumLock.** With NumLock off the numpad sends non-extended Home, End,
  Insert and so on, which never match the quick keys (the grey-cluster keys
  are the extended ones and stay QuickSave's), so the quick keys do nothing.
  Keep NumLock on.
- **Names.** `Numpad0`-`Numpad9` (also `Num0`-`Num9`, `Keypad0`-`Keypad9`) are
  accepted in the ini and written by the rebind capture
  (`QuickSaveKeyPolicy::ParseKeyToken`, VK 0x60-0x69, not extended).
- **Unverified.** Whether each unit family carries the Attack (14) mode in
  its menu (a wingman lists Hunt, Follow Close and Defend; if tanks lack
  mode 14 Attack My Target refuses them) and every behaviour above live.

## Person orders (soldiers and pilots on foot)

`[Gameplay] RtsPersonOrders` (default off, single player only:
`PersonOrdersAvailable` needs `IsSinglePlayerSession()`). Own-team persons
(RTTI exactly `.?AVPerson@@`) become selectable and orderable without a unit
category or command-bar slot (their team slot stays -1).

- **Select.** The smart reticle's object `GetCommand` (0x0045BBE0) refuses a
  person: it needs a team slot >= 0 (FUN_0045bbe0.c lines 23-26). The row
  `PersonOrdersReticleGetCommandCall` (Reticle::Simulate, call 0x005BA9F3)
  is redirected (REL32): when stock answers 0, nothing is selected, the
  panel mode (+0x1170) is 0 and the object is an own commandable person
  that is not the player, the answer is CMD_SELECT (1)
  (`PersonReticleCommand`). The stock click then runs SelectOne/SelectAdd,
  which only test vtable +0x38 (CanCommand). The satellite click has the
  same contract: row `PersonOrdersOverViewGetCommandCall` (OverView
  FUN_00587EF0, `push ecx; mov ecx,0x0091553F; call 0x0045BBE0` at
  0x00588574, result to OverView +0x14, then SelectOne 0x004A6CD0 /
  SelectAdd 0x004A6C70 on CMD_SELECT) goes to the same hook
  (`SelectGetCommandHook`), so own persons are click-selectable in the
  satellite view too. OverView's other caller (0x005DEC4C) stays stock.
  Area select (X) and idle select (J) treat persons as their own
  family (`ClassifyFamilyWithPersons`, family "person"); the idle alert
  skips them (`IdleAlertTracksFamily`), the ammo alert already did.
- **Menu.** Person's vtable slot 23 (UpdateModeList, 0x0088562C + 0x5C) holds
  the shared empty method 0x00417C60 (row `GameObjectDeselect`); it is
  replaced by a wrapper that calls it, then writes Go To (slot 0), Follow
  Me (1), Attack (3) and Defend (9) with their enabled bits
  (`PersonModeList`, the Wingman slots, so a mixed selection keeps them
  through the stock intersect). Person::Simulate (0x0059D340) never runs
  Craft::Simulate, the per-frame caller of slot 23, so the menu is also
  written whenever the reticle offers a person and before X/J add one. The
  menu picks go through the stock Craft::ExecuteMode (slot 11, 0x004A8560).
- **Seats.** PersonProcess::DoWait (0x005A4500) looks for an empty craft
  within 100 m every wait tick (FUN_005a4500.c lines 14-18). The row
  `PersonOrdersDoWaitGetEmptyVehicleCall` (call 0x005A4559) is redirected:
  a player-team person (not the player) that this feature made selectable
  (the reticle offered it or X/J added it) and whose current or pending
  order is not idle (`SuppressPersonGetIn`, the `IsIdle` rule) gets no
  craft, so a Follow or Defend does not end in the nearest seat. The mark
  clears when its order goes idle; persons that only mission Lua or an AIP
  ordered keep the stock seat search. Go To clears the order
  on arrival, so the stock search then seats a pilot sent to an empty
  craft. DoUState1's call (0x005A471C) stays stock.
- **Log.** `[RTS] person orders enabled=%d sp=%d hooks=%d active=%d` on
  every change, the slot install line, and (own budget of 64 per mission,
  shared with gun tower orders) `person orders: select offered`,
  `seat search skipped` and `gets in craft` lines.
- **Live (2026-12-01, background, Lua `Goto`/`Follow` on lcbench).** Slot
  hook and `active=1` logged; a soldier's Go To moved it 55 m; a pilot
  140 m from the player's empty craft (outside the 100 m stock search) was
  sent Go To the craft and got in on arrival (`gets in craft`); a pilot
  following a soldier 21 m from the craft stayed out for 60 s, but no
  `seat search skipped` line was logged (its Follow never reached DoWait),
  so the suppression path is UNVERIFIED live. Reticle Select, the menu and
  X/J need input and are UNVERIFIED live. Satellite select is UNVERIFIED
  live.

## Gun tower orders (class "turret")

`[Gameplay] RtsGunTowerOrders` (default off, single player only:
`GunTowerOrdersAvailable` needs `IsSinglePlayerSession()`). Own gun towers
(TurretCraft, RTTI `.?AVTurretCraft@@`, ODF classLabel "turret") become
selectable and take Attack orders. Turret tanks (TurretTank, e.g. avturr)
use their own vtable (0x00889498) and are not touched; they were already
selectable (`TurretAttackOrders`, Docs/TURRET_ATTACK_ORDERS.md, covers
their attack).

- **Why stock refuses.** CanCommand 0x004DBC80 (vtable +0x38, shared by
  Craft, Person, TurretTank and the buildings) is false for the user
  ([0x00917AFC]), when [[obj+0xF4]+0x14] has 0x200, when the AI process
  [obj+0xFC] is null, or when the current command record's first word
  [obj+0xA8] is non-zero (bytes 0x004DBC8A-0x004DBCC7). The TurretCraft
  ctor 0x005F02F0 writes that record as {1, CMD_DEFEND (0x0F)} at
  0x005F05A6/0x005F05B6, so a tower is never commandable: GetCommand,
  SelectOne/SelectAdd and BroadcastCommand 0x004A7050 all skip it.
- **CanCommand.** Row `TurretCraftCanCommandSlot` (vtable entry 0x008893B8,
  guard `80 BC 4D 00 90 0D 5F 00`, slots 14-15) gets `TowerCanCommandHook`: the stock answer, or,
  while active, for a player-team tower that is not the user, has the 0x200
  flag clear and an AI process, and still holds the ctor record (+0xA8 == 1,
  +0xAC == 0x0F), true (`GunTowerCanCommand`). While active, an own tower
  without power is refused even when stock would accept it: the power
  source is TurretCraft +0x2C0 (a plant, null when unpowered), refreshed
  every tick by 0x005F0750 (ClosestPower 0x005CA740) and tested by
  Simulate at 0x005F0DBC (row `TurretCraftSimulatePowerTest`, bound with
  the tower rows as the offset guard); an unreadable source counts as
  unpowered. Any other unreadable field keeps the stock answer. The
  record itself is not changed. A tower already selected when it loses
  power stays selected; new orders skip it (BroadcastCommand re-tests
  CanCommand). An order rewrites the record to {0, command}, which stock
  CanCommand accepts by itself, so a tower once ordered stays commandable
  if the option is later turned off, and in its save game. A script order
  at priority 1 (Lua `Attack(me, him)` without a priority) makes the tower
  uncommandable again, as for any unit.
- **Select.** Stock GetCommand also needs a team slot >= 0 and byte
  [obj+0x9C]; the shared select hook (reticle 0x005BA9F3 and satellite
  0x00588574, see Person orders) answers CMD_SELECT for an own commandable
  tower when stock answers 0 with nothing selected. X and J do not take
  towers (`ClassifyFamily` has no tower family).
- **Attack.** With a tower first in the selection, stock GetCommand asks
  its vtable +0x34. TurretCraft holds the shared return-0 stub 0x00435A40
  there. Row `TurretCraftGetCommandSlot` (entry 0x008893B4, guard
  `40 5A 43 00 80 BC 4D 00`, slots 13-14) gets `TowerGetCommandHook`: while active it returns
  CMD_ATTACK (4) when Craft::GetCommand 0x004AE110 (row `CraftGetCommand`,
  the Wingman/HoverCraft slot 13 the reticle asks for a selected wingman)
  does, so an enemy under the reticle offers Attack; every other answer
  stays 0. GunTowerProcess has its own InitAttack (0x004E8AB0, a
  GunTowerAttack task on the process target).
- **Audit.** Both slots are in `scripts/audit_vtable_hooks.py` with a
  reason: the functions are shared and only TurretCraft's copies change.
- **Log.** `[RTS] gun tower orders enabled=%d sp=%d hooks=%d active=%d` on
  every change, the two slot install lines, and `gun tower orders: select
  offered` (person budget).
- **Unverified.** All of it live. After a player order the tower's
  current record becomes {0, what} (pending records carry 0, SetCommand
  0x004DBD60; promote 0x004DBB40 copies it), so stock CanCommand then
  accepts a powered tower on its own and it stays commandable (static
  search: only the ctor writes a non-zero first word); whether GunTowerProcess returns to its own
  target picking once the order ends is unverified. The tower's stock
  menu (UpdateModeList 0x005F0CB0: Go To in slot 0 enabled) shows when
  selected; picking it is untested.

## Build at Nav

With a building picked on a selected Construction Rig, the unit menu's Go To
Nav entry (mode 10) reads "Build at Nav". It still opens the stock nav
submenu, and picking a nav there gives the rig BUILD at that nav. Rows:
`ControlPanelNavPickBroadcastCall` and `ConstructionRigGetCommandPos` (new),
plus `ControlPanelBroadcastCommandObj`, `GameObjectSetCommandObj`,
`GameObjectSetCommandWhere`, `ControlPanelSelectNone` and
`ConstructionRigVtable` (existing rows, bound again into this part's own
copies).

**Picked.** A selected, commandable object counts as a picked rig when all of
these hold (`PickedBuildClass`):

- its vtable is `ConstructionRigVtable` 0x00877994 (RTTI checked at install);
- it is on the player's team and is not a remote replica (GameObject
  `+0x80` byte != 2, i.e. DistributedObject `+0x68` with that base at
  GameObject `+0x18`; FUN_004b9830.c line 4, and `kGoObjectTypeOffset` in
  `producer_rally_points.cpp`);
- `+0x228 == 0` and the active ModeList mode is above 0x1A: the stock hover
  test (FUN_0049d230.c line 36; disasm 0x0049D251, 0x0049D28D);
- the drop class `+0x370` equals that active mode. ConstructionRig
  SetActiveMode writes both together (FUN_0049d0e0.c lines 12-13). Nothing
  found clears `+0x370` on cancel, so it alone is not enough, and a PRODMENU
  submenu stub never reaches the stock SetActiveMode
  (`producer_build_menu.cpp` `TryHandleProducerMenuMode`).

**Label.** The existing label redirect at 0x004A57BE (`ModeLabelThunk`, see
Hold) returns `ShimText("openshim_ui:rts_build_at_nav_label", "Build at Nav")`
for mode 10 while the option is active and the selection holds a picked rig.
That redirect is installed by the Hold part, so Build at Nav also needs that
part's rows (`GameObjectSetCommand`, `PlayGlobalSound`,
`ControlPanelDefendClickSoundCall`, `UiLocalize`), whatever `RtsHold` is set
to.

**Opening the submenu is stock.** The mode-10 click (`cmp [ebp-0x28C],0xA` at
0x004A502A) only plays a sound and sets `+0x117C` to the nav submenu
(FUN_004a08e0.c lines 1359-1362). It issues no order and never reaches
DispatchMode, so the rig keeps its pick.

**The pick.** The nav slots 0x23..0x2C (FUN_004a08e0.c line 1255) end in
`BroadcastCommand(3, nav)` and `SelectNone` (lines 1270-1271; 0x004A4A75 and
0x004A4A80). The row checks all 35 bytes from 0x004A4A64 (a single match in
the image), and each redirect checks its E8 target (0x004A7050, 0x004A6D50).
SelectNone is redirected first and the pick only after it; the option is
available only when both are in. `NavPickHook`:

1. Not CMD_GO, the option off, or no picked rig in the selection: the stock
   BroadcastCommand.
2. Otherwise, for each commandable selected unit (the stock gate, vtable
   +0x38; FUN_004a7050.c lines 11-13):
   - not a picked rig: the stock per-unit `GameObject::SetCommand(3, nav)`
     0x004DBD60;
   - a picked rig whose picked entry is disabled: refused (the build menu
     disables what the team cannot afford);
   - otherwise `ConstructionRig::GetCommand(&navPos)` 0x0049D230 (thiscall,
     ret 4). It sets the drop matrix `+0x378` with the player's facing
     (`SetConstructionMatrix` 0x0049CF90, FUN_0049d230.c line 39; the height
     comes from the terrain), runs CanBuildHere 0x00466E50 (line 48: blocked
     cells, slope variance, overlap with buildings and turrets) and, for
     COMM/TURR/SHLD, requires a friendly power plant in range (lines 56-81).
     8 (CMD_DROPOFF, 0x0049D4E2) means valid; anything else is refused.
   - On 8: `GameObject::SetCommand(0x15 CMD_BUILD, &navPos, class, 0)`
     0x004DBE70. It builds the AiPath from the rig to the nav itself
     (FUN_004dbe70.c lines 26-37), so `where` is never 0. RigProcess drops a
     BUILD without one (FUN_0049dc90.c lines 64-74, `case 0x15`). This is
     the call the AI and Lua BuildAt use (1.5 `Units_SOrderConstruct`).
3. Any refusal plays `mnu_buzz.wav`, the stock "cannot drop here" click
   (FUN_004a08e0.c line 564), and logs (budgeted) the rig and the reason.
4. When rigs were refused and nothing else was ordered
   (`KeepSelectionAfterNavPick`), the SelectNone that follows is skipped, so
   the selection, pick included, survives and the player can pick another
   nav. Otherwise SelectNone runs as in stock.
5. Ping: a build pings the nav once as CMD_BUILD (yellow). With no build, the
   GO to the other units pings green, as the stock broadcast would.

**Facing.** The player's, as the stock hover quad shows it (GetCommand line
39). Navs carry an arbitrary yaw, so their own facing is not used.

**After the build.** SelectNone calls the rig's Deselect, which PRODMENU
forwards to ConstructionRig::Deselect 0x0049CCD0 (clears the ModeList active
slot), so the pick should be gone when the rig is selected again
(UNVERIFIED live). A rig that is reselected and given a new pick before it
starts building gets a new drop matrix from the hover query, as with a
stock drop (UNVERIFIED which placement wins).

**Affordability.** Refused while the picked entry is disabled. Whether the
rig's UpdateModeList refreshes the enabled bit while the rig stays selected,
and how Producer start handles a team that cannot pay when the rig arrives,
are UNVERIFIED.

**BZP caveat.** BZP's SBPAi.lua (lines 772-790) notes that a BUILD issued
while the rig was on GO "will not stop at its destination", and forces STOP
within 80 m. The cause is UNVERIFIED (BuildGoto 0x0049E3D0 stage logic, or a
stale current order); see checklist item 16.

**Multiplayer (UNVERIFIED live).** Only local rigs are ordered (never a
replica), and the stock human drop gives the same `SetCommand(where)` on the
owner, so no new packet is sent: 0x004DBE70 forwards to the network only
for a replica (FUN_004dbe70.c lines 40-42). Whether the drop matrix and
class reach the other machines before the building replicates is
UNVERIFIED; live-test host and client.

## Satellite follow (Shift+C)

`[Gameplay] RtsFollowCamera` (default OFF, Options > Gameplay > Satellite
Follow; key `RtsFollowCameraKey`, default C, used as Shift+C).

- **What it does.** In the satellite view, Shift+C follows the first
  selected own unit (never the piloted vehicle), else the player's own
  vehicle. Shift+C with another own unit selected first switches to it;
  Shift+C on the unit already followed, or with nothing selected while
  following, stops. Leaving the satellite view, or the unit dying or being
  removed (its handle no longer resolves), stops it; the pause menu, a shell
  screen or the editor only hold it. Mission load drops it. Rules:
  `FollowKeyTarget` and `ClassifyFollowTick` in
  `include/rts_commands_policy.h`.
- **How.** Each frame while following (`RunRtsCommandsPendingActions`, at
  frameStarted), the stock `OverView::SetObject(GameObject*)` (0x00588970,
  thiscall; bsim 0.9976 against BZ 1.5 `OverView::SetObject` 0x004D3167) is
  called on the global OverView (0x009C9170). It writes the object at +0x3C
  and copies its `GetPosition` (interface slot 0xC, `[obj+0x18]`) into the
  view centre at +0x44..+0x4C, which the satellite camera matrix
  (0x00588A40) reads; the stock satellite setter (0x0061BD20) makes the
  same call once on entry, through `OverView_SetObject(handle)` (0x00588BA0,
  called at 0x0061BDB6). The OverView pointer is not a raw address in the
  code: the `OverViewSetObjectByHandle` row pins that wrapper's bytes, the
  OverView is its `mov ecx, imm32` operand (+0x11), and its call (+0x15)
  must reach the separately guarded `OverViewSetObject` row, or the part
  stays stock and the option is marked unavailable. SetObject has no null
  check, so it is only called with an object `GetObj` just resolved, under
  SEH.
- **Key.** Taken only while the option is on and the satellite view is up
  (`IsSatelliteOverviewActive`: View_Record Current_View == 3). Plain C
  stays stock (`center_player` in the satellite view, input.map
  `+ program ControlMode`); Shift+C is swallowed only behind that gate, so
  it stays stock elsewhere (pitch_up has no Shift exclusion).
- **Multiplayer.** Local camera only on the player's own units; no packet,
  no gate.
- **UNVERIFIED live.** Whether the stock pan step runs before or after
  frameStarted (a one-frame lag or a visible tug against the mouse pan
  would show it), and whether `[obj+0x18]` slot 0x2C (stored at +0x38) has
  any side effect when called every frame.

## Command pings for unit-menu orders

`rts_markers.cpp` pings orders where `ControlPanel::BroadcastCommand` runs.
A unit-menu pick (Follow, Get Repair, Get Reload, Rescue, Recycle, and the
smart modes) goes through `DispatchMode` and the unit's `ExecuteMode`
instead, so `DispatchHook` snapshots each selected unit's pending order
(`GameObject +0xC8..+0xD7`: flag, what, who handle, path; FUN_004dbd60.c
lines 20-34) before the pick and, after it, calls
`NotifyRtsMarkersCommand(what, who)` once, for the first own unit whose
order changed and names a target object. The smart Defend-target pick
(`BroadcastHook`) skips the stock BroadcastCommand, so it calls the same
entry once. `RtsCommandPings` and the local-panel gate apply as for the
broadcast pings. An order without a target object (Hunt) gets no ping.

## Keys

- **Filters.** Keys are filtered as QuickSave does: a window-procedure
  subclass plus a `PeekMessageA` import hook. A latch swallows the
  autorepeats and the keyup of a swallowed keydown.
- **When they act.** Only in a live, interactive world: not in the pause
  menu, the shell, the map editor (`InputEditModeFlag`), or while a legacy
  text editor (in-mission chat, ally prompt) has focus
  (`LegacyTextEditorFocusLookup` 0x00823CE0, shared with the Ctrl+= HUD
  toggle as `HudVisibility::TextEditorFocused`; a failed bind or a fault
  counts as focused, so the key stays the game's). The world tick must have
  run in the last 500 ms. Ctrl and Alt chords are never taken.
- **Where they run.** The filter only queues the action. The actions change
  the selection (`SelectAdd` calls the object's OnSelect, vtable +0x20),
  the player's target and unit orders, so they run from
  `RunDeferredSceneMutations` at frameStarted, outside the render-queue
  traversal. Only while that drain is not installed do they run in the
  world render-queue tick, as the other drained features do.
- **Clashes.** A key equal to the Rally Point key is left to rally (rally
  wins). Rebinding refuses modifiers, digits, F1-F10, Space, Tab, Alt,
  Enter, Esc, the rally key, another RTS key, and, for the Shift actions, a
  Shift-only QuickSave chord. The other way round, rebinding the rally key
  refuses any RTS key, and rebinding QuickSave/QuickLoad refuses a chord an
  RTS filter takes (the plain key, or Shift+key for Shift+T and Shift+X).
  Binding a stock gamekey action to such a chord saves it with a warning
  that the RTS action takes it in missions.
- **Stock binds.** Stock binds X, Z, J and plain B to nothing (gamekey.map,
  input.map). F is pitch_down, which is why area select is on X. C is
  center_player in the satellite view, so follow takes only Shift+C.

## Live checklist (not yet run)

1. Ctrl+1 group of wingman + walker + APC + howitzer: Hunt, Follow Close and
   Defend show; Hunt moves only the wingman; the walker and APC keep their
   orders.
2. Damage one unit: Get Repair shows and goes only to that unit.
3. Shift+T cycles the target over the selection; T still targets ahead.
   B cycles the buildings, newest first.
4. X adds same-type units within 100 m; Shift+X within 200 m; it also works
   in satellite view.
5. Z holds; with Shift held the Defend entry reads Hold, and clicking it
   (or pressing its number) holds and deselects.
6. In multiplayer, Hold is inert and the rest work.
7. Open the in-mission chat line (and the ally prompt) and type B, X, Z and
   Shift+T: every letter reaches the text and no RTS action fires.
8. Unit-menu Follow, Get Repair and Recycle each draw one yellow ping on
   their target; the smart Defend-target pick draws one too.
9. B cycle order: with three buildings built in a known order, B visits
   them newest first and wraps around (review N2).
10. Shift plus the Defend entry's number key (Shift+digit) holds and
    deselects exactly like the Shift+click, and with `RtsHold = 1` it opens
    the stock submenu (review N8).
11. Rebinding: the rally key refuses B; QuickSave refuses Shift+X; binding a
    stock action to X saves with the RTS clash warning.
11a. Idle units: J selects one idle unit and repeated presses cycle; Shift+J
    selects all; with none idle it buzzes. With `RtsIdleUnitAlert = 1`, a
    unit finishing a move plays ping.wav at most every 5 s. In
    `openshim.log`, `idle state` lines show whether tugs and constructors
    read idle=0 while they work.

11d. Ammo and scrap alerts (`RtsAmmoAlert = 1`, `RtsScrapFullAlert = 1`,
    `RtsIdleUnitAlert = 0`, so the pass runs without the idle alert):
    as NSDF, let a wingman fire until under 5% ammo: `abetty5.wav` plays once
    and `ammo alert handle=... ammo=<cur>/<max>` is logged; note its words
    (UNVERIFIED). A second unit running dry inside 30 s stays silent. Reload
    the first unit and empty it again after 30 s: it alerts again. A unit
    that starts the mission empty, scavengers and tugs never alert. Collect
    scrap until full: `avrecyvn.wav` plays once with `scrap full alert`; spend
    some and refill inside 60 s: silent; after 60 s: it alerts. Start a
    mission with full scrap: silent. Repeat both as CCA (`sbetty5.wav`,
    `svrecyvn.wav`). With both options off, nothing plays. The `Baseline`
    line lists both options.

11c. Quick commands (`RtsQuickCommands = 1`, single player, NumLock on):
    select a group (F1-F7), press Numpad1: the units follow the player and
    one ping shows; Numpad2: they defend; lock a target, Numpad3: they
    attack it (check a wingman, a tank and a turret; note any that refuse in
    the log line; an ally or own-team target buzzes); Numpad5: they stop. The selection stays after each. With
    nothing selected, or Numpad3 with no target, the buzz plays. With the
    option off nothing happens. Rebind a row to another key and back; the
    ini holds `Numpad1`. In multiplayer the keys do nothing.
    `openshim.log` shows the `quick commands enabled=` line.

11e. Person orders (`RtsPersonOrders = 1`, single player): aim at an own
    soldier: the reticle offers Select; click: it is selected and the menu
    shows Go To, Follow Me, Attack, Defend. Go To a spot: it walks there.
    Aim at another pilot of yours on foot, select it and Go To
    an empty craft: it gets in on arrival. Follow Me with an empty craft
    nearby: it follows and does not get in. X over a soldier adds nearby
    soldiers; J picks idle ones; no idle alert plays for them. Option off or
    multiplayer: persons are not selectable. `openshim.log` shows the
    `person orders enabled=` line.

11f. Gun tower orders (`RtsGunTowerOrders = 1`, single player): aim at an
    own gun tower: the reticle offers Select; click: it is selected. Aim at
    an enemy in range: the reticle offers Attack; click: the tower fires on
    it. Repeat in the satellite view (click a tower, then right-click or
    click an enemy). After the target dies, does the tower pick its own
    targets again? A turret tank (avturr) still selects and attacks as
    before. An own tower out of power-plant range is not selectable;
    build a plant in range and it becomes selectable. Option off or
    multiplayer: towers are not selectable.
    `openshim.log` shows `gun tower orders enabled=` and two
    `TurretCraft ... slot ... hooked` lines. Person orders: click an own
    soldier in the satellite view: it is selected.

11b. Satellite follow (`RtsFollowCamera = 1`): enter satellite, select a
    moving unit, Shift+C: the view stays on it. Select another unit and
    Shift+C: the view switches. Shift+C again: it stops and the mouse pans
    as stock. With nothing selected, Shift+C follows the player. Exit the
    satellite view and re-enter: no follow. Kill the followed unit: the
    follow stops, no crash. Plain C still centres on the player; outside
    satellite, Shift+C is stock. `openshim.log` shows `follow camera on` /
    `off (...)` lines.

### Build at Nav (not yet run)

12. Select a rig and pick a building: Go To Nav reads "Build at Nav". With
    no pick, or with the option off, it reads "Go To Nav". The submenu opens
    as in stock.
13. Valid nav (flat, clear, in power range for a gun tower): the rig drives
    to the nav and builds there, facing the way the player faced when
    picking; the menu deselects; one yellow ping on the nav. Repeat with the
    number keys instead of the mouse.
14. Invalid navs, each refused with the buzz while the selection (and the
    pick) stays, and `openshim.log` names the reason: a steep slope; a nav on
    top of an existing building; a gun tower, Comm Bunker or shield away
    from any power plant.
15. Mixed selection (a rig with a pick plus two wingmen): the wingmen go to
    the nav and the rig builds. With an invalid nav the wingmen still go,
    the rig buzzes, and the selection clears (stock).
16. BZP caveat: order the rig on a long Go, then Build at Nav while it is
    still moving. Does it stop and build at the nav, or overshoot?
17. After the build, reselect the rig: which build-menu entry is active?
    Pick a building and Build at Nav again before the first one finishes.
18. Affordability: pick a building, spend the scrap elsewhere until its
    entry greys out, then Build at Nav: refused. Also check what happens
    when the scrap drops after the order but before the rig arrives.
19. Multiplayer, host and client: each player's rig builds at a nav; the
    building appears on both machines in the same place, with the same
    facing.
20. After a refused and an accepted Build at Nav, look around the player:
    does the stock placement quad stay drawn at the nav (the hover query
    moves it there) until the next hover? Also check that a refused query
    does not move the rig's later stock drop.

## 1.1.0.189 - service stay and AI siege

- Service stay (auto resupply): a non-deployed unit standing inside the
  shipped 50 m range of its team's supply depot (ammo) or repair depot / hangar
  (hull) is held there until hull and ammo are both at max, then its saved
  order resumes (see `include/service_stay_policy.h`). Deployed craft are
  excluded. Logs: `[RTS] service stay`, `[RTS] service filled`,
  `[RTS] service stay gave up`.
- AI siege (wishlist F2): idle AI howitzers shell the nearest remembered
  enemy structure from the ai_memory ledger; beyond 240 m they drive to a
  plan-validated firing position 200 m from it
  (`include/ai_siege_policy.h`). Logs: `[RTS] ai siege attack|move|no firing
  position`. Kill switch `OPENSHIM_DISABLE_AI_SIEGE`.

## 1.1.0.193 - AI expansion build orders (aiCore / full mode teams)

While an aiCore team (no native AI_Team object) holds 60% of its scrap cap or
more, an idle construction rig gets a BUILD order for the next building in the
team's interest - factory (up to 6), armory (up to 2), silo (up to 6),
barracks (up to 6) - at a site its GetCommand accepts around the base.
Rides `[Gameplay] AiCommander`; kill switch `OPENSHIM_DISABLE_AI_EXPAND`;
logs `[RTS] ai expand ...`.
