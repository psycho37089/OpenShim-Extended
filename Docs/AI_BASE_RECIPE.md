# AI base recipe - modelled on the player's own base (1.1.0.315)

Live comparison taken from the running game (pid 31796, skirmish on multst11,
AI mode Advanced/full, difficulty Very Easy, ~36 min into the match) with
`tools/live_army_probe.py` + `base_compare.py`: every deployed building of
team 1 (player, NSDF) and team 2 (AI, CCA) with its distance from the team's
Recycler.

## Comparison at the probe moment

| Building | Player (team 1, 117 objects) | AI (team 2, 21 objects) |
|---|---|---|
| Recycler | 1 | 1 |
| Factory (needs a geyser) | 4 - 74, 160, 233, 269 m | 2 - 60, 206 m |
| Armory (needs a geyser) | 1 - 226 m | 1 - 265 m |
| Power plant (anywhere, 250 m radius) | 4 - 215..355 m | 1 - 70 m |
| Barracks | 5 in a row, 17-21 m apart, 375..394 m | 0 |
| Comm tower | 1 - 179 m | 0 |
| Repair depot (hangar) | 1 - 142 m | 0 |
| Supply depot | 1 - 140 m | 0 |
| Gun towers | 18 - 109..463 m | 0 |
| Silos | 0 | 0 |
| Core-building spacing (nearest neighbour) | 10..141 m (median 63) | 36..46 m |
| Mobile: constructors / scavengers / howitzers / turret tanks | 2 / 4 / 13 / 17 | 0 / 0 / 0 / 7 |

Notes from the data:
- Factories and the armory stand ON geysers (the ODFs carry `blockedGeyserMsg`;
  the engine refuses them off a geyser). The player's four factories and the
  armory sit exactly on four geysers; two of the four power plants do too, the
  other two stand free (power plant has no geyser rule, `powerRadius = 250`).
- The player's support ring is wide: supply 140 m, repair 142 m, comm 179 m,
  powers 215-355 m, barracks row 375-394 m out from the Recycler.
- The player had no silos; the AI's silos (up to 6) were the shim's own add-on.

## What the AI now builds (both Dynamic and Advanced)

Implemented in `src/patches/rts_commands.cpp` (`ScanAiRichBuild` /
`ScanAiRichUnits`, gated by `Hooks::SkirmishTeamUsesAiHelpers`, i.e. skirmish
AI teams in Dynamic (units) and Advanced (full) - never Basic/aip):

| Item | Before | Now (player recipe) |
|---|---|---|
| Gun towers (`kExpandMaxTurrets`) | 60 | 18 |
| Base belt towers (`kBaseBeltTowers`) | 16 | 10 (leaves room for outpost belts inside the 18) |
| Barracks (`kExpandMaxBarracks`) | 4 | 5 |
| Power plants (`kExpandMaxPowers`) | 1 | 4 |
| Silos (`kExpandMaxSilos`) | 6 | 2 |
| Factories (`kRichMaxFactories`) | 6 | 4 |
| Armories (`kRichMaxArmories`) | 3 | 1 |
| Comm / supply / repair depot | 1 each | 1 each (unchanged) |

Placement distances now follow the player's layout - the base ring search
(`kRingR`: 36, 52, 68, 84, 100, 116, 134, 152, 175, 200, 230, 265, 305, 350 m)
starts at a per-kind ring instead of always at 36 m:

| Kind | First ring tried | Player distance |
|---|---|---|
| Supply depot / repair depot | 116 m (index 5) | 140 / 142 m |
| Comm tower | 175 m (index 8) | 179 m |
| Power plant | 230 m (index 10) | 215..355 m |
| Barracks (no outpost site) | 265 m (index 11) | 375..394 m row |
| Silo (scrap-pile site exists) | 152 m (index 7) | scrap piles only |
| Gun towers | belt 84/102 m, outpost belts, corridor | 109..463 m all round |

Outpost-first rules stay: a new barracks beside an outlying factory/armory
(26/40/56 m), a gun-tower belt around every outpost (4 towers, 18-54 m rings),
factory/armory placed on free geysers via the Recycler.


## Unit recipe (1.1.0.316) - the player's own army is the baseline

Live census taken in the same match (pid 31796, ~45 min in; `units_compare.py`,
same probe as the buildings):

