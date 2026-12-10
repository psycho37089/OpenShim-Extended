// unlimited_minelayer_mines.cpp
// BZR Open Shim - minelayer mine field: lift the per-run placement cap.
//
// LayMinesTask::NextPosition (0x00512660 on GOG/Steam 2.2.301) generates the
// placement positions of one minefield: a spiral around the spot the lay run
// started from, 5 positions per ring, ring radius += radiusInc (60 m default),
// the angular step rescaled by (oldRadius/newRadius) so spacing stays even.
// The run ends when the position counter reaches the [MinelayerClass]
// mineCount field (default 15 = three rings):
//
//   005126a0  8B 4D C4   mov ecx,[ebp-0x3C]   ; idx = counter (before increment)
//   005126a3  3B 4D D0   cmp ecx,[ebp-0x30]   ; vs mineCount
//   005126a6  75 07      jne  <continue>      ; taken while idx != mineCount
//   005126a8  32 C0      xor  al,al           ; idx == mineCount: return false
//   005126aa  E9 .. .. .. jmp  <return>
//
// Once the generator reports exhausted, firing again restarts the pattern at
// the same origin (angle 0, radius 60 m) and the new mine spawns on top of the
// run's first mine, so the old one is removed - the "it destroys the first one
// it did" behaviour.
//
// [SinglePlayer] UnlimitedMinelayerMines = 1 turns the `jne` into a `jmp`, so
// the generator never takes the exhausted return: the spiral keeps growing
// outward one ring (five placements, +radiusInc) at a time, and a run only
// ends when the 3x3 terrain-uniformity check at 0x0058FD90 rejects 64
// candidate positions in a row. Off, or in a network game, the stock bytes go
// back before anything can depend on them.

#include "bzr_hooks.h"
#include "hook_engine.h"
#include "bzr_hooks_internal.h"
#include "bzr_options_ui.h"
#include "patcher.h"
#include "shim_log.h"

#include <cstdint>

namespace BZROpenShim
{
    namespace Hooks
    {
        // Offset of the exhausting branch inside LayMinesTask::NextPosition.
        static constexpr uint32_t kGateOffset = 0x46;
        static constexpr uint8_t kGateStock[2] = { 0x75, 0x07 };   // jne <continue>
        static constexpr uint8_t kGatePatched[2] = { 0xEB, 0x07 }; // jmp <continue>

        static uintptr_t g_MineGateAddr = 0;
        static bool g_MineCfgInitialized = false;
        static bool g_MineEnabled = false;     // openshim.ini / settings row
        static bool g_MinePatchActive = false; // what the bytes currently say

        static bool MinelayerMineCapBound()
        {
            static const bool bound = [] {
                uint32_t fn = 0;
                const HookEngine::EngineRow rows[] = {
                    { "LayMinesTaskNextPosition", &fn },
                };
                if (!HookEngine::BindEngineRows("Unlimited minelayer mines", rows))
                    return false;
                g_MineGateAddr = fn + kGateOffset;
                // A re-resolve with the patch already in place must not read as
                // "not applied", or the network-game revert would be skipped.
                g_MinePatchActive = ExpectedBytesMatchAt(g_MineGateAddr, kGatePatched, sizeof(kGatePatched));
                if (!g_MinePatchActive &&
                    !ExpectedBytesMatchAt(g_MineGateAddr, kGateStock, sizeof(kGateStock)))
                {
                    Log(L"[MINECAP] Gate bytes are neither stock nor patched; standing down\n");
                    return false;
                }
                return true;
            }();
            return bound;
        }

        // Multiplayer gate: also writes the stock bytes back in a network game,
        // since peers run the stock cap and the sim must match.
        void RefreshUnlimitedMinelayerMinesState()
        {
            const bool wantActive = g_MineEnabled && IsSinglePlayerSession();
            if (!wantActive && !g_MinePatchActive)
                return;
            if (!MinelayerMineCapBound())
                return;
            if (wantActive == g_MinePatchActive)
                return;
            if (!WritePatchBytes(g_MineGateAddr, wantActive ? kGatePatched : kGateStock, sizeof(kGateStock)))
                return;
            g_MinePatchActive = wantActive;
            Log(L"[MINECAP] Minelayer placement cap %hs (%hs)\n",
                wantActive ? "lifted" : "restored to stock (15 positions)",
                wantActive ? "single-player" : "disabled or network game");
        }

        void InitializeUnlimitedMinelayerMinesConfig()
        {
            if (g_MineCfgInitialized)
                return;
            g_MineCfgInitialized = true;
            bool cfg = false;
            g_MineEnabled = TryGetUserConfigBool(kUserConfigSinglePlayerSection, "UnlimitedMinelayerMines", cfg) && cfg;
            Log(L"[MINECAP] Unlimited minelayer mines baseline=%hs (SP-only)\n",
                g_MineEnabled ? "on" : "off");
            RefreshUnlimitedMinelayerMinesState();
        }

        void ReloadUnlimitedMinelayerMinesConfig()
        {
            g_MineCfgInitialized = false;
            InitializeUnlimitedMinelayerMinesConfig();
        }
    }
}
