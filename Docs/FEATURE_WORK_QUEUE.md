# BZR OpenShim work queue (recorded 2026-11-17, updated 2026-11-18)

Standing: merge as you go (squash + auto-merge after local CI, a live test for native/gameplay changes, and a fresh-eyes review). New options default OFF.

Live tests still owed: `Docs/LIVE_TEST_BACKLOG.md`.

## Done
- **5. Build queue** (`[Gameplay] RtsBuildQueue`). Branch `agent/rts-build-queue`, worktree `GIT\BZR-OpenShim-buildqueue`, commit 87ffa19a9 (amended), rebased on main 153c9bae6.
  - PR #898, MERGED.
- **12. Remove the name/flag panels from the MP lobby:** PR #896, MERGED.

## In review
- **6. Follow camera** (`[Gameplay] RtsFollowCamera`, Shift+C in satellite). Branch `agent/follow-camera`, PR #900, built in a cloud session: Linux CTest green, both engine rows byte-checked against the GOG 2.2.301 exe, Win32 build left to CI. **Needs the live test** (`Docs/RTS_COMMANDS.md`, checklist 11b) before merge.
- **7. Radar order pings** (`[Gameplay] RtsRadarPings`). Branch `agent/radar-order-pings`, stacked on #900. Needs the live test (`Docs/RTS_MARKERS.md`).
8. **FPS quick-commands** (`[Gameplay] RtsQuickCommands`, Numpad 1/2/3/5). Branch `agent/fps-quick-commands`, stacked on #903. Needs the live test (`Docs/RTS_COMMANDS.md`).

## Waiting (in order)
9. **Loadout presets:** research. Handed to Copilot, see `Docs/COPILOT_BRIEF_LOADOUT_PRESETS.md`.
10. **Tread texture scroll.**
11. **Walker free-turning head:** M0 done, M1 implemented (`Docs/WALKER_FREE_HEAD.md`); next the M1 live test, then M2 (leg pose, relaxation, shared helpers).

## New ideas (added 2026-11-18, not yet scoped)

Scoping notes are first impressions only; each needs its own research pass before it is ordered into the list above.

13. **Nightingale repair vehicle class.** Choose to drop ammo or repair separately; moves so it does not use its own pods; native UI. Possibly a deploy mode that services vehicles in a radius, as described in the ROTBD interview. Open design question: infinite supply, or a finite ammo/repair pool. *Scope:* a new vehicle class (like the tracked-vehicle work in `Docs/TRACKED_VEHICLES.md`) plus a command-menu or native UI entry; needs ODF keys and research on the stock pod/APC drop paths.
14. **Daywrecker counterplay.**
    - Own AI can defend against an incoming DW. Today, ordering units onto one gives "Go To" or "Defend", and even a direct attack order on a falling DW does not fire effectively.
    - Find why AI cannot hit vertically falling targets (lead/aim solve, pitch limits, or target filtering) and see whether it can be improved.
    - Enemy AI reacts to a DW in a radius, like person-class detection, so the player cannot freely drop DWs on it.
    - ODF key for the pod drop rate (for example, faster-falling DWs).
    - Hook the DW class so Lua (or other code) can spawn one without it exploding at once. Today an Armory deploy is the only natural way into the world, and it falls to its target.
    *Scope:* several separate pieces. Prior work: `Docs/Archive/2026/MP_DAYWRECKER_ARMORY_COLLISION_20261027.md` and `DAYWRECKER_RECEIVER_LIFETIME_INVESTIGATION_20261007.md`. Aim research overlaps `TurretAimPitch` and the cannon-lead work. AI changes are balance-changing, so they are single player only.
