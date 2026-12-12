// persistent_mines.cpp
// BZR Open Shim - mine fields: stop the stock 300-second self-destruct.
//
// Both the 1998 data and Redux ship [MineClass] lifeSpan = 300 in proxmine.odf
// (boltmine.odf uses 1e30), and Mine::Simulate counts the remaining life down
// at [this+0x238]. When it reaches zero the expiry branch runs:
//
//   005114a6  F3 0F 10 05 98 24 8A 00   movss xmm0,[0.0]
//   005114ae  0F 2F 81 38 02 00 00      comiss xmm0,[ecx+0x238]   ; 0.0 vs remaining
//   005114b5  72 69                     jb  <continue>            ; lifetime left
//   (fall through)  call 0x571C40 ... expiry handling
//   00511520  <continue>                ; normal simulate
//
// [SinglePlayer] PersistentMines = 1 turns the `jb` into a `jmp`, so a mine
// whose lifetime ran out takes the normal continuation instead of the expiry
// path: mines never self-destruct (they still explode on proximity). Existing
// mines are covered immediately, and every mine a save restores is covered on
// the first simulated frame. Stock bytes go back for every stock run: off,
// network game.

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
        // Offset of the expiry branch inside Mine::Simulate.
        static constexpr uint32_t kGateOffset = 0x55;
        static constexpr uint8_t kGateStock[2] = { 0x72, 0x69 };   // jb <continue>
        static constexpr uint8_t kGatePatched[2] = { 0xEB, 0x69 }; // jmp <continue>

        static uintptr_t g_MineLifeGateAddr = 0;
        static bool g_PersistentMinesCfgInitialized = false;
        static bool g_PersistentMinesEnabled = false; // openshim.ini / settings row
        static bool g_PersistentMinesPatchActive = false;

        static bool PersistentMinesBound()
        {
            static const bool bound = [] {
                uint32_t fn = 0;
                const HookEngine::EngineRow rows[] = {
                    { "MineSimulateLifeGate", &fn },
                };
                if (!HookEngine::BindEngineRows("Persistent mine fields", rows))
                    return false;
                g_MineLifeGateAddr = fn + kGateOffset;
                g_PersistentMinesPatchActive = ExpectedBytesMatchAt(g_MineLifeGateAddr, kGatePatched, sizeof(kGatePatched));
                if (!g_PersistentMinesPatchActive &&
                    !ExpectedBytesMatchAt(g_MineLifeGateAddr, kGateStock, sizeof(kGateStock)))
                {
                    Log(L"[MINELIFE] Gate bytes are neither stock nor patched; standing down\n");
                    return false;
                }
                return true;
            }();
            return bound;
        }

        // Multiplayer gate: also writes the stock bytes back in a network game,
        // since peers run the stock lifetime and the sim must match.
        void RefreshPersistentMinesState()
        {
            const bool wantActive = g_PersistentMinesEnabled && IsSinglePlayerSession();
            if (!wantActive && !g_PersistentMinesPatchActive)
                return;
            if (!PersistentMinesBound())
                return;
            if (wantActive == g_PersistentMinesPatchActive)
                return;
            if (!WritePatchBytes(g_MineLifeGateAddr, wantActive ? kGatePatched : kGateStock, sizeof(kGateStock)))
                return;
            g_PersistentMinesPatchActive = wantActive;
            Log(L"[MINELIFE] Mine self-destruct %hs (%hs)\n",
                wantActive ? "disabled - fields persist" : "restored to stock (300 s)",
                wantActive ? "single-player" : "disabled or network game");
        }

        void InitializePersistentMinesConfig()
        {
            if (g_PersistentMinesCfgInitialized)
                return;
            g_PersistentMinesCfgInitialized = true;
            bool cfg = false;
            g_PersistentMinesEnabled = TryGetUserConfigBool(kUserConfigSinglePlayerSection, "PersistentMines", cfg) && cfg;
            Log(L"[MINELIFE] Persistent mine fields baseline=%hs (SP-only)\n",
                g_PersistentMinesEnabled ? "on" : "off");
            RefreshPersistentMinesState();
        }

        void ReloadPersistentMinesConfig()
        {
            g_PersistentMinesCfgInitialized = false;
            InitializePersistentMinesConfig();
        }
    }
}
