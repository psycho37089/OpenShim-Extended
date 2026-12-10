# Team regeneration (`[Gameplay] PilotRegen` / `ScrapRegen`)

Single player only. Both resources regenerate over time toward the engine's
own limits; both sides of a match (player and AI) are served.

| Row (Options > Gameplay > OpenShim Features) | Key | Default |
|---|---|---|
| Pilot Regen | `[Gameplay] PilotRegen` | 0 (off) |
| Scrap Regen | `[Gameplay] ScrapRegen` | 0 (off) |

Tuning rows on the same page (click to step; the same keys are in the ini). Both dials share one shape - seconds per one unit, per source:

| Row | Key | Dial |
|---|---|---|
| Pilot Regen Speed | `PilotRegenSeconds` | 5 / 10 / 15 / 20 / 30 / 45 / 60 s per pilot per barracks |
| Scrap Regen Speed | `ScrapRegenSeconds` | 5 / 10 / 15 / 20 / 30 / 45 / 60 s per one scrap per geyser |
| Scrap Regen Range | `ScrapRegenGeyserRadius` | 30 / 45 / 60 / 90 / 120 m |

## Pilots

`team+0x174` is `curPilot`, `team+0x178` is `maxPilot` (Team layout from
FUN_005e0da0, the team state reader that names the same fields `curPilot` /
`maxPilot`; getters 0x005E1220 / 0x005E1190). The engine recomputes
`maxPilot` from the team's recycler and barracks — the same 10 + 5-per-barracks
rule `service_depot.cpp` reads through `Team::FindSlot`.

Rate: **one pilot per `PilotRegenSeconds` per barracks**, fractional and
accumulated per team. 1 barracks = 1 pilot / 20 s; 6 barracks = 1 pilot every
3.3 s. Every add is clamped at `maxPilot`, so the pool stops at the limit the
HUD shows as `x/y`.

The engine's own add function (FUN_005e11b0) is only
`*(team+0x174) = min(cur+delta, max)` plus a zero-pilot alert for negative
deltas, so the regeneration writes the field with the same clamp; no alert path
is involved.

## Scrap

Scrap goes through `Team::AddScrap` (0x005E1010): it clamps at `team+0x170`
(`maxScrap`) and feeds the AI credit ledger (`FUN_006a3730`), which is why the
regeneration does not write the field: an AI team would otherwise see scrap it
cannot spend. That entry is **detoured by the co-op resource module**
(`coop_production_sharing.cpp`, which owns its stock prologue), so the row
guard reads as a mismatch once that module installs — the feature calls the
module's exported `CoopProductionAddScrap` instead. If that is unavailable it
falls back to a clamped field write and logs that the AI ledger is not
notified.

Each geyser **in use** by a team adds one scrap every `ScrapRegenSeconds` seconds
(default 20 s, the same steps as the pilot dial; several geysers add in parallel).
"Geysers in use" is counted from the world: geyser map objects (the ODF file is
`eggeizr1`, and the gameplay class label is `geyser`; `inst01.bzn` places 10) that
have one of the team's **recyclers,
factories or armories** (classLabel `recycler` / `factory` / `armory`) within
`ScrapRegenGeyserRadius` metres. Scavengers deliberately do not feed the
regeneration — they harvest exactly as stock. That proximity rule is an
**estimate**, not engine state (the engine keeps no per-geyser owner); change
the radius if the working distance differs in play.

## Log

```
[REGEN] pilot regen on (20 s per pilot per barracks), scrap regen on (2.0 scrap/s per geyser in use, 60 m)
[REGEN] area scan: 10 geyser(s), 3 recycler/factory/armory source(s) live
[REGEN] team 1 pilots 6 -> 7 (max 20, 2 barracks)
[REGEN] team 2 scrap 84 -> 86 (1 geyser(s) in use, cap 2000)
```

The scan line is logged once per session (first pass). Pilot/scrap credit lines
share an 8-line budget each; the live counters are authoritative.

## Verification checklist

- Instant Action with both switches on: pilots tick up while a barracks stands
  and stop at the max; scrap rises while a scavenger works a geyser and stops
  at the cap.
- The enemy team regenerates the same way (watch `[REGEN] team 2 ...` lines and
  the AI's base growth).
- Off switch: no `[REGEN]` credit lines.