15. **Co-op briefing.** Some way to pull up the briefing after a co-op map has loaded: a native pause-style screen before mission simulation starts. *Scope:* builds on `Docs/BRIEFING_PAGES.md` (SP pre-launch screen) and the MP pre-lobby work (`Docs/MP_PRELOBBY_DESIGN.md`); the hold-before-sim part needs MP sync research.
16. **BZ lore tabs.** Units and relics, unlocked to match campaign progress; native UI menu. *Scope:* mostly content plus native UI (`Docs/NATIVE_UI_FRAMEWORK.md`); unlock state from campaign progress needs a source (career stats or CR's campaign manifest, `Docs/CAMPAIGN_MANIFEST_ID.md`). The lore text likely belongs in CR.
17. **Custom tank skins.** Assign camo patterns to the player's tank. *Scope:* renderer/material work; check the enhanced material ownership rules (`Docs/ENHANCED_RENDERER_MATERIAL_OWNERSHIP.md`) and how a per-entity material clone would replicate (local-only first).
18. **Unit loadout presets: native UI.** For example, offered when selecting the Recycler/Factory or the Armory. *Scope:* follows item 9's research (`Docs/LOADOUT_PRESETS_RESEARCH.md`): Lua can own the preset table, the native part adds the UI.

## New ideas (added 2026-12-12, not yet scoped)

24. **Auto resupply from the Armory** (user, 2026-12-12: "can you have it automatically place ammo on units that are depleted or half health or ammo? or have units that have no ammo automatically seek it"). Depleted own units get Get Repair / Get Reload without the player selecting each one.
    - *Mechanics (shipped data + `Docs/NIGHTINGALE_RESEARCH.md`)*: the menu modes 5/6 map to `CMD_GET_REPAIR` / `CMD_GET_RELOAD`; the unit's process then commands the team's Armory (team slot 3) to launch a pod, and the ArmoryProcess builds + catapults it. Pods: `apammo` (500 ammo) / `aprepa` (1000 hull), `scrapCost = 1` each, Armory must be deployed, idle and the team must hold the scrap (`CanSendRepair/Reload` gates). No stock BZ98 unit auto-issues the order - only the player's menu pick does; the no-Armory fallback (a unit drives to an `'RKIT'` pod within 30 m) is stock.
    - *Design (proposed)*: a scan in the existing 250 ms RTS alert pass (already reads per-unit ammo via `HudFadeGetAmmo/MaxAmmo`, already has `IsIdle` and a 512-entry tracker) issues mode 5/6 through the unit's own `ExecuteMode` (the same call the menu's DispatchMode makes) for **idle** own units below a threshold, when the team has a deployed Armory. Dials: Auto Reload (off / empty / below 25% / below 50%), Auto Repair (off / below 25% / 50% / 75%). Per-unit re-issue cooldown so a busy or scrap-starved Armory cannot churn orders. Player team first; AI teams in the same pass only after a live test (today AI units never reload). Stock pod/service code untouched; stock scrap cost paid. SP only, like the other gameplay options.
    - *Open*: whether a unit mid-Defend (a held position) may be interrupted for a reload - v1 skips non-idle units.
    - *Sibling*: the Nightingale MRU (item 13) covers the mobile variant; this one is Armory-only and much cheaper (no new class).

25. **Instant Action AI v2 - a player-like opponent with difficulty profiles** (user, 2026-12-12: "how smart can we make the AI? in easy they only built 1 structure because we made it. we need to make the ai make its own choices and have it build and send out units. like a player would. but is it possible to scale it based on difficulty").
    - *Current state*: stock IA = `inst01.aip` via `Inst01Mission`; its wants top out at 6 of anything, so the stock plan alone never produces a base like a player builds. The native-skirmish layer (ACTIVE_PATCHES "Native skirmish") already spawns the AI Recycler, feeds scrap/pilots and assigns the plan; its per-AI difficulty rows scale **starting** scrap 0.5x-2x (Very Easy halves it - part of the "one structure" report; a map with few scrap pools compounds it). CR's `aiCore` (Lua) already proves a scripted commander works in this engine (`units`/`full` modes); without CR the plan runs alone.
    - *Design (three tiers, smallest first)*: **T1 provisioning + profiles** - make the plan actually run everywhere, add per-difficulty behaviour profiles that never starve the AI (scale tempo/aggression, not viability), per-difficulty and per-team plan amount multipliers (extends `AIPlanScale` to a difficulty table), and author skirmish `.aip` plans for all four factions (CCA/BV have none - the same gap the native-skirmish row notes). **T2 commander layer** - our own strategic scheduler over the stock APIs we already own (`SetCommand`/`StartBuild`/`TeamFirstEmptySlot`/credit resync/auto-supply): build order (power, factory, scavengers, defense, offense), scavenger dispatch and expansion to geysers, attack groups with composition and timing, retreat-to-repair (auto resupply already does the service), reinforcement. Native skeleton + data config, or Lua like CR; decide after a spike. **T3 micro** - target selection, squad focus fire (partly shipped), loadout presets (items 9/18).
    - *Difficulty*: first-class per-level profile - economy (start scrap, scav tempo), build tempo (order spacing, concurrent builders), aggression (wave interval/size/target pick), composition (heavies early only on high), micro toggles (retreat on/off). Difficulty must never reduce the AI to a single building again; it changes pressure, not existence. The stock `difficultySetting` formulas (BuildScrapCost 0x004E1B90 / Craft::DamageAlloc adjustments, enemy scale 0.5-2.0) are not fully documented - measure live before defining profiles.
    - *Scope*: single player only (balance-changing); does not touch MP; uses the same AI-side machinery for every AI team.
    - *Open*: native vs Lua split; engine scheduler vs our own goal scoring; whether profiles ship as Options rows (Gameplay page) or ini tables.
    - *Design doc (draft, 2026-12-12)*: `Docs/AI_INSTANT_ACTION_V2_DESIGN.md` - requirements, commander architecture (provisioning / commander / micro), needs-based construction, intent model, difficulty profiles table, milestones M0-M5.