| Unit | Player (team 1) | AI (team 2) |
|---|---|---|
| Turret tank (`avturr` / `svturr`) | 19 | 9 |
| Howitzer (`avartl` / `svartl`) | 13 | 0 |
| Tank (`avtank` / `svtank`) | 1 | 1 |
| Light tank (`svltnk`) | - | 4 |
| Scout (`svfigh`) | - | 1 |
| Walker (`svwalk`) | - | 2 |
| APC (`svapc`) | - | 6 |
| Scavenger | 4 | 3 |
| Constructor | 2 | 1 |
| Gun towers (`abtowe`) | 20 | 0 |
| Combat units total | 33 (19 + 13 + 1) | 23 |

Rule implemented in `src/patches/rts_commands.cpp` (`ScanAiRichUnits`, the
factory production pick):

- Every pass counts the human player's units and each AI team's own units by
  stem (`vturr`, `vartl`, `vtank`, `vwalk`, `vltnk`, `vrckt`, `vfigh`, `vapc`).
- **Dynamic (units)**: the picker only chooses a stem whose own count is below
  **2 x the player's count** for that stem, and stops ordering when every stem
  is at its target - the AI army is double yours, in your mix.
- **Advanced (full)**: the same 2 x targets are served first, then the picker
  falls back to the previous mixed rotation (all stems, round-robin), so
  Advanced keeps everything it had and more.
- A missing class or a stem the player does not field simply stays at target 0
  (Dynamic) / is served by the Advanced rotation.


## Scavengers (1.1.0.317) - more of them, and guarded

User: "have the AI build more scavengers i dont want it to starve for scrap.
apply it to both modes. the defenses should keep the scavengers safe".

- `resources/cr/CRSkirmish.lua` (`Activate`, right after `ApplyNeutralStrategy`)
  - scavenger floor of **8** on the neutral profile for every aiCore team, in
    both modes: `scavengerCount` 4 -> 8, `unitCaps.scavenger` 5 -> 8 (table
    copied before the edit - the Medium table is shared), `minScavengers` >= 4.
    In Advanced (full) the existing `minScavengers = scavengerCount` line then
    makes it 8 as well (economy before turrets/scouts).
- `src/patches/rts_commands.cpp` (`ScanAiRichUnits`)
  - own scavengers are collected in the census (`Role::Scavenger`, up to 16);
  - the Recycler builds the scavenger (`avrecy.odf` buildItem1 = `avscav`,
    `scrapCost = 4`) whenever the team holds fewer than `kAiScavengerTarget`
    (8), before any Factory/Armory order in the same pass (1.5 s spacing,
    log `[RTS] ai unit team N: recycler 0x.. build svscav ... (scav k/8)`);
  - guard: a hostile craft within `kScavDefendRadius` (120 m) of one of the
    team's scavengers is attacked by the nearest 2 idle combat units (6 s
    cooldown, log `[RTS] scav defend team N: ...`); deployed turrets and gun
    towers fire on their own range; the earlier ScavengerThreatAvoidance
    retreat (100 m) still pulls the scavenger out.


## Deployables hold their post, extra offensive units guard the scavengers (1.1.0.318)

User: "have offensive units do the job anything that deploys like howitzers and
turrets need to stay in place and only move when there are no enemies.
offensive extra offensive units should defend scavengers".

- `enemiesPresent = AiMemory::Count(team, now, 60 s) > 0` in `ScanAiRichUnits`.
- Spread pass (undeployed turret tanks / howitzers to the ring): both move
  paths (ring GoTo, crowded step-out) are skipped while `enemiesPresent`; the
  on-ring DEPLOY (29) still runs. Deployed turrets keep their pin; deployed
  howitzers only attack (ScanAiSiege `deployed` path).
- `ScanAiSiege`: the standoff drive (GoTo firing position) is skipped while
  `AiMemory::Count(team, now, 60 s) > 0`; the attack order from where the
  howitzer stands still fires from range.
- Wave reserve: `reserve = unitCount > kScavGuardReserve (4) ? 4 : 0` - the 4
  idle combat units nearest the base centroid stay behind the wave and are the
  scavenger guard pool; the 1.1.0.317 guard picks its 2 attackers from that
  pool (nearest to the threat first).
