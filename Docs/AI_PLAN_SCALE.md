# AI plan scale (`[Gameplay] AIPlanScale`)

Single-player only, `1` = stock. Multiplies the AI's own construction plan
amounts, so the enemy's goals can sit past ten exactly like the player's
extended caps allow.

Options > Gameplay > **OpenShim Features** has the row (Off 1x / 2x / 3x / 4x / 5x;
changing it applies to the live plan).

## The engine never capped the AI

The "ten of any permanent building type" rule is a **player-team** rule, not an
engine rule. Two proofs from the released Redux 2.2.301 decompile:

- `TeamHasFreeSlot` (`FUN_00464140`, 0x00464140) starts with
  `if (team != userTeam) return true;` — every team that is not the local
  player's team short-circuits **before** `Team::FirstEmptySlot` is consulted.
- The AI's construction orders (`FUN_00690df0`) only append to a 40-node queue
  (`teamAI+0x26C`, stride 0x14). No slot check, no count check.

So the AI could always exceed ten; nothing forbids it.

## What actually limits the enemy: its plan data

The AI's wants come from the shipped `.aip` files (`inst01.aip` for Instant
Action, `misnNN.aip` for campaign missions). Census of all 41 shipped plans
(207 construction entries):

| File | Class | Amount |
|---|---|---|
| `inst01.aip` / `misn05.aip` | `svturr` | 6 |
| `misn10b.aip` | `svfigh` | 6 |
| `misn13a.aip` | `svtk13` | 6 |
| `misns8d.aip` | `bvra8` | 6 |
| everything else | | ≤ 5 |

The largest amount anywhere is six, so the AI never came near the limit the
shim lifts.

## What this patch does

`AIPlanScale = N` multiplies:

- **type 0 (NUMBER_TO_HAVE)** goals, read by `FUN_006912b0` at sub-entry `+4`;
- **type 1 (NUMBER_TO_BUILD)** goals, read by `FUN_00691390` at sub-entry `+8`;

in the per-team account table at `teamAI+0xB4` (32 priority levels; each level
`{int count; Entry* entries}`, entry stride `0x10`, goal sub-lists stride
`0xC`). Amounts of **1** are unique items (a Recycler) and keep their count;
**ratio** entries (types 2 and 3, `FUN_00691660`/`FUN_00691450`) are
expressions, not counts, and are left alone.

With `AIPlanScale = 3`, Instant Action's plan becomes: 18 gun towers, 15
scavengers, 12 fighters, 15 tanks, 1 minelayer, 1 factory.

Scaling is applied in place once per amount address: the original value is
remembered, and every later pass rewrites `orig * scale`, so repeated ticks and
a `SetAIP` rebuild that reuses an address cannot compound. A new mission's
`AiTeamTable` pointer resets the remembered set.

## Log

```
[AIPLAN] AI plan scale x3 (active; single-player; .aip NUMBER_TO_HAVE/NUMBER_TO_BUILD amounts >= 2)
[AIPLAN] AI plan scaled x3: 5 plan amount(s) raised (unique amounts of 1 kept, ratio entries untouched; single-player)
```

If the amounts are not visible in the log, the flag is off (`1`), the game is
in a network session, or no AI team exists yet.

## Open question (verify live)

The AI's structures past ten still have to be *placed* by the AI; the engine's
`TeamHasFreeSlot` waves AI teams through, but whether the AI's building
placement tolerates the team slot array being full (a slotless AI structure,
exactly like the player's overflow structures) is not yet observed in a live
session. Test: Instant Action with `AIPlanScale = 3`, watch the enemy build
gun towers past ten and read `[UNITPAGE]`/arena counts per team.