## Fixes found in the 1.0.0.81 release (added 2026-11-23)

Do these before the "Waiting (in order)" list.

19. **DONE (CR #591, Workshop hotfix 2026-11-23).** The writer was CR's `OpenShimInstaller.lua`. It checked only the old ini and patches paths, so migrated installs read as UPDATE_REQUIRED, re-staged the suite every session, and copied the default ini payload to the root. Original note: **Find what writes a default root `openshim.ini`.** On GOG, a complete 410-key file holding only default values appeared in the game root at 21:37 on 2026-11-23. That was after 1.0.0.81 had moved the real file to `openshim\openshim.ini`. Suspects: the release stress harness (before the fix in CR #590), or a game code path that still writes the root file (EnvConfig fallback, the updater, the options writer). Find the writer from the `[LAYOUT]` log lines and a clean upgrade from 1.0.0.80. If it is the game, make it write only `Layout::OpenShimIniPath()`.
20. **DONE (#986).** `Layout::MergeRootIni` merges a root ini into `openshim\openshim.ini` (missing keys only) and retires it as `.root-merged`; unit-tested in `layout_migration_tests`. Original note: **Merge, don't ignore, a root ini when both files exist** (`include/openshim_layout.h`). Today the root file is ignored: `MigrateEntry` logs a `[LAYOUT] WARNING` only when the sizes differ, else a plain `kept` line. Put the merge in the `OpenShimIniPath()` path or a new helper, not in `MigrateEntry`, which also moves `patches.json` and other files. Copy into `openshim\openshim.ini` only the keys it lacks (never overwrite an existing value), then move the root file to `openshim\openshim.ini.root-merged` so it is merged once and nothing is left in the root. Log each copied key. Unit-test both-exist, sub-only and root-only.
21. DONE (#987): the switch is session-only; a saved `Server` is not applied or overwritten while it is given (a saved LAN entry for the same host still selects no-auth LAN). **`/bzrserver` + Continue saves `Server=Custom` to the ini.** A one-off launch option becomes permanent. Decide whether that is intended. If not, keep the launch value for that session only.
22. DONE (#987): `reverse_engineering/Test-CommunityServerLive.ps1`. **Community-server live fixture.** It must set `[Network] Server=Custom` before launch (the Steam Custom arm first contacted Rebellion's server because of a saved `Server=Rebellion`), and refuse to run unless the platform is signed in (Steam, or Galaxy for GOG).
23. DONE (#987; GOG Custom and switch arms passed with Galaxy signed in): **Re-run the GOG community-server arms** (Custom and `/bzrserver`) with Galaxy signed in. Only the Steam arms passed for 1.0.0.81.

## Cleanup still owed
- None (the orderqueue, buildqueue and oc-research worktree folders were confirmed gone on 2026-11-23).
