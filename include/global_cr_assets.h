// global_cr_assets.h
// BZR Open Shim - opt-in: expose Campaign Reimagined's fixed visual, model,
// rig, collision, and audio assets (Option B) across all single-player content
// (and multiplayer only when MpGateLiftActive() is true), without leaking CR
// ODFs, missions, scripts, or text.
//
// Copyright (C) 2026 BZR Open Shim contributors
// SPDX-License-Identifier: MIT

#pragma once

#include <string>

namespace BZROpenShim
{
    namespace Hooks
    {
        void InitializeGlobalCrAssetsConfig();
        void ReloadGlobalCrAssetsConfig();
        bool IsGlobalCrAssetsEnabled();
        // CR found, skirmish scripts on and the VFS hook installed: CR's
        // CRSkirmish.lua (aiCore) will run on an offline multst load.
        bool AreSkirmishScriptsServed();
        // Skirmish on and the VFS hook installed (with or without CR): the
        // per-faction build plans skirm_<av|sv|cv|bv>.aip, embedded in this
        // DLL, are served on single-player loads.
        bool AreSkirmishAipsServed();
        // 1.1.0.197: true when the running skirmish mission spawned `team` as
        // an Advanced (full) AI team that CR's aiCore drives (no native .aip
        // plan). rts_commands' expansion builder only orders those teams.
        bool SkirmishTeamUsesAiCore(int team);
        // 1.1.0.278: true for Dynamic (Units) and Advanced (Full) AI teams -
        // the teams the shim's AI helpers (production, towers, defence
        // priority, line defence, wave attack) drive. Basic (Aip) excluded.
        bool SkirmishTeamUsesAiHelpers(int team);
        // The folder those plans are served from (empty when not served). It
        // also holds the skirmish debriefs skirmw.des / skirml.des, which
        // exist from the first rebuild so the index has them; Skirmish
        // rewrites them with the game's numbers right before the mission ends.
        std::string SkirmishServedDirNarrow();
        // The mounted Campaign Reimagined content folder (empty when not
        // found). The shell's Ogre material set comes from BZ_ASSETS only, so
        // a caller that shows CR meshes needs this to parse CR's own
        // *.material scripts.
        std::string CrRootDirNarrow();
    }
}
