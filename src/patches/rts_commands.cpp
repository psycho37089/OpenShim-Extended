// rts_commands.cpp
// BZR Open Shim - RTS command extras for the stock unit command menu.
//
//   [Gameplay] RtsRemoteTarget (default OFF)
//     * Shift+T (RtsRemoteTargetKey) sets the player's target to a selected
//       own unit without touching the selection; each press moves to the next
//       selected unit. Stock T (frontal_target) never sees the press.
//     * B (RtsBuildingCycleKey) cycles the target through the player's
//       buildings (Recycler, Factory and Armory included), newest first.
//   [Gameplay] RtsSmartCommandMenu (default OFF)
//     * A mixed selection (a Ctrl+1 group of wingmen, walkers, APCs,
//       howitzers) keeps Hunt, Follow Close (Formation) and Defend in the
//       menu; each is sent only to the units whose own menu offers it.
//   [Gameplay] RtsSmartRepairReload (default OFF)
//     * Get Repair / Get Reload show when any selected unit needs them and
//       go only to the units that do.
//   [Gameplay] RtsAreaSelect (default OFF)
//     * X (RtsAreaSelectKey) adds the player's units of the same family as
//       the reticle object (else the first selected unit) within 100 m;
//       Shift+X within 200 m.
//   [Gameplay] RtsHold (default 0 off; 1 key only; 2 key and Shift menu)
//     * Z (RtsHoldKey) gives the selected units that have a Defend entry
//       Defend(0) plus the native hold. With Shift held the Defend entry
//       reads "Hold" and choosing it does the same. Single player only, like
//       the native hold it uses (ai_native_orders.cpp SetAiHold).
//   [Gameplay] RtsQuickCommands (default OFF)
//     * Numpad 1/2/3/5 (RtsQuickFollowKey / DefendKey / AttackKey / StopKey)
//       order the selected own units: Follow and Defend the player's vehicle,
//       Attack the player's current target (GameObject +0x21C), Stop. The
//       selection is kept. Single player only, like Hold. Needs NumLock on.
//   [Gameplay] RtsBuildAtNav (default OFF)
//     * With a building picked on a selected Construction Rig, the Go To
//       Nav entry reads "Build at Nav"; picking a nav validates the spot
//       with the rig's own GetCommand and gives BUILD there (refused rigs
//       buzz, and an all-refused pick keeps the selection). Other selected
//       units get the stock GO. Local rigs only.
//   Idle units (key: always on once its rows bind)
//     * J (RtsIdleUnitKey) selects the next idle own unit (ascending handle
//       order, one per press); Shift+J selects all of them up to the
//       selection capacity. mnu_buzz when none is idle.
//   [Gameplay] RtsIdleUnitAlert (default OFF)
//     * One short stock sound when an own unit goes from busy to idle, at
//       most once per 5 s, never for a unit's first observed state.
//     * Idle = current and pending command `what` both 0 or 2 (CMD_STOP).
//   [Gameplay] RtsAmmoAlert (default OFF)
//     * The stock "out of ammo" voice line (abetty5/sbetty5 by nation) when
//       an own armed unit drops under 5% ammo, at most once per 30 s.
//   [Gameplay] RtsScrapFullAlert (default OFF)
//     * The stock "scrap full" voice line (avrecyvn/svrecyvn by nation) when
//       the team's scrap reaches its maximum (30+), at most once per 60 s.
//   [Gameplay] RtsFollowCamera (default OFF)
//     * In the satellite view, Shift+C (RtsFollowCameraKey) keeps the view
//       centred on the first selected own unit (else the player's vehicle);
//       Shift+C again stops. Leaving the satellite view or the unit dying
//       stops it too. Each frame calls the stock OverView::SetObject
//       (0x00588970) on the overview, the call the satellite setter makes
//       once on entry. Local camera only; works in multiplayer.
// Rules: include/rts_commands_policy.h. Evidence and limits:
// Docs/RTS_COMMANDS.md. Every address is a scripts/patches.json row; each
// part binds its own rows and stays stock (option marked unavailable) when
// they do not match. Orders go through the stock per-unit calls the menu
// itself uses (ExecuteMode, GameObject::SetCommand), never AI state.
#include "ai_memory.h"
#include "ai_siege_policy.h"
#include "ai_commander_policy.h"
#include "ai_placement_policy.h"
#include "service_stay_policy.h"

#include "bzr_hooks_internal.h"
#include "bzr_options_ui.h"
#include "engine_globals.h"
#include "game_state.h"
#include "hook_engine.h"
#include "hud_visibility.h"
#include "iat_patch.h"
#include "mru_class.h"
#include "mru_class_policy.h"
#include "openshim_l10n_text.h"
#include "patcher.h"
#include "quicksave.h"
#include "quicksave_key_policy.h"
#include "pathing_awareness_policy.h"
#include "rts_commands_policy.h"
#include "rts_markers.h"
#include "rts_placement.h"
#include "scene_mutation_drain.h"
#include "shim_log.h"

#include <Windows.h>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>

using BZROpenShim::L10n::ShimText;

namespace BZROpenShim::Hooks
{
    namespace
    {
        namespace Policy = RtsCommandsPolicy;
        namespace PPath = PathingAwarenessPolicy;

        using FnGetObj = void*(__cdecl*)(uint32_t handle);
        using FnGivePower = bool(__thiscall*)(void*, void*);
        using FnGetHandle = uint32_t(__thiscall*)(void* obj);
        using FnCanCommand = bool(__thiscall*)(void* obj);
        using FnExecuteMode = bool(__thiscall*)(void* obj, int mode);
        using FnIntersect = void(__thiscall*)(void* merged, const void* other);
        // Carrier::GetSelected (0x00417F90, row Carrier::GetSelected): the
        // ModeList's active-slot getter, [this+0x30]. ControlPanel::Render's
        // pick computation calls it on the merged list after the merge.
        using FnGetSelected = int(__thiscall*)(void* merged);
        using FnDispatchMode = bool(__thiscall*)(void* panel, int mode);
        using FnBroadcastObj = void(__thiscall*)(void* panel, int what, void* target);
        using FnSetCommandObj = void(__thiscall*)(void* obj, int what, void* target);
        using FnSetCommand = void(__thiscall*)(void* obj, int what);
        // GameObject::EnemyP(GameObject*) (row GameObjectEnemyP).
        using FnEnemyP = bool(__thiscall*)(void* self, void* other);
        using FnSetTarget = void(__thiscall*)(void* obj, void* target);
        using FnSelectAdd = void(__thiscall*)(void* panel, void* obj);
        using FnSelectNone = void(__thiscall*)(void* panel);
        // The HUD getters contextual_hud.cpp binds: HudFadeGetTeam (cdecl, the
        // local Team*), and the thiscall GameObject / Team value getters.
        using FnGetLocalTeam = void*(__cdecl*)();
        using FnGetValue = uint32_t(__thiscall*)(void* self);
        using FnGetFloat = float(__thiscall*)(void* self);
        using FnLocalize = const char*(__cdecl*)(const char* section, const char* key);
        using FnPlaySound = int(__cdecl*)(const char* filename, uint32_t, uint32_t, uint32_t);
        using FnGetPosition = const float*(__thiscall*)(void* entity);
        using FnRigGetCommand = int(__thiscall*)(void* rig, const float* pos);
        // OverView::SetObject(GameObject* complete): copies the object's
        // position into the view centre (+0x44) the satellite camera matrix
        // reads (FUN_00588a40). No null check: callers pass a live object.
        using FnOverViewSetObject = void(__thiscall*)(void* overview, void* obj);
        using FnSetCommandWhere = void(__thiscall*)(void* obj, int what, const float* where, uint32_t paramLow,
                                                    uint32_t paramHigh);
        // Person orders: the object-aim GetCommand (0x0045BBE0, thiscall ret
        // 4, ecx = 0x0091553F), GetEmptyVehicle (0x004641C0, cdecl, 3 args)
        // and the shared empty GameObject method in Person's slot 23.
        using FnObjectAimGetCommand = int(__thiscall*)(void* self, void* target);
        using FnGetEmptyVehicle = void*(__cdecl*)(void* owner, const float* rangeSq, void* exclude);
        using FnThisVoid = void(__thiscall*)(void* self);

        // ControlPanel fields (FUN_004a7140, FUN_004a6c70; ControlPanelGlobal row).
        constexpr size_t kSelectListOffset = 0x1C;
        constexpr size_t kSelectNumOffset = 0x188;
        // ControlPanel currentItem (FUN_004a08e0; -1 = the root category
        // panel) and mode_select[0..9], inside the HudFadeCommandInputs
        // block (cmd_click at +0; 1/2/3 = the category keys).
        constexpr size_t kCurrentItemOffset = 0x117C;
        constexpr size_t kModeSelectOffset = 0x8;
        // The merged unit menu ControlPanel::Render builds (FUN_004a08e0 line 798).
        constexpr size_t kMergedModeListOffset = 0x113C;
        // GameObject +0x1A4: its ModeList (FUN_0049f430, GameObjectGetModeList row).
        constexpr size_t kModeListOffset = 0x1A4;
        constexpr size_t kCanCommandSlot = 14;  // vtable +0x38 (FUN_004a7140 line 13)
        // vtable +0x34: GetCommand(target) on the first selected unit (GetCommand
        // 0x0045BBE0 at 0x0045BC19).
        constexpr size_t kObjectGetCommandSlot = 13;
        constexpr size_t kExecuteModeSlot = 11; // vtable +0x2C (FUN_004a7140 line 15)
        constexpr size_t kPositionSlot = 3;     // Entity at +0x18, vtable +0xC
        constexpr size_t kEntityOffset = 0x18;
        // GameObject's pending order, as GameObject::SetCommand writes it:
        // +0xC8 = 0, +0xCC = what, +0xD0 = who's handle (0 without one),
        // +0xD4 = a freshly built path object (FUN_004dbd60 lines 20-34;
        // FUN_004dbce0 lines 8-11 for the who-less form). Read only, to
        // see which order a unit-menu pick gave (the ping below).
        constexpr size_t kPendingOrderOffset = 0xC8;
        // Reticle (ReticleGlobal): +0xA8 VECTOR_3D* ground hit, +0xAC the
        // GameObject* under the reticle; both zero when nothing is picked
        // (Reticle::Simulate FUN_005ba560 lines 150-179).
        constexpr size_t kReticleGroundPosOffset = 0xA8;
        constexpr size_t kReticleObjectOffset = 0xAC;
        // GameObject +0x174: the team id (the offset the object census
        // reads); used to bind an armory to the units it serves.
        constexpr size_t kObjectTeamOffset = 0x174;
        // GameObject world position (GOG Redux 2.2.301; same offsets as
        // service_depot.cpp kObjPosXOffset..Z).
        constexpr size_t kObjectPosXOffset = 0x108;
        constexpr size_t kObjectPosYOffset = 0x10C;
        constexpr size_t kObjectPosZOffset = 0x110;
        // AiCommand 3 = go to a ground position: the same call the producer
        // rally feature makes for a rally move (producer_rally_points.cpp,
        // g_FnSetCommand(obj, kCmdGo, pos, 1u, 0u) with kCmdGo = 3).
        constexpr int kCmdGoToPosition = 3;
        // A craft's deploy state sits at +0x228 (the same field the producer
        // mode-0 menus test for == 0); 2 while deployed. ai_odf_tuning.cpp
        // reads the same pair for its howitzer fixes.
        constexpr size_t kCraftDeployState = 0x228;
        constexpr int32_t kDeployed = 2;
        // The current command record sits at GameObject +0xA8 (what at +0x04,
        // who at +0x08; pending at +0xC8/+0xCC/+0xD0) - the offsets the Lua
        // GetCurrentCommand / GetCurrentWho natives read
        // (Docs/DAYWRECKER_AI_DEFENCE_RESEARCH.md, FUN_005cb5c0/b5f0).
        constexpr size_t kCurCmdWhatOffset = 0xAC;
        constexpr size_t kCurCmdWhoOffset = 0xB0;
        // A captured order older than this is dropped un-restored.
        constexpr ULONGLONG kResumeTimeoutMs = 120ull * 1000ull;
        // GameObject +0xF8 (GameObjectClass*), +0x178 (teamSlot; -1 while the
        // unit holds no team slot) and class +0x13C/+0x140 (categoryMin/Max).
        // A unit of a paged category (offense 5-14, defense 15-24, utility
        // 25-34 — unit_page_swap.cpp kRanges) carries teamSlot -1 while it is
        // parked off page by [Gameplay] ExtendedUnitCap or was built with its
        // range full. Stock GetCommand 0x0045BBE0 refuses teamSlot < 0 at
        // 0x0045BC48 (FUN_0045bbe0.c line 23 `jl`), the same refusal a
        // slotless person meets (FUN_0045bbe0.c lines 23-26).
        constexpr size_t kObjectClassOffset = 0xF8;
        constexpr size_t kTeamSlotOffset = 0x178;
        constexpr size_t kClassMinSlotOffset = 0x13C;
        constexpr size_t kClassMaxSlotOffset = 0x140;
        // Call-site rows: the E8 is this far into each row.
        constexpr uint32_t kMergeCallOffset = 0xD;
        constexpr uint32_t kMergePickCallOffset = 0xC; // Carrier::GetSelected call, 0x004A2E46
        constexpr uint32_t kDispatchCallOffset = 0xD;
        constexpr uint32_t kDefendClickCallOffset = 0x14;
        constexpr uint32_t kDefendClickResumeOffset = 0x9C; // the row's `jmp` target, 0x004A5141
        constexpr uint32_t kBroadcastCallOffset = 0xF;
        constexpr uint32_t kLabelCallOffset = 0x13;
        constexpr uint32_t kNavPickCallOffset = 0x11;       // BroadcastCommand, 0x004A4A75
        constexpr uint32_t kNavPickSelectNoneOffset = 0x1C; // SelectNone, 0x004A4A80
        constexpr uint32_t kPersonReticleCallOffset = 0xC;  // object-aim GetCommand, 0x005BA9F3
        constexpr uint32_t kPersonDoWaitCallOffset = 0xC;   // GetEmptyVehicle, 0x005A4559
        constexpr uint32_t kOverViewSelectCallOffset = 0x6; // OverView click GetCommand, 0x00588574
        constexpr uint32_t kBoxSlotCallOffset = 0x3;       // SelectArea slot getter, 0x004A6B88
        constexpr size_t kMenuModeOffset = 0x6C;           // PathDisplay menu mode (0 = root console)
        constexpr uint32_t kDrawMenuBarCallOffset = 0x6;   // PathDisplay::Render -> DrawMenuBar, 0x00594E6E
        // GameObject fields CanCommand 0x004DBC80 tests (bytes 0x004DBC8A-
        // 0x004DBCC7): [obj+0xF4]+0x14 flags (0x200 refuses), +0xFC the AI
        // process (null refuses), +0xA8 the current command record's first
        // word (non-zero refuses; RtsPlacement::kCurrentRecordOffset), and
        // the record's what at +0xAC.
        constexpr size_t kCanCommandFlagsPtrOffset = 0xF4;
        constexpr size_t kCanCommandFlagsOffset = 0x14;
        constexpr int kCanCommandRefuseFlag = 0x200;
        // TurretCraft +0x2C0: the power source (a power plant, null when
        // unpowered), refreshed every tick by FUN_005F0750 (ClosestPower
        // 0x005CA740, stored at 0x005F078D) and tested by Simulate at
        // 0x005F0DBC (row TurretCraftSimulatePowerTest).
        constexpr uintptr_t kTowerPowerSourceOffset = 0x2C0;
        // GameObject::aiProcess (GameObject +0xFC, GetAIProcess 0x0045BDF0).
        constexpr uintptr_t kAiProcessOffset = 0xFC;
        // Person vtable slot 23 (+0x5C, 0x00885688): UpdateModeList, the
        // shared empty method 0x00417C60 on Person (mru_class.cpp uses the
        // same slot on HoverCraft).
        constexpr size_t kUpdateModeListSlot = 23;
        // ControlPanel +0x1170: its pick mode, 0 when no menu pick is armed
        // (FUN_004a7370; FUN_0045bbe0.c line 18 requires 0 to select).
        constexpr size_t kPanelModeOffset = 0x1170;
        // DistributedObject +0x68: 2 for a remote replica (FUN_004b9830). The
        // DistributedObject base sits at GameObject +0x18, so GameObject +0x80
        // (as kGoObjectTypeOffset in producer_rally_points.cpp).
        constexpr size_t kOwnershipOffset = 0x18 + 0x68;
        // ConstructionRig: +0x228 must be 0 for GetCommand (0x0049D251);
        // +0x370 the drop class SetActiveMode stores (FUN_0049d0e0 line 13).
        constexpr size_t kRigBusyOffset = 0x228;
        constexpr size_t kRigDropClassOffset = 0x370;
        constexpr int kMaxInstallAttempts = 40;
        constexpr size_t kMaxObjects = 4096;
        constexpr ULONGLONG kTickFreshMs = 500;
        constexpr const char* kClickSound = "mnu_clik.wav";
        // The stock "cannot build here" click (FUN_004a08e0.c line 564, a
        // CMD_NO_DROPOFF hover; push at 0x004A1E6F).
        constexpr const char* kRefuseSound = "mnu_buzz.wav";
        // The idle-unit alert: stock bzone.zfs holds ping.wav (listed with the
        // BZ98R toolkit's ZFSReader on the GOG 2.2.301 install, read-only).
        constexpr const char* kIdleAlertSound = "ping.wav";
        // Airborne-person engagement: per-unit re-order cooldown and the
        // scan's person scratch bound.
        constexpr ULONGLONG kAirborneEngageCooldownMs = 5000;
        constexpr int kAirborneMaxPersons = 128;
        // Pilot behavior (user, 2026-12-20): per-pilot re-order cooldown and
        // the reach/arrival radii. Both radii are ESTIMATES - stock has no
        // such mechanic; engagement range mirrors the airborne scan's 150 m
        // estimate, the arrival radius is where a pilot counts as home (the
        // recycler area collects pilots).
        constexpr ULONGLONG kPilotOrderCooldownMs = 6000;
        constexpr double kPilotEngageRangeSq = 150.0 * 150.0;
        constexpr double kPilotBaseRadiusSq = 40.0 * 40.0;
        // Deployed-howitzer auto-fire: re-order cooldown (the gun's own
        // shotDelay gates the volleys).
        // Kept short: the gun's own shotDelay (ghartill 5.0 s) is the real
        // rate limiter; the pass only has to notice when it may fire again.
        constexpr ULONGLONG kHowitzerReengageCooldownMs = 2000;
        // Hunt keeper: re-issue the Hunt order while a remembered unit idles
        // (per-unit throttle).
        constexpr ULONGLONG kHuntResumeCooldownMs = 4000;
        // 1.1.0.199: a stuck Hunter with a hostile structure this close takes
        // an explicit attack order on it (stock Hunt only looks for craft).
        constexpr float kHuntHoverBuildingRange = 150.0f;
        constexpr ULONGLONG kIdleScanIntervalMs = 250;

        // Shared rows.
        uint32_t g_ControlPanelAddr = 0;
        uint32_t g_ControlPanelVtableAddr = 0;
        uint32_t g_GetObjAddr = 0;
        uint32_t g_GetModeListAddr = 0;
        uint32_t g_EditModeFlagAddr = 0;
        // HudFadeCommandInputs data block (cmd_click .. menu_back);
        // mode_select lives at +kModeSelectOffset.
        uint32_t g_CmdInputsBaseAddr = 0;
        uint32_t g_ObjectListGlobal = 0;
        // Menu parts.
        uint32_t g_MergeRowAddr = 0;
        uint32_t g_MergePickRowAddr = 0;
        uint32_t g_GetSelectedAddr = 0;
        uint32_t g_IntersectAddr = 0;
        uint32_t g_DispatchRowAddr = 0;
        uint32_t g_DispatchAddr = 0;
        uint32_t g_BroadcastRowAddr = 0;
        uint32_t g_BroadcastObjAddr = 0;
        uint32_t g_SetCommandObjAddr = 0;
        // Targets / area select / hold.
        uint32_t g_SetTargetAddr = 0;
        uint32_t g_SelectAddAddr = 0;
        uint32_t g_SelectNoneAddr = 0;
        uint32_t g_ReticleAddr = 0;
        uint32_t g_SetCommandAddr = 0;
        uint32_t g_EnemyPAddr = 0;
        uint32_t g_DefendClickRowAddr = 0;
        uint32_t g_LabelRowAddr = 0;
        uint32_t g_LocalizeAddr = 0;
        // Read by the naked thunks.
        uint32_t g_PlaySoundAddr = 0;
        uint32_t g_DefendClickResumeAddr = 0;
        // Build at Nav (its own copies: a failed bind zeroes every out).
        uint32_t g_NavPickRowAddr = 0;
        uint32_t g_NavBroadcastObjAddr = 0;
        uint32_t g_NavSetCommandObjAddr = 0;
        uint32_t g_NavSetCommandWhereAddr = 0;
        uint32_t g_NavSelectNoneAddr = 0;
        uint32_t g_RigVtableAddr = 0;
        uint32_t g_RigGetCommandAddr = 0;
        // Idle units (its own copies of the select/sound rows).
        uint32_t g_IdleSelectAddAddr = 0;
        uint32_t g_IdleSelectNoneAddr = 0;
        // Ammo-out and scrap-full alerts (its own copies of the HUD getter rows
        // contextual_hud.cpp binds).
        uint32_t g_AlertGetAmmoAddr = 0;
        uint32_t g_AlertGetHealthAddr = 0;
        uint32_t g_AlertMaxHealthAddr = 0;
        uint32_t g_AlertMaxAmmoAddr = 0;
        uint32_t g_AlertGetTeamAddr = 0;
        uint32_t g_AlertGetScrapAddr = 0;
        uint32_t g_AlertGetMaxScrapAddr = 0;
        // Follow camera.
        uint32_t g_OverViewSetObjectRowAddr = 0; // OverView_SetObject(handle) wrapper
        uint32_t g_OverViewSetObjectAddr = 0;
        uint32_t g_OverViewAddr = 0; // the global OverView, read from the wrapper
        // Person orders.
        uint32_t g_PersonVtableAddr = 0;
        uint32_t g_PersonEmptyFnAddr = 0; // GameObjectDeselect: the shared empty method
        uint32_t g_PersonReticleRowAddr = 0;
        uint32_t g_PersonDoWaitRowAddr = 0;
        uint32_t g_OverViewSelectRowAddr = 0; // OverView click GetCommand (persons and gun towers)
        uint32_t g_BoxSlotRowAddr = 0;        // ControlPanel::SelectArea slot-getter call (satellite drag box)
        uint32_t g_DrawMenuBarRowAddr = 0;    // PathDisplay::DrawMenuBar call (console menu keys)
        // Gun tower orders.
        uint32_t g_TowerVtableAddr = 0;
        uint32_t g_TowerGetCommandSlotAddr = 0;
        uint32_t g_TowerCanCommandSlotAddr = 0;
        uint32_t g_TowerCraftGetCommandAddr = 0;
        uint32_t g_TowerPowerTestAddr = 0; // guard only: pins kTowerPowerSourceOffset

        FnGetObj g_FnGetObj = nullptr;
        uint32_t g_HealthGivePowerAddr = 0;
        uint32_t g_AmmoGivePowerAddr = 0;
        FnGivePower g_FnHealthGivePower = nullptr;
        FnGivePower g_FnAmmoGivePower = nullptr;
        FnIntersect g_FnIntersect = nullptr;
        FnGetSelected g_FnGetSelected = nullptr;
        FnDispatchMode g_FnDispatch = nullptr;
        FnBroadcastObj g_FnBroadcastObj = nullptr;
        FnSetCommandObj g_FnSetCommandObj = nullptr;
        FnSetCommand g_FnSetCommand = nullptr;
        FnEnemyP g_FnEnemyP = nullptr;
        FnSetTarget g_FnSetTarget = nullptr;
        FnSelectAdd g_FnSelectAdd = nullptr;
        FnSelectNone g_FnSelectNone = nullptr;
        FnLocalize g_FnLocalize = nullptr;
        FnPlaySound g_FnPlaySound = nullptr;
        FnBroadcastObj g_FnNavBroadcastObj = nullptr;
        FnSetCommandObj g_FnNavSetCommandObj = nullptr;
        FnSetCommandWhere g_FnNavSetCommandWhere = nullptr;
        FnSelectNone g_FnNavSelectNone = nullptr;
        FnRigGetCommand g_FnRigGetCommand = nullptr;
        FnOverViewSetObject g_FnOverViewSetObject = nullptr;
        FnGetValue g_FnGetAmmo = nullptr;
        FnGetValue g_FnMaxAmmo = nullptr;
        FnGetLocalTeam g_FnGetTeam = nullptr;
        FnGetValue g_FnGetScrap = nullptr;
        FnGetValue g_FnGetMaxScrap = nullptr;
        FnGetFloat g_FnGetHealth = nullptr;
        FnGetFloat g_FnMaxHealth = nullptr;
        FnObjectAimGetCommand g_FnObjectAimGetCommand = nullptr;
        FnGetValue g_FnBoxSlotGetter = nullptr; // GameObject team-slot getter (0x0045BBA0)
        FnGetEmptyVehicle g_FnGetEmptyVehicle = nullptr;
        // Airborne-person engagement (Terrain::FloorQuery cdecl; the ally
        // test is the engine's own object-vs-object thiscall).
        // Terrain::FloorQuery returns the surface normal as a 12-byte Vec3
        // (NOT an int; the identity note in patches.json is explicit). A
        // 4-byte out param would let the engine scribble on the stack.
        struct FloorNormal
        {
            float x;
            float y;
            float z;
        };
        using FnFloorQuery = void(__cdecl*)(int ignore, double x, double y, double z, float* floorY,
                                            FloorNormal* normal, void** floorObject);
        using FnIsAlly = uint8_t(__thiscall*)(void* self, void* other);
        FnFloorQuery g_FnFloorQuery = nullptr;
        FnIsAlly g_FnIsAlly = nullptr;
        volatile long g_AirborneEngageLogBudget = 64;
        volatile long g_PilotLogBudget = 64;
        FnThisVoid g_FnPersonUpdateModeList = nullptr;
        FnThisVoid g_FnDrawMenuBar = nullptr; // PathDisplay::DrawMenuBar (thiscall void)
        FnCanCommand g_FnTowerCanCommand = nullptr;           // stock TurretCraft slot 14, 0x004DBC80
        FnObjectAimGetCommand g_FnTowerGetCommand = nullptr;  // stock TurretCraft slot 13, 0x00435A40
        FnObjectAimGetCommand g_FnCraftGetCommand = nullptr;  // Craft::GetCommand 0x004AE110

        // Config ([Gameplay]); main thread.
        bool g_ConfigRead = false;
        bool g_TargetEnabled = false;
        bool g_SmartMenuEnabled = false;
        bool g_SmartRepairEnabled = false;
        bool g_AreaEnabled = false;
        int g_HoldMode = Policy::kHoldOff;
        bool g_BuildNavEnabled = false;
        bool g_IdleAlertEnabled = false;
        bool g_AirborneEngageEnabled = false;
        bool g_PilotOrdersEnabled = false;
        bool g_HowitzerAutoFireEnabled = false;
        bool g_HuntKeeperEnabled = false;
        // Last player command dispatch (command-menu / DEFEND picks). Lets the
        // hunt keeper tell the player's Stop from the engine ending a blocked
        // hunt with one (2026-12-21).
        ULONGLONG g_PlayerCmdMs = 0;
        bool g_HuntBuildingsEnabled = false;
        std::atomic<bool> g_HuntBuildingsActive{ false };
        bool g_AiExpandEnabled = false;
        std::atomic<bool> g_AiExpandActive{ false };
        bool g_AmmoAlertEnabled = false;
        bool g_ScrapAlertEnabled = false;
        bool g_FollowEnabled = false;
        bool g_QuickEnabled = false;
        bool g_PersonOrdersEnabled = false;
        bool g_GunTowerOrdersEnabled = false;

        // Part readiness (patch thread, then read-only).
        bool g_SharedReady = false;
        bool g_MergeReady = false;
        bool g_MergePickReady = false;
        bool g_DispatchReady = false;
        bool g_BroadcastReady = false;
        bool g_TargetReady = false;
        bool g_AreaReady = false;
        bool g_HoldKeyReady = false;
        bool g_HoldClickReady = false;
        bool g_LabelReady = false;
        bool g_NavSelectNoneReady = false;
        bool g_NavPickReady = false;
        bool g_IdleReady = false;
        bool g_AlertsReady = false; // the ammo-out and scrap-full getters
        bool g_FollowReady = false;
        bool g_PersonMenuReady = false;    // Person slot 23
        bool g_PersonReticleReady = false; // reticle GetCommand call
        bool g_PersonDoWaitReady = false;  // DoWait GetEmptyVehicle call
        bool g_OverViewSelectReady = false; // OverView click GetCommand call (persons and gun towers)
        bool g_BoxSlotReady = false;        // SelectArea slot-getter call (satellite drag box)
        bool g_DrawMenuBarReady = false;    // PathDisplay::DrawMenuBar call (console menu keys)
        bool g_TowerCanCommandReady = false; // TurretCraft slot 14
        bool g_TowerGetCommandReady = false; // TurretCraft slot 13

        // Live state.
        std::atomic<unsigned> g_SmartMask{ 0 }; // Policy::SmartSet bits in force
        std::atomic<bool> g_TargetActive{ false };
        std::atomic<bool> g_AreaActive{ false };
        std::atomic<bool> g_HoldKeyActive{ false };
        std::atomic<bool> g_QuickKeyActive{ false };
        std::atomic<bool> g_HoldMenuActive{ false };
        std::atomic<bool> g_BuildNavActive{ false };
        std::atomic<bool> g_IdleKeyActive{ false };
        std::atomic<bool> g_IdleAlertActive{ false };
        std::atomic<bool> g_AirborneEngageActive{ false };
        std::atomic<bool> g_PilotOrdersActive{ false };
        std::atomic<bool> g_HowitzerAutoFireActive{ false };
        std::atomic<bool> g_HuntKeeperActive{ false };
        std::atomic<bool> g_AmmoAlertActive{ false };
        std::atomic<bool> g_ScrapAlertActive{ false };
        std::atomic<bool> g_AutoResupplyActive{ false };
        std::atomic<bool> g_ResupplyResetPending{ false };
        std::atomic<int> g_AutoResupplyLevel{ 0 }; // [Gameplay] RtsAutoResupply 0..3
        std::atomic<bool> g_FollowActive{ false };
        std::atomic<bool> g_PersonOrdersActive{ false };
        std::atomic<bool> g_GunTowerOrdersActive{ false };
        std::atomic<bool> g_IdleResetPending{ false };
        std::atomic<bool> g_AmmoResetPending{ false };
        std::atomic<bool> g_ScrapResetPending{ false };
        std::atomic<bool> g_IdlePickResetPending{ false };
        // Set by the nav-pick hook for the SelectNone call that follows it
        // (same Render frame, game thread).
        bool g_SkipNavSelectNone = false;
        std::atomic<ULONGLONG> g_LastTickMs{ 0 };
        // Actions queued by the key filter (main thread) for the tick.
        std::atomic<bool> g_PendingRemoteTarget{ false };
        std::atomic<bool> g_PendingBuilding{ false };
        std::atomic<int> g_PendingArea{ 0 }; // 1: 100 m, 2: 200 m
        std::atomic<bool> g_PendingHold{ false };
        std::atomic<unsigned> g_PendingQuick{ 0 }; // bit per quick KeyId
        std::atomic<int> g_PendingIdle{ 0 }; // 1: next idle unit, 2: all idle units
        std::atomic<bool> g_PendingFollow{ false };
        std::atomic<bool> g_FollowResetPending{ false };
        // Game thread: the handle being followed, 0 when off.
        uint32_t g_FollowHandle = 0;
        volatile long g_LogBudget = 48;
        // Idle units: drain thread only (the key action and the alert scan).
        volatile long g_IdleStateLogBudget = 300;
        uint32_t g_LastIdlePick = 0;
        ULONGLONG g_IdleLastScanMs = 0;
        Policy::IdleTracker g_IdleTracker;
        // Ammo-out and scrap-full alerts: drain thread only (the same scan).
        volatile long g_AlertLogBudget = 300;
        Policy::AmmoTracker g_AmmoTracker;
        Policy::ScrapFullDetector g_ScrapDetector;

        // Keys (main thread: both filters and the key-binding editor).
        Policy::Key g_Keys[Policy::kKeyCount] = {};
        std::string g_KeyText[Policy::kKeyCount];
        Policy::KeyLatch g_Latch[Policy::kKeyCount] = {};
        HWND g_Window = nullptr;
        WNDPROC g_PrevWndProc = nullptr;
        bool g_SubclassAttempted = false;
        bool g_PeekAttempted = false;
        using PFN_PeekMessageA = BOOL(WINAPI*)(LPMSG, HWND, UINT, UINT, UINT);
        PFN_PeekMessageA g_RealPeekMessageA = nullptr;

        void LogBudgeted(const wchar_t* fmt, ...)
        {
            if (InterlockedDecrement(&g_LogBudget) < 0)
                return;
            wchar_t buffer[384];
            va_list args;
            va_start(args, fmt);
            _vsnwprintf_s(buffer, _TRUNCATE, fmt, args);
            va_end(args);
            Log(L"%ls", buffer);
        }

        // ---- fault-safe engine access (no C++ objects, so __try is legal) ----

        void* ReadPtr(uintptr_t address)
        {
            if (address < 0x10000)
                return nullptr;
            __try
            {
                return *reinterpret_cast<void* const*>(address);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return nullptr;
            }
        }

        bool ReadInt(uintptr_t address, int& out)
        {
            if (address < 0x10000)
                return false;
            __try
            {
                out = *reinterpret_cast<const int*>(address);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        bool ReadBytes(uintptr_t address, void* out, size_t size)
        {
            if (address < 0x10000)
                return false;
            __try
            {
                std::memcpy(out, reinterpret_cast<const void*>(address), size);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        bool WriteBytes(uintptr_t address, const void* data, size_t size)
        {
            if (address < 0x10000)
                return false;
            __try
            {
                std::memcpy(reinterpret_cast<void*>(address), data, size);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        void* SafeGetObj(uint32_t handle)
        {
            if (!g_FnGetObj || handle == 0)
                return nullptr;
            __try
            {
                return g_FnGetObj(handle);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return nullptr;
            }
        }

        uint32_t SafeGetHandle(void* obj)
        {
            const auto fn = reinterpret_cast<FnGetHandle>(g_GameObjectGetHandleAddr);
            if (!fn || !obj)
                return 0;
            __try
            {
                return fn(obj);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return 0;
            }
        }

        void* VirtualSlot(void* obj, size_t slot)
        {
            void* const vtable = ReadPtr(reinterpret_cast<uintptr_t>(obj));
            return vtable ? ReadPtr(reinterpret_cast<uintptr_t>(vtable) + slot * sizeof(void*)) : nullptr;
        }

        bool SafeCanCommand(void* obj)
        {
            void* const fn = VirtualSlot(obj, kCanCommandSlot);
            if (!fn)
                return false;
            __try
            {
                return reinterpret_cast<FnCanCommand>(fn)(obj);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        // The unit's own GameObject::ExecuteMode (vtable slot 11), as
        // ControlPanel::DispatchMode (FUN_004a7140 line 15) calls it.
        bool SafeExecuteMode(void* obj, int mode, bool& result)
        {
            void* const fn = VirtualSlot(obj, kExecuteModeSlot);
            if (!fn)
                return false;
            __try
            {
                result = reinterpret_cast<FnExecuteMode>(fn)(obj, mode);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        bool SafeSetCommandObj(void* obj, int what, void* target)
        {
            if (!g_FnSetCommandObj)
                return false;
            __try
            {
                g_FnSetCommandObj(obj, what, target);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        // EnemyP under SEH; false (not an enemy) when unavailable or faulted.
        bool SafeEnemyP(void* self, void* other)
        {
            if (!g_FnEnemyP || !self || !other)
                return false;
            __try
            {
                return g_FnEnemyP(self, other);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        bool SafeSetCommand(void* obj, int what)
        {
            if (!g_FnSetCommand)
                return false;
            __try
            {
                g_FnSetCommand(obj, what);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        bool SafeSetTarget(void* user, void* target)
        {
            if (!g_FnSetTarget || !user)
                return false;
            __try
            {
                g_FnSetTarget(user, target);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        bool SafeSelectAdd(void* panel, void* obj)
        {
            if (!g_FnSelectAdd)
                return false;
            __try
            {
                g_FnSelectAdd(panel, obj);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        bool SafeSelectNone(void* panel)
        {
            if (!g_FnSelectNone)
                return false;
            __try
            {
                g_FnSelectNone(panel);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        void SafePlaySound(const char* name)
        {
            if (!g_FnPlaySound)
                return;
            __try
            {
                g_FnPlaySound(name, 0, 0, 0);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
            }
        }

        // A thiscall value getter (ammo, max ammo, scrap, max scrap) under SEH.
        // False when unavailable, faulted, or out of the sane range
        // contextual_hud.cpp also rejects (over 100000000).
        bool SafeGetValue(FnGetValue fn, void* self, int& out)
        {
            if (!fn || !self)
                return false;
            uint32_t value = 0;
            __try
            {
                value = fn(self);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
            if (value > 100000000u)
                return false;
            out = static_cast<int>(value);
            return true;
        }

        // A thiscall float getter (health, max health) under SEH; the
        // same sanity range contextual_hud.cpp applies.
        bool SafeGetFloat(FnGetFloat fn, void* self, float& out)
        {
            if (!fn || !self)
                return false;
            float value = 0.0f;
            __try
            {
                value = fn(self);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
            if (!(value >= 0.0f) || !(value <= 100000000.0f)) // NaN fails the first test
                return false;
            out = value;
            return true;
        }

        void* SafeGetLocalTeam()
        {
            if (!g_FnGetTeam)
                return nullptr;
            __try
            {
                return g_FnGetTeam();
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return nullptr;
            }
        }

        void SafePlayClick()
        {
            SafePlaySound(kClickSound);
        }

        bool SafeGetPosition(void* obj, float (&out)[3])
        {
            if (!obj)
                return false;
            void* const entity = reinterpret_cast<uint8_t*>(obj) + kEntityOffset;
            void* const fn = VirtualSlot(entity, kPositionSlot);
            if (!fn)
                return false;
            __try
            {
                const float* pos = reinterpret_cast<FnGetPosition>(fn)(entity);
                if (!pos)
                    return false;
                out[0] = pos[0];
                out[1] = pos[1];
                out[2] = pos[2];
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        // Copies a NUL-terminated string one byte at a time under SEH; false
        // on a fault or when it does not fit.
        bool CopyCString(uintptr_t address, char* out, size_t capacity)
        {
            if (address < 0x10000 || !out || capacity == 0)
                return false;
            __try
            {
                const char* src = reinterpret_cast<const char*>(address);
                for (size_t i = 0; i < capacity; ++i)
                {
                    out[i] = src[i];
                    if (out[i] == '\0')
                        return true;
                }
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
            }
            out[0] = '\0';
            return false;
        }

        // A copy of the object's most-derived MSVC RTTI type name
        // (CompleteObjectLocator at vtable[-1], TypeDescriptor at +0xC, name
        // at +8), read fault-safe; null when unreadable. The policy compares
        // the copy, never engine memory.
        struct RttiNameBuffer
        {
            char text[128];
        };

        const char* RttiName(void* obj, RttiNameBuffer& buffer)
        {
            const uintptr_t vtable = reinterpret_cast<uintptr_t>(ReadPtr(reinterpret_cast<uintptr_t>(obj)));
            if (!vtable)
                return nullptr;
            const uintptr_t col = reinterpret_cast<uintptr_t>(ReadPtr(vtable - sizeof(void*)));
            const uintptr_t td = col ? reinterpret_cast<uintptr_t>(ReadPtr(col + 0x0C)) : 0;
            if (!td || !CopyCString(td + 0x08, buffer.text, sizeof(buffer.text)))
                return nullptr;
            return buffer.text;
        }

        bool ReadModeList(void* obj, Policy::ModeList& out)
        {
            return obj && ReadBytes(reinterpret_cast<uintptr_t>(obj) + kModeListOffset, &out, sizeof(out));
        }

        void* UserObject()
        {
            const uintptr_t slot = EngineGlobals::UserObjectSlot();
            return slot ? ReadPtr(slot) : nullptr;
        }

        bool IsPlayerTeam(void* obj)
        {
            void* const player = UserObject();
            int team = -1;
            int playerTeam = -2;
            return obj && player &&
                   ReadInt(reinterpret_cast<uintptr_t>(obj) + kGameObjectActualTeamOffset, team) &&
                   ReadInt(reinterpret_cast<uintptr_t>(player) + kGameObjectActualTeamOffset, playerTeam) &&
                   team == playerTeam;
        }

        bool ControlPanelIdentityOk()
        {
            const uintptr_t vtable = reinterpret_cast<uintptr_t>(ReadPtr(g_ControlPanelAddr));
            return vtable != 0 && vtable == g_ControlPanelVtableAddr &&
                   VtableTypeNameMatches(vtable, ".?AVControlPanel@@");
        }

        int ReadSelection(uint32_t (&handles)[Policy::kSelectCapacity])
        {
            int n = 0;
            if (!ReadInt(g_ControlPanelAddr + kSelectNumOffset, n) || n <= 0)
                return 0;
            if (n > Policy::kSelectCapacity)
                n = Policy::kSelectCapacity;
            return ReadBytes(g_ControlPanelAddr + kSelectListOffset, handles, static_cast<size_t>(n) * 4) ? n : 0;
        }

        // The engine's object vector (GameObject::objectList: _Myfirst at +0,
        // _Mylast at +4; lua_handle_sync.cpp SnapshotObjects).
        size_t SnapshotObjects(void** out, size_t capacity)
        {
            if (!g_ObjectListGlobal)
                return 0;
            size_t count = 0;
            __try
            {
                const uint8_t* vec = *reinterpret_cast<uint8_t* const*>(g_ObjectListGlobal);
                if (!vec)
                    return 0;
                void* const* first = *reinterpret_cast<void* const* const*>(vec);
                void* const* last = *reinterpret_cast<void* const* const*>(vec + 4);
                if (!first || last < first)
                    return 0;
                const size_t available = static_cast<size_t>(last - first);
                if (available > kMaxObjects)
                    return 0;
                for (size_t i = 0; i < available && count < capacity; ++i)
                {
                    if (first[i])
                        out[count++] = first[i];
                }
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return 0;
            }
            return count;
        }

        void* g_ObjectScratch[kMaxObjects] = {};
        size_t g_ObjectScratchCount = 0;

        // ---- the command menu: merge, dispatch, Defend target ----------------

        // Stamps (or clears) the APC Hunt entry in the panel's merged
        // ModeList while the selection holds an APC. Runs from MergeHook, so
        // the entry is present every render the stock fill would otherwise
        // erase it.
        volatile long g_HuntBuildingsMenuLogBudget = 8;
        bool g_HuntBuildingsMenuShown = false;

        void StampHuntBuildingsMenu(void* merged)
        {
            if (!g_HuntBuildingsActive.load(std::memory_order_acquire))
                return;
            if (reinterpret_cast<uintptr_t>(merged) != g_ControlPanelAddr + kMergedModeListOffset)
                return;
            uint32_t handles[Policy::kSelectCapacity];
            const int count = ReadSelection(handles);
            bool any = false;
            for (int i = 0; i < count && !any; ++i)
            {
                void* const obj = SafeGetObj(handles[i]);
                if (!obj)
                    continue;
                RttiNameBuffer name;
                any = Policy::IsHuntBuildingsUnit(RttiName(obj, name));
            }
            int32_t modes[Policy::kModeSlots] = {};
            uint32_t mask = 0;
            __try
            {
                std::memcpy(modes, merged, sizeof(modes));
                std::memcpy(&mask, static_cast<uint8_t*>(merged) + sizeof(modes), sizeof(mask));
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return;
            }
            const int32_t before = modes[Policy::kSlotHuntBuildings];
            const uint32_t maskBefore = mask;
            Policy::StampHuntBuildingsEntry(modes, mask, any);
            if (modes[Policy::kSlotHuntBuildings] != before)
                WriteBytes(reinterpret_cast<uintptr_t>(merged) + Policy::kSlotHuntBuildings * 4,
                           &modes[Policy::kSlotHuntBuildings], sizeof(int32_t));
            if (mask != maskBefore)
                WriteBytes(reinterpret_cast<uintptr_t>(merged) + sizeof(modes), &mask, sizeof(mask));
            if (any != g_HuntBuildingsMenuShown)
            {
                g_HuntBuildingsMenuShown = any;
                if (InterlockedDecrement(&g_HuntBuildingsMenuLogBudget) >= 0)
                    Log(L"[RTS] hunt entry %hs (APCs in selection=%d)\n", any ? "shown" : "hidden",
                        count);
            }
        }

        // Entered in place of `call ModeList::Intersect` at 0x004A2E33 (thiscall:
        // ecx = the merged list at ControlPanel +0x113C, one stack argument).
        void __fastcall MergeHook(void* merged, void*, const void* other)
        {
            const unsigned smart = g_SmartMask.load(std::memory_order_acquire);
            if (smart == 0 ||
                reinterpret_cast<uintptr_t>(merged) != g_ControlPanelAddr + kMergedModeListOffset)
            {
                g_FnIntersect(merged, other);
                StampHuntBuildingsMenu(merged);
                return;
            }
            Policy::ModeList a;
            Policy::ModeList b;
            if (!ReadBytes(reinterpret_cast<uintptr_t>(merged), &a, sizeof(a)) ||
                !ReadBytes(reinterpret_cast<uintptr_t>(other), &b, sizeof(b)))
            {
                g_FnIntersect(merged, other);
                StampHuntBuildingsMenu(merged);
                return;
            }
            Policy::SmartIntersect(a, b, smart);
            WriteBytes(reinterpret_cast<uintptr_t>(merged), &a, sizeof(a));
            StampHuntBuildingsMenu(merged);
        }

        // Entered in place of `call Carrier::GetSelected` at 0x004A2E46
        // (thiscall: ecx = the merged list at ControlPanel +0x113C). The stock
        // merge loop runs ModeList::Intersect - and with it MergeHook - only
        // for the 2nd..nth selected unit, so with ONE unit selected the merged
        // list is a verbatim copy of that unit's menu and no stamp would run.
        // This call sits in the block both merge branches fall into, before
        // the display rows are built from the list, so the entry is present
        // for a single selected APC too. Returns the original's active slot
        // for the pick computation that follows.
        int __fastcall MergePickHook(void* merged, void*)
        {
            const int selected = g_FnGetSelected ? g_FnGetSelected(merged) : -1;
            StampHuntBuildingsMenu(merged);
            return selected;
        }

        struct PendingOrder
        {
            int flag = 0;      // +0xC8
            int what = 0;      // +0xCC
            uint32_t who = 0;  // +0xD0
            uint32_t path = 0; // +0xD4
        };
        static_assert(sizeof(PendingOrder) == 16, "GameObject +0xC8..+0xD7");

        bool ReadPendingOrder(void* obj, PendingOrder& out)
        {
            return obj && ReadBytes(reinterpret_cast<uintptr_t>(obj) + kPendingOrderOffset, &out, sizeof(out));
        }

        // Orders given through ExecuteMode never reach BroadcastCommand, so
        // rts_markers.cpp would draw no ping for them. One ping per pick: the
        // first own selected unit whose pending order changed and names a
        // target object.
        void PingMenuOrder(const uint32_t* handles, int n, const PendingOrder* before, const bool* haveBefore)
        {
            for (int i = 0; i < n; ++i)
            {
                void* const obj = SafeGetObj(handles[i]);
                PendingOrder after;
                if (!haveBefore[i] || !obj || !IsPlayerTeam(obj) || !ReadPendingOrder(obj, after))
                    continue;
                if (std::memcmp(&after, &before[i], sizeof(after)) == 0 || after.who == 0)
                    continue;
                if (void* const target = SafeGetObj(after.who))
                {
                    NotifyRtsMarkersCommand(after.what, target);
                    return;
                }
            }
        }

        // forward declarations: the APC raid order (defined below ScanIdleAlerts)
        bool SelectionHasHuntBuildingsUnit();
        bool BuildRaidMarked(uint32_t handle);
        void BuildRaidMark(uint32_t handle, bool on);
        void ScanHuntBuildings(size_t n, void* user, ULONGLONG now);

        // Entered in place of `call ControlPanel::DispatchMode` at 0x004A512A
        // (thiscall: ecx = panel, the chosen mode). A smart mode goes only to
        // the commandable units whose own menu holds it; skipped units count
        // as accepted, so the selection still clears as stock does. Every
        // pick (stock or smart) then gets its command ping.
        bool __fastcall DispatchHook(void* panel, void*, int mode)
        {
            if (reinterpret_cast<uintptr_t>(panel) != g_ControlPanelAddr)
                return g_FnDispatch(panel, mode);
            g_PlayerCmdMs = GetTickCount64(); // a real pick: stamp it
            uint32_t handles[Policy::kSelectCapacity];
            const int n = ReadSelection(handles);
            PendingOrder before[Policy::kSelectCapacity];
            bool haveBefore[Policy::kSelectCapacity] = {};
            for (int i = 0; i < n; ++i)
                haveBefore[i] = ReadPendingOrder(SafeGetObj(handles[i]), before[i]);
            // classLabel = mru (mru_class.cpp): every pick on an MRU unit is
            // logged; an MRU entry (Drop Repair, Drop Ammo, Deploy) is
            // handled and consumed there (Deploy gives Stop, a drop is
            // queued), so the stock dispatch never sees its reused mode id.
            // True deselects, as a stock pick does.
            // Deploy acts on the selection as one: it packs only when every
            // selected MRU is deployed (the entry then reads Undeploy).
            bool anyMru = false;
            bool allDeployed = true;
            for (int i = 0; i < n; ++i)
            {
                void* const obj = SafeGetObj(handles[i]);
                if (!obj || !IsMruMenuObject(obj))
                    continue;
                anyMru = true;
                allDeployed = allDeployed && IsMruDeployed(obj);
            }
            const bool packAll = anyMru && allDeployed;
            bool consumed[Policy::kSelectCapacity] = {};
            uint32_t consumedHandles[Policy::kSelectCapacity];
            int consumedCount = 0;
            for (int i = 0; i < n; ++i)
            {
                void* const obj = SafeGetObj(handles[i]);
                if (obj && SafeCanCommand(obj) && NoteMruMenuPick(obj, handles[i], mode, packAll))
                {
                    consumed[i] = true;
                    consumedHandles[consumedCount++] = handles[i];
                }
            }
            if (consumedCount > 0)
            {
                // The MRU entries reuse stock ids (Go To Geyser, Lay Mines,
                // Drop Off): the other selected units whose own menu holds
                // the mode still get it, unit by unit.
                uint32_t sentHandles[Policy::kSelectCapacity];
                int sentCount = 0;
                for (int i = 0; i < n; ++i)
                {
                    if (consumed[i])
                        continue;
                    void* const obj = SafeGetObj(handles[i]);
                    if (!obj || !SafeCanCommand(obj))
                        continue;
                    Policy::ModeList own;
                    if (!ReadModeList(obj, own) || !Policy::UnitTakesMode(own, mode))
                        continue;
                    bool accepted = true;
                    if (SafeExecuteMode(obj, mode, accepted) && accepted)
                        sentHandles[sentCount++] = handles[i];
                }
                // An MRU pick is a plain order too: it ends any queue, so a
                // queued order cannot follow Deploy's Stop and pack the MRU.
                NoteRtsOrderQueuePlainOrder(consumedHandles, consumedCount);
                if (sentCount > 0)
                {
                    PingMenuOrder(handles, n, before, haveBefore);
                    NoteRtsOrderQueuePlainOrder(sentHandles, sentCount);
                }
                return true;
            }
            if (mode == Policy::kModeHuntBuildings && SelectionHasHuntBuildingsUnit())
            {
                // The APC raid order (menu option 7). Marks the selected APCs;
                // the scan pass sends them to enemy structures on its next run.
                int marked = 0;
                uint32_t markedHandles[Policy::kSelectCapacity];
                for (int i = 0; i < n; ++i)
                {
                    void* const obj = SafeGetObj(handles[i]);
                    if (!obj || !SafeCanCommand(obj))
                        continue;
                    RttiNameBuffer name;
                    if (!Policy::IsHuntBuildingsUnit(RttiName(obj, name)))
                        continue;
                    BuildRaidMark(handles[i], true);
                    markedHandles[marked++] = handles[i];
                }
                PingMenuOrder(handles, n, before, haveBefore);
                if (marked > 0)
                    NoteRtsOrderQueuePlainOrder(markedHandles, marked);
                LogBudgeted(L"[RTS] hunt: %d APC(s) marked\n", marked);
                return true; // consumed either way
            }
            const unsigned smart = g_SmartMask.load(std::memory_order_acquire);
            if (!Policy::IsSmartMode(mode, smart))
            {
                const bool accepted = g_FnDispatch(panel, mode);
                PingMenuOrder(handles, n, before, haveBefore);
                // A unit-menu pick is a plain order: it ends any queue.
                if (accepted)
                    NoteRtsOrderQueuePlainOrder(handles, n);
                return accepted;
            }
            bool all = true;
            int sent = 0;
            int skipped = 0;
            for (int i = 0; i < n; ++i)
            {
                void* const obj = SafeGetObj(handles[i]);
                if (!obj || !SafeCanCommand(obj))
                    continue;
                Policy::ModeList own;
                if (!ReadModeList(obj, own) || !Policy::SendModeToUnit(mode, own, smart))
                {
                    ++skipped;
                    continue;
                }
                bool accepted = true;
                if (!SafeExecuteMode(obj, mode, accepted))
                    accepted = false;
                all = all && accepted;
                ++sent;
            }
            if (skipped > 0)
                LogBudgeted(L"[RTS] mode %d sent to %d unit(s), %d skipped (no such entry)\n", mode, sent, skipped);
            PingMenuOrder(handles, n, before, haveBefore);
            if (sent > 0)
                NoteRtsOrderQueuePlainOrder(handles, n);
            return all;
        }

        // Entered in place of `call ControlPanel::BroadcastCommand(obj)` at
        // 0x004A3688, the Defend submenu's target pick (always CMD_DEFEND).
        void __fastcall BroadcastHook(void* panel, void*, int what, void* target)
        {
            g_PlayerCmdMs = GetTickCount64(); // player dispatch stamp (DEFEND pick)
            const unsigned smart = g_SmartMask.load(std::memory_order_acquire);
            if ((smart & Policy::kSmartCommandMenu) == 0 || what != Policy::kCmdDefend ||
                reinterpret_cast<uintptr_t>(panel) != g_ControlPanelAddr)
            {
                g_FnBroadcastObj(panel, what, target);
                return;
            }
            uint32_t handles[Policy::kSelectCapacity];
            const int n = ReadSelection(handles);
            bool ownOrdered = false;
            for (int i = 0; i < n; ++i)
            {
                void* const obj = SafeGetObj(handles[i]);
                if (!obj || !SafeCanCommand(obj))
                    continue;
                Policy::ModeList own;
                if (!ReadModeList(obj, own) || !Policy::UnitTakesMode(own, Policy::kModeDefend))
                    continue;
                if (SafeSetCommandObj(obj, what, target) && IsPlayerTeam(obj))
                    ownOrdered = true;
            }
            // The stock BroadcastCommand this replaces is where rts_markers
            // pings an object order; one ping for the pick.
            if (ownOrdered)
            {
                NotifyRtsMarkersCommand(what, target);
                NoteRtsOrderQueuePlainOrder(handles, n);
            }
        }

        // ---- Build at Nav ----------------------------------------------------

        bool BuildNavPartsReady()
        {
            return g_SharedReady && g_LabelReady && g_NavSelectNoneReady && g_NavPickReady;
        }

        // Reads what PickedBuildClass needs; false when the object is gone.
        bool ReadRigPick(void* obj, Policy::RigPick& out)
        {
            out = Policy::RigPick{};
            if (!obj || g_RigVtableAddr == 0)
                return false;
            const uintptr_t base = reinterpret_cast<uintptr_t>(obj);
            const uintptr_t vtable = reinterpret_cast<uintptr_t>(ReadPtr(base));
            if (!vtable)
                return false;
            out.isRig = vtable == g_RigVtableAddr;
            if (!out.isRig)
                return true;
            uint8_t ownership = Policy::kReplicaOwnership;
            int busy = 1;
            int dropClass = 0;
            if (!ReadBytes(base + kOwnershipOffset, &ownership, sizeof(ownership)) ||
                !ReadInt(base + kRigBusyOffset, busy) || !ReadInt(base + kRigDropClassOffset, dropClass) ||
                !ReadModeList(obj, out.modes))
                return false;
            out.ownTeam = IsPlayerTeam(obj);
            out.replica = ownership == Policy::kReplicaOwnership;
            out.busy = busy;
            out.dropClass = static_cast<uint32_t>(dropClass);
            return true;
        }

        bool SelectionHasPickedRig()
        {
            uint32_t handles[Policy::kSelectCapacity];
            const int n = ReadSelection(handles);
            for (int i = 0; i < n; ++i)
            {
                void* const obj = SafeGetObj(handles[i]);
                Policy::RigPick pick;
                if (obj && SafeCanCommand(obj) && ReadRigPick(obj, pick) && Policy::PickedBuildClass(pick) != 0)
                    return true;
            }
            return false;
        }

        // An MRU unit in the selection (mru_class.cpp); its slots 7-9 hold
        // the reused ids ModeLabelDecide relabels.
        bool SelectionHasHuntBuildingsUnit()
        {
            uint32_t handles[Policy::kSelectCapacity];
            const int n = ReadSelection(handles);
            for (int i = 0; i < n; ++i)
            {
                void* const obj = SafeGetObj(handles[i]);
                if (!obj)
                    continue;
                RttiNameBuffer name;
                if (Policy::IsHuntBuildingsUnit(RttiName(obj, name)))
                    return true;
            }
            return false;
        }

        bool SelectionHasMruMenu()
        {
            uint32_t handles[Policy::kSelectCapacity];
            const int n = ReadSelection(handles);
            for (int i = 0; i < n; ++i)
            {
                if (IsMruMenuObject(SafeGetObj(handles[i])))
                    return true;
            }
            return false;
        }

        // Every MRU in the selection is deployed: the Deploy entry reads
        // Undeploy. A pick toggles each MRU on its own.
        bool SelectionMrusAllDeployed()
        {
            uint32_t handles[Policy::kSelectCapacity];
            const int n = ReadSelection(handles);
            int mrus = 0;
            for (int i = 0; i < n; ++i)
            {
                void* const obj = SafeGetObj(handles[i]);
                if (!IsMruMenuObject(obj))
                    continue;
                if (!IsMruDeployed(obj))
                    return false;
                ++mrus;
            }
            return mrus > 0;
        }

        bool SafeRigGetCommand(void* rig, const float (&pos)[3], int& result)
        {
            if (!g_FnRigGetCommand || !rig)
                return false;
            __try
            {
                result = g_FnRigGetCommand(rig, pos);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        // 1.1.0.186: shim-issued Go To marks. The player's own move orders are
        // left exactly as the engine handles them (no detour, no yield, no
        // re-plan - placing units next to each other keeps them there); only
        // the orders the shim itself issues (service walks: auto resupply,
        // retreats, pod walks, scrap nudges) may be re-routed. NoteShimGoToOrder
        // is defined after UnitTrack below.
        const ULONGLONG kShimGoToFreshMs = 20000;
        // 1.1.0.294 (user 2026-12-30: "alot of units are trying to get through
        // walls do they not see them?"): the player's manual Go To orders get
        // ONE rescue after a much longer stall than the AI's 6 s - a unit that
        // has not moved for 15 s and is still far from its destination (30 m+)
        // takes the same detour / re-plan the AI teams get. Placed or idle
        // units are never touched (no Go To = not watched; near dest = skipped;
        // no yield on the human team, 1.1.0.186).
        constexpr ULONGLONG kManualOrderStallMs = 15000;
        void NoteShimGoToOrder(void* obj, float x, float z);

        bool SafeSetCommandWhere(void* obj, int what, const float (&pos)[3], uint32_t param)
        {
            if (!g_FnNavSetCommandWhere || !obj)
                return false;
            __try
            {
                // SetCommand(what, where, param) builds the AiPath from the
                // unit to `where` itself (FUN_004dbe70 lines 26-37), so the
                // BUILD has a destination (RigProcess drops a where-less
                // BUILD, FUN_0049dc90 lines 64-74).
                g_FnNavSetCommandWhere(obj, what, pos, param, 0u);
                if (what == 3) // kCmdGoToPosition (Policy::kCmdGoToPosition)
                    NoteShimGoToOrder(obj, pos[0], pos[2]);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        bool SafeNavSetCommandObj(void* obj, int what, void* target)
        {
            if (!g_FnNavSetCommandObj)
                return false;
            __try
            {
                g_FnNavSetCommandObj(obj, what, target);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        bool SafeNavSelectNone(void* panel)
        {
            if (!g_FnNavSelectNone)
                return false;
            __try
            {
                g_FnNavSelectNone(panel);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        // Entered in place of `call ControlPanel::BroadcastCommand(obj)` at
        // 0x004A4A75, the Go To Nav submenu's nav pick (CMD_GO, the nav;
        // FUN_004a08e0.c lines 1270-1271).
        // With no picked rig selected it is the stock call. Otherwise each
        // commandable selected unit is ordered as BroadcastCommand would
        // (FUN_004a7050 lines 11-13), except picked rigs: GetCommand at the
        // nav's position (validates the spot, sets the drop matrix with the
        // player's facing) and, on CMD_DROPOFF, BUILD there.
        void __fastcall NavPickHook(void* panel, void*, int what, void* nav)
        {
            g_SkipNavSelectNone = false;
            if (!g_BuildNavActive.load(std::memory_order_acquire) || what != Policy::kCmdGo || !nav ||
                reinterpret_cast<uintptr_t>(panel) != g_ControlPanelAddr)
            {
                g_FnNavBroadcastObj(panel, what, nav);
                return;
            }
            uint32_t handles[Policy::kSelectCapacity];
            const int n = ReadSelection(handles);
            uint32_t classes[Policy::kSelectCapacity] = {};
            bool enabled[Policy::kSelectCapacity] = {};
            bool anyRig = false;
            for (int i = 0; i < n; ++i)
            {
                void* const obj = SafeGetObj(handles[i]);
                Policy::RigPick pick;
                if (!obj || !SafeCanCommand(obj) || !ReadRigPick(obj, pick))
                    continue;
                classes[i] = Policy::PickedBuildClass(pick);
                enabled[i] = Policy::PickedSlotEnabled(pick);
                anyRig = anyRig || classes[i] != 0;
            }
            if (!anyRig)
            {
                g_FnNavBroadcastObj(panel, what, nav);
                return;
            }
            float pos[3] = {};
            const bool havePos = SafeGetPosition(nav, pos);
            int built = 0;
            int ordered = 0;
            int refused = 0;
            bool ownOrdered = false;
            for (int i = 0; i < n; ++i)
            {
                void* const obj = SafeGetObj(handles[i]);
                if (!obj || !SafeCanCommand(obj))
                    continue;
                if (classes[i] == 0)
                {
                    if (SafeNavSetCommandObj(obj, what, nav))
                    {
                        ++ordered;
                        ownOrdered = ownOrdered || IsPlayerTeam(obj);
                    }
                    continue;
                }
                int result = 0;
                // Our own validation call, not the reticle hover: the build
                // ghost must not record it (its matrix is the nav's).
                SuppressRtsGhostRecord(true);
                const bool queried = enabled[i] && havePos && SafeRigGetCommand(obj, pos, result);
                SuppressRtsGhostRecord(false);
                // The direct call skips the vtable post-hook: apply the
                // strict power test here too (RtsStrictPowerPlacement).
                if (queried)
                    result = FilterRtsPowerPlacement(obj, result);
                const Policy::BuildAtNavVerdict verdict =
                    Policy::DecideBuildAtNav(enabled[i], havePos, queried, result);
                if (verdict == Policy::BuildAtNavVerdict::Build &&
                    SafeSetCommandWhere(obj, Policy::kCmdBuild, pos, classes[i]))
                {
                    ++built;
                    continue;
                }
                ++refused;
                LogBudgeted(L"[RTS] Build at Nav: rig 0x%08X refused (%hs, GetCommand %d)\n", handles[i],
                            verdict == Policy::BuildAtNavVerdict::Build ? "order failed"
                                                                        : Policy::BuildAtNavVerdictName(verdict),
                            queried ? result : -1);
            }
            if (refused > 0)
                SafePlaySound(kRefuseSound);
            g_SkipNavSelectNone = Policy::KeepSelectionAfterNavPick(built, ordered, refused);
            // The stock BroadcastCommand this replaces is where rts_markers
            // pings an object order; one ping for the pick.
            if (built > 0)
                NotifyRtsMarkersCommand(Policy::kCmdBuild, nav);
            else if (ownOrdered)
                NotifyRtsMarkersCommand(what, nav);
            if (built > 0 || ordered > 0)
                NoteRtsOrderQueuePlainOrder(handles, n);
            LogBudgeted(L"[RTS] Build at Nav: %d rig(s) building, %d unit(s) sent to the nav, %d refused%hs\n", built,
                        ordered, refused, g_SkipNavSelectNone ? "; selection kept" : "");
        }

        // Entered in place of `call ControlPanel::SelectNone` at 0x004A4A80,
        // right after the nav pick above.
        void __fastcall NavPickSelectNoneHook(void* panel, void*)
        {
            if (g_SkipNavSelectNone)
            {
                g_SkipNavSelectNone = false;
                return;
            }
            SafeNavSelectNone(panel);
        }

        // ---- Hold ------------------------------------------------------------

        bool HoldHooksReady()
        {
            return g_SharedReady && g_HoldKeyReady && AiHoldHooksReady();
        }

        bool HoldAvailableNow()
        {
            return IsSinglePlayerSession() && HoldHooksReady();
        }

        // Defend(0) (GameObject::SetCommand(CMD_DEFEND): who = 0 builds the
        // SitTask, FUN_004dbce0) plus the native hold, for each selected own
        // commandable unit whose menu has Defend. Returns how many held. The
        // hold is registered first and the order only after it, so a unit
        // the native hold refuses keeps its orders (none at all when the
        // hold is unavailable).
        int HoldSelection()
        {
            if (!HoldAvailableNow())
                return 0;
            uint32_t handles[Policy::kSelectCapacity];
            const int n = ReadSelection(handles);
            int held = 0;
            for (int i = 0; i < n; ++i)
            {
                void* const obj = SafeGetObj(handles[i]);
                if (!obj || !IsPlayerTeam(obj) || !SafeCanCommand(obj))
                    continue;
                Policy::ModeList own;
                if (!ReadModeList(obj, own) || !Policy::UnitTakesMode(own, Policy::kModeDefend))
                    continue;
                bool ok = false;
                try
                {
                    ok = SetAiHold(static_cast<int>(handles[i]), true);
                }
                catch (...)
                {
                    ok = false;
                }
                if (!ok)
                    continue;
                if (!SafeSetCommand(obj, Policy::kCmdDefend))
                {
                    try
                    {
                        SetAiHold(static_cast<int>(handles[i]), false);
                    }
                    catch (...)
                    {
                    }
                    continue;
                }
                ++held;
                NoteRtsOrderQueuePlainOrder(&handles[i], 1); // Hold is a plain order
            }
            return held;
        }

        // ---- Person orders (RtsPersonOrders) ----------------------------------

        // Their own budget: DoWait and the reticle run every tick.
        volatile long g_PersonLogBudget = 64;

        void PersonLog(const wchar_t* fmt, ...)
        {
            if (InterlockedDecrement(&g_PersonLogBudget) < 0)
                return;
            wchar_t text[256];
            va_list args;
            va_start(args, fmt);
            _vsnwprintf_s(text, _countof(text), _TRUNCATE, fmt, args);
            va_end(args);
            Log(L"%ls", text);
        }

        bool PersonHooksReady()
        {
            // The satellite click (g_OverViewSelectReady) is an optional extra
            // for both features: without it, selection still works from the
            // reticle, only not by clicking in satellite view.
            return g_SharedReady && g_PersonMenuReady && g_PersonReticleReady && g_PersonDoWaitReady;
        }

        bool TowerHooksReady()
        {
            return g_SharedReady && g_PersonReticleReady && g_TowerCanCommandReady && g_TowerGetCommandReady;
        }

        // A gun tower (class "turret", RTTI .?AVTurretCraft@@): its primary
        // vtable is TurretCraftVtable, which no other class shares
        // (TurretTank has its own, 0x00889498).
        bool IsGunTowerObject(void* obj)
        {
            return obj && g_TowerVtableAddr != 0 &&
                   reinterpret_cast<uintptr_t>(ReadPtr(reinterpret_cast<uintptr_t>(obj))) == g_TowerVtableAddr;
        }

        bool IsPersonObject(void* obj)
        {
            RttiNameBuffer name;
            const char* rtti = obj ? RttiName(obj, name) : nullptr;
            return rtti && std::strcmp(rtti, ".?AVPerson@@") == 0;
        }

        // An own unit of a paged category (offense/defense/utility — the class
        // ranges unit_page_swap.cpp pages) that currently holds no team slot:
        // parked off page by [Gameplay] ExtendedUnitCap, or built while its
        // range was full. This is the object stock GetCommand refuses to
        // offer CMD_SELECT for (teamSlot < 0).
        bool IsSlotlessPagedUnit(void* obj)
        {
            const uintptr_t base = reinterpret_cast<uintptr_t>(obj);
            if (base == 0 || (base & 3) != 0)
                return false;
            int slot = 0;
            if (!ReadInt(base + kTeamSlotOffset, slot) || slot != -1)
                return false;
            const uintptr_t cls = reinterpret_cast<uintptr_t>(ReadPtr(base + kObjectClassOffset));
            int cmin = 0;
            int cmax = 0;
            if (!cls || !ReadInt(cls + kClassMinSlotOffset, cmin) ||
                !ReadInt(cls + kClassMaxSlotOffset, cmax))
                return false;
            return (cmin == 5 && cmax == 14) || (cmin == 15 && cmax == 24) || (cmin == 25 && cmax == 34);
        }

        // Game thread. Writes the person menu (Go To, Follow Me, Attack,
        // Defend) into the object's ModeList, keeping its active slot.
        // Persons this feature made selectable (reticle offer, X/J), until
        // their order goes idle. Only these skip the DoWait seat search, so
        // mission Lua and AIP orders on own persons stay stock. A full table
        // drops new entries (stock behaviour for them).
        constexpr int kPersonTouchedMax = 64;
        std::atomic<uint32_t> g_PersonTouched[kPersonTouchedMax] = {};

        void MarkPersonTouched(void* obj)
        {
            const uint32_t handle = SafeGetHandle(obj);
            if (handle == 0)
                return;
            for (auto& slot : g_PersonTouched)
                if (slot.load(std::memory_order_relaxed) == handle)
                    return;
            for (auto& slot : g_PersonTouched)
            {
                uint32_t empty = 0;
                if (slot.compare_exchange_strong(empty, handle))
                    return;
            }
        }

        bool TakePersonTouched(uint32_t handle, bool clear)
        {
            if (handle == 0)
                return false;
            for (auto& slot : g_PersonTouched)
            {
                if (slot.load(std::memory_order_relaxed) == handle)
                {
                    if (clear)
                        slot.store(0);
                    return true;
                }
            }
            return false;
        }

        void ResetPersonTouched()
        {
            for (auto& slot : g_PersonTouched)
                slot.store(0);
        }

        void FillPersonModeList(void* obj)
        {
            const uintptr_t list = reinterpret_cast<uintptr_t>(obj) + kModeListOffset;
            int32_t active = -1;
            if (!obj || !ReadInt(list + offsetof(Policy::ModeList, active), active))
                return;
            const Policy::ModeList fill = Policy::PersonModeList(active);
            WriteBytes(list, &fill, sizeof(fill));
        }

        // Before a person joins the selection: Person::Simulate never runs
        // Craft::Simulate, the per-frame UpdateModeList caller, so a person
        // spawned before the option turned on has an empty menu.
        void PrepareSelect(void* obj, Policy::Family family)
        {
            if (family == Policy::Family::Person)
            {
                FillPersonModeList(obj);
                MarkPersonTouched(obj);
            }
        }

        // Person vtable slot 23 (UpdateModeList): the stock empty method, then
        // the person menu while the option is active.
        void __fastcall PersonUpdateModeListHook(void* self, void* /*edx*/)
        {
            g_FnPersonUpdateModeList(self);
            if (g_PersonOrdersActive.load(std::memory_order_acquire))
                FillPersonModeList(self);
        }

        // Entered in place of `call 0x0045BBE0` at 0x005BA9F3 (Reticle::Simulate,
        // every frame) and at 0x00588574 (the OverView satellite click path),
        // game thread. Offers CMD_SELECT for an own person (RtsPersonOrders),
        // an own gun tower (RtsGunTowerOrders) or an own unit of a paged
        // category that holds no team slot ([Gameplay] ExtendedUnitCap page 2:
        // parked off page, teamSlot -1) that stock GetCommand refuses.
        int __fastcall SelectGetCommandHook(void* self, void* /*edx*/, void* target)
        {
            const int stock = g_FnObjectAimGetCommand(self, target);
            const bool persons = g_PersonOrdersActive.load(std::memory_order_acquire);
            const bool towers = g_GunTowerOrdersActive.load(std::memory_order_acquire);
            const bool pageUnits = OffenseOverflowExtendsAutoGroup();
            if (stock != 0 || !target || (!persons && !towers && !pageUnits))
                return stock;
            // selectNum is [0x00978FA8] (ControlPanel 0x00978E20 + 0x188): stock
            // GetCommand delegates to the first selected unit's vtable+0x34
            // when it is > 0 (FUN_0045bbe0.c lines 10-13).
            // PersonReticleCommand requires selectNum == 0, so that delegate
            // answer is never overridden.
            int selectNum = -1;
            int panelMode = -1;
            if (!ReadInt(g_ControlPanelAddr + kSelectNumOffset, selectNum) ||
                !ReadInt(g_ControlPanelAddr + kPanelModeOffset, panelMode))
                return stock;
            const bool playerTeam = IsPlayerTeam(target);
            const bool ownPerson = persons && playerTeam && IsPersonObject(target);
            const bool ownTower = !ownPerson && towers && playerTeam && IsGunTowerObject(target);
            const bool ownParked = !ownPerson && !ownTower && pageUnits && playerTeam && IsSlotlessPagedUnit(target);
            const bool eligible = ownPerson || ownTower || ownParked;
            const bool commandable = eligible && SafeCanCommand(target);
            const int result = Policy::PersonReticleCommand(stock, true, selectNum, panelMode, eligible, commandable,
                                                            target == UserObject());
            static void* s_lastLogged = nullptr;
            if (result != stock)
            {
                if (ownPerson)
                {
                    FillPersonModeList(target);
                    MarkPersonTouched(target);
                }
                if (target != s_lastLogged)
                    PersonLog(L"[RTS] %hs orders: select offered for handle=0x%08X\n",
                              ownPerson ? "person" : (ownTower ? "gun tower" : "page 2 unit"),
                              SafeGetHandle(target));
            }
            s_lastLogged = result != stock ? target : nullptr;
            return result;
        }

        // Entered in place of `call 0x0045BBA0` at 0x004A6B88
        // (ControlPanel::SelectArea 0x004A6B00 - the satellite drag-box; its
        // only caller is OverView FUN_00587EF0 at 0x005888A8, entered when
        // the drag exceeds 100 px). Stock reads the object's team slot
        // (GameObject +0x178, the HudFadeGetMaxPilots getter) and skips
        // every object whose slot is negative - so the units our page swap
        // parks off-page (teamSlot -1) were never box-selected: a drag box
        // stopped at the shown page. Same rule as the parked-unit pick
        // (SelectGetCommandHook): an own, commandable unit of a paged
        // category answers 0 (a valid slot) so the box proceeds to its
        // CanCommand and screen-position tests and appends it. Game thread.
        int __fastcall BoxAreaSlotHook(void* obj, void* /*edx*/)
        {
            const int slot = (g_FnBoxSlotGetter != nullptr && obj != nullptr)
                                 ? static_cast<int>(g_FnBoxSlotGetter(obj))
                                 : -1;
            if (slot >= 0 || !obj)
                return slot;
            if (!OffenseOverflowExtendsAutoGroup() || !IsPlayerTeam(obj) ||
                !IsSlotlessPagedUnit(obj) || !SafeCanCommand(obj))
                return slot;
            LogBudgeted(L"[RTS] area select: parked unit 0x%08X box-selected (slot -1 -> 0)\n",
                        SafeGetHandle(obj));
            return 0;
        }

        // TurretCraft vtable slot 14 (CanCommand, +0x38), game thread: every
        // vtable+0x38 caller on a gun tower (GetCommand, SelectOne/SelectAdd,
        // BroadcastCommand). Stock first; while RtsGunTowerOrders is active an
        // own unpowered tower is refused and an own powered one on its ctor
        // record accepted. Fails closed on any unreadable field (an unreadable
        // power source counts as unpowered).
        bool __fastcall TowerCanCommandHook(void* self, void* /*edx*/)
        {
            const bool stock = g_FnTowerCanCommand(self);
            if (!self || !g_GunTowerOrdersActive.load(std::memory_order_acquire))
                return stock;
            const uintptr_t base = reinterpret_cast<uintptr_t>(self);
            const bool playerTeam = IsPlayerTeam(self);
            const bool powered = ReadPtr(base + kTowerPowerSourceOffset) != nullptr;
            const uintptr_t flagsBlock = reinterpret_cast<uintptr_t>(ReadPtr(base + kCanCommandFlagsPtrOffset));
            int flags = 0;
            int first = 0;
            int what = 0;
            if (!flagsBlock || !ReadInt(flagsBlock + kCanCommandFlagsOffset, flags) ||
                !ReadInt(base + RtsPlacement::kCurrentRecordOffset, first) ||
                !ReadInt(base + RtsPlacement::kCurrentRecordOffset + RtsPlacement::kRecordWhatOffset, what))
                return stock && !(playerTeam && !powered);
            return Policy::GunTowerCanCommand(stock, true, playerTeam, self == UserObject(),
                                              (flags & kCanCommandRefuseFlag) != 0,
                                              ReadPtr(base + kAiProcessOffset) != nullptr, powered, first, what);
        }

        // TurretCraft vtable slot 13 (GetCommand(target), +0x34), game thread:
        // stock GetCommand 0x0045BBE0 asks the first selected unit what a
        // click on the target means. Stock is 0x00435A40 (always 0); while
        // active a tower takes Craft::GetCommand's CMD_ATTACK answer, the
        // one a selected wingman gives over an enemy.
        int __fastcall TowerGetCommandHook(void* self, void* /*edx*/, void* target)
        {
            const int stock = g_FnTowerGetCommand(self, target);
            if (stock != 0 || !self || !target || !g_GunTowerOrdersActive.load(std::memory_order_acquire))
                return stock;
            return Policy::GunTowerTargetCommand(stock, true, g_FnCraftGetCommand(self, target));
        }

        // Entered in place of `call GetEmptyVehicle` at 0x005A4559
        // (PersonProcess::DoWait, game thread).
        void* __cdecl PersonDoWaitGetEmptyVehicleHook(void* owner, const float* rangeSq, void* exclude)
        {
            if (!owner || !g_PersonOrdersActive.load(std::memory_order_acquire))
                return g_FnGetEmptyVehicle(owner, rangeSq, exclude);
            const uintptr_t base = reinterpret_cast<uintptr_t>(owner);
            int current = 0;
            int pending = 0;
            const bool playerTeam = IsPlayerTeam(owner);
            const bool isUser = owner == UserObject();
            const uint32_t ownerHandle = SafeGetHandle(owner);
            bool suppress = false;
            if (ReadInt(base + RtsPlacement::kCurrentRecordOffset + RtsPlacement::kRecordWhatOffset, current) &&
                ReadInt(base + RtsPlacement::kPendingRecordOffset + RtsPlacement::kRecordWhatOffset, pending))
            {
                // An idle person leaves the touched set: a later Lua/AIP order
                // on it stays stock until the player selects it again.
                const bool touched = TakePersonTouched(ownerHandle, Policy::IsIdle(current, pending));
                suppress = Policy::SuppressPersonGetIn(true, playerTeam, isUser, touched, current, pending);
            }
            if (suppress)
            {
                // Change-only: DoWait runs every AI tick.
                static uint32_t s_lastHandle = 0;
                static int s_lastWhat = -1;
                const uint32_t handle = ownerHandle;
                const int what = current != 0 ? current : pending;
                if (handle != s_lastHandle || what != s_lastWhat)
                {
                    s_lastHandle = handle;
                    s_lastWhat = what;
                    PersonLog(L"[RTS] person orders: seat search skipped handle=0x%08X what=%d/%d\n", handle,
                                current, pending);
                }
                return nullptr;
            }
            void* const vehicle = g_FnGetEmptyVehicle(owner, rangeSq, exclude);
            if (vehicle && playerTeam && !isUser)
                PersonLog(L"[RTS] person orders: person handle=0x%08X gets in craft handle=0x%08X\n",
                            SafeGetHandle(owner), SafeGetHandle(vehicle));
            return vehicle;
        }

        // ---- Quick commands --------------------------------------------------

        bool QuickHooksReady()
        {
            return g_SharedReady && g_HoldKeyReady && g_FnSetCommandObj != nullptr && g_FnEnemyP != nullptr;
        }

        bool QuickAvailableNow()
        {
            return IsSinglePlayerSession() && QuickHooksReady();
        }

        const char* QuickName(Policy::KeyId id)
        {
            switch (id)
            {
            case Policy::KeyId::QuickFollowMe: return "follow me";
            case Policy::KeyId::QuickDefendMe: return "defend me";
            case Policy::KeyId::QuickAttackTarget: return "attack target";
            case Policy::KeyId::QuickStop: return "stop";
            default: return "?";
            }
        }

        // One quick order for the selected own units (Policy::QuickOrderFor):
        // each unit that can be commanded and, when the order names a mode,
        // holds it in its ModeList gets the stock SetCommand; the player's own
        // vehicle never does. The selection is kept. Returns the ordered count
        // and sets `refused` to the own units that could not take it.
        int QuickOrderSelection(const Policy::QuickOrder& order, void* user, void* target, int& refused)
        {
            refused = 0;
            uint32_t handles[Policy::kSelectCapacity];
            const int n = ReadSelection(handles);
            uint32_t orderedHandles[Policy::kSelectCapacity];
            int ordered = 0;
            for (int i = 0; i < n; ++i)
            {
                void* const obj = SafeGetObj(handles[i]);
                if (!obj || obj == user || !IsPlayerTeam(obj))
                    continue;
                if (obj == target) // a unit cannot attack or follow itself
                {
                    ++refused;
                    continue;
                }
                bool ok = SafeCanCommand(obj);
                if (ok && order.mode != Policy::kModeNone)
                {
                    Policy::ModeList own;
                    ok = ReadModeList(obj, own) && Policy::UnitTakesMode(own, order.mode);
                }
                if (ok)
                    ok = order.needsTarget ? SafeSetCommandObj(obj, order.what, target)
                                           : SafeSetCommand(obj, order.what);
                if (!ok)
                {
                    ++refused;
                    continue;
                }
                orderedHandles[ordered++] = handles[i];
            }
            if (ordered > 0)
            {
                if (order.needsTarget)
                    NotifyRtsMarkersCommand(order.what, target); // Stop gets no ping
                NoteRtsOrderQueuePlainOrder(orderedHandles, ordered);
            }
            return ordered;
        }

        void DoQuickCommand(Policy::KeyId id)
        {
            if (!QuickAvailableNow())
                return;
            const Policy::QuickOrder order = Policy::QuickOrderFor(id);
            void* const user = UserObject();
            if (order.what == 0 || !user)
                return;
            void* target = nullptr;
            if (order.onPlayer)
                target = user;
            else if (order.needsTarget)
            {
                int handle = 0;
                ReadInt(reinterpret_cast<uintptr_t>(user) + kGameObjectTargetHandleOffset, handle);
                target = handle != 0 ? SafeGetObj(static_cast<uint32_t>(handle)) : nullptr;
                // The stock attack rule (ControlPanelEnemyPAttackOrderHook): an
                // enemy, or team 0 under AllowNeutralAttackOrders; never the
                // player's own team, so an ally is refused.
                int targetTeam = -1;
                if (target && user)
                {
                    const bool teamRead =
                        ReadInt(reinterpret_cast<uintptr_t>(target) + kGameObjectActualTeamOffset, targetTeam);
                    if (!teamRead || !Policy::QuickAttackTargetAllowed(IsPlayerTeam(target), SafeEnemyP(user, target),
                                                                       targetTeam, g_AllowNeutralAttackOrders))
                        target = nullptr;
                }
            }
            int refused = 0;
            int ordered = 0;
            if (!order.needsTarget || (target && target != user))
                ordered = QuickOrderSelection(order, user, target, refused);
            if (ordered == 0)
                SafePlaySound(kRefuseSound);
            LogBudgeted(L"[RTS] quick %hs: %d unit(s) ordered, %d refused\n", QuickName(id), ordered, refused);
        }

        // The Defend entry was chosen (mouse or its number key). With Shift
        // held and the alternate on, Hold replaces opening the submenu.
        bool __cdecl DefendClickDecide(void* panel)
        {
            if (!g_HoldMenuActive.load(std::memory_order_acquire) ||
                reinterpret_cast<uintptr_t>(panel) != g_ControlPanelAddr || GetKeyState(VK_SHIFT) >= 0 ||
                !HoldAvailableNow())
                return false;
            const int held = HoldSelection();
            if (held <= 0)
                return false;
            SafePlayClick();
            SafeSelectNone(panel);
            LogBudgeted(L"[RTS] Shift+Defend: %d unit(s) holding\n", held);
            return true;
        }

        const char* __cdecl ModeLabelDecide(const char* section, const char* key, int mode)
        {
            const char* const stock = g_FnLocalize(section, key);
            const MruClassPolicy::Action mru = MruClassPolicy::ActionForMode(mode);
            if (mru != MruClassPolicy::Action::None && SelectionHasMruMenu())
            {
                try
                {
                    const char* text = stock;
                    switch (mru)
                    {
                    case MruClassPolicy::Action::DropRepair:
                        text = ShimText("openshim_ui:mru_drop_repair_label", "Drop Repair");
                        break;
                    case MruClassPolicy::Action::DropAmmo:
                        text = ShimText("openshim_ui:mru_drop_ammo_label", "Drop Ammo");
                        break;
                    default:
                        text = SelectionMrusAllDeployed()
                            ? ShimText("openshim_ui:mru_undeploy_label", "Undeploy")
                            : ShimText("openshim_ui:mru_deploy_label", "Deploy");
                        break;
                    }
                    return text && text[0] ? text : stock;
                }
                catch (...)
                {
                    return stock;
                }
            }
            if (Policy::ShowHuntBuildingsLabel(mode) && SelectionHasHuntBuildingsUnit())
            {
                try
                {
                    const char* const text =
                        ShimText("openshim_ui:rts_hunt_buildings_label", "Hunt");
                    return text && text[0] ? text : stock;
                }
                catch (...)
                {
                    return stock;
                }
            }
            if (mode == Policy::kModeGoToNav)
            {
                if (!Policy::ShowBuildAtNavLabel(g_BuildNavActive.load(std::memory_order_acquire), mode,
                                                 SelectionHasPickedRig()))
                    return stock;
                try
                {
                    const char* const build = ShimText("openshim_ui:rts_build_at_nav_label", "Build at Nav");
                    return build && build[0] ? build : stock;
                }
                catch (...)
                {
                    return stock;
                }
            }
            if (!Policy::ShowHoldLabel(g_HoldMenuActive.load(std::memory_order_acquire),
                                       GetKeyState(VK_SHIFT) < 0, mode) ||
                !HoldAvailableNow())
                return stock;
            try
            {
                const char* const hold = ShimText("openshim_ui:rts_hold_label", "Hold");
                return hold && hold[0] ? hold : stock;
            }
            catch (...)
            {
                return stock;
            }
        }

#if defined(_M_IX86)
        // Entered in place of `call PlayGlobalSound("mnu_next.wav",0,0,0)` at
        // 0x004A50B9, the Defend entry's click (ControlPanel::Render, mode
        // [ebp-0x28C] == 0x11, this [ebp-0x244]; RtsDefendClickSoundCall).
        // Stock: tail-jump to the sound and fall through to opening the
        // submenu. Hold: drop the return address and the four cdecl
        // arguments and resume where the stock branch jumps (0x004A5141).
        __declspec(naked) void DefendClickThunk()
        {
            __asm
            {
                mov eax, dword ptr [ebp - 0x244]
                push eax
                call DefendClickDecide
                add esp, 4
                test al, al
                jnz handled
                jmp dword ptr [g_PlaySoundAddr]
            handled:
                add esp, 0x14
                jmp dword ptr [g_DefendClickResumeAddr]
            }
        }

        // Entered in place of `call UiLocalize("names", modeName)` at
        // 0x004A57BE (cdecl, [esp+4] section, [esp+8] key); the mode is
        // [ebp-0x28C] in ControlPanel::Render's frame (RtsModeLabelLocalizeCall).
        __declspec(naked) void ModeLabelThunk()
        {
            __asm
            {
                mov eax, dword ptr [ebp - 0x28C]
                push eax
                push dword ptr [esp + 0x0C]
                push dword ptr [esp + 0x0C]
                call ModeLabelDecide
                add esp, 0x0C
                ret
            }
        }
#endif

        // ---- key actions (tick, game thread) -----------------------------------

        void DoRemoteTarget()
        {
            void* const user = UserObject();
            if (!user)
                return;
            uint32_t handles[Policy::kSelectCapacity];
            const int n = ReadSelection(handles);
            uint32_t own[Policy::kSelectCapacity];
            int count = 0;
            for (int i = 0; i < n; ++i)
            {
                void* const obj = SafeGetObj(handles[i]);
                if (obj && obj != user && IsPlayerTeam(obj))
                    own[count++] = handles[i];
            }
            int current = 0;
            ReadInt(reinterpret_cast<uintptr_t>(user) + kGameObjectTargetHandleOffset, current);
            const uint32_t next = Policy::NextInCycle(own, count, static_cast<uint32_t>(current));
            void* const target = SafeGetObj(next);
            if (!target)
                return;
            if (SafeSetTarget(user, target))
                LogBudgeted(L"[RTS] target -> selected unit 0x%08X (%d selected)\n", next, count);
        }

        bool EditorActive();
        bool WorldInteractive();

        // ---- follow camera (satellite view) -----------------------------------

        bool SafeOverViewSetObject(void* obj)
        {
            if (!g_FnOverViewSetObject || !g_OverViewAddr || !obj)
                return false;
            __try
            {
                g_FnOverViewSetObject(reinterpret_cast<void*>(static_cast<uintptr_t>(g_OverViewAddr)), obj);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        void StopFollow(const char* why)
        {
            if (g_FollowHandle == 0)
                return;
            LogBudgeted(L"[RTS] follow camera off (%hs) 0x%08X\n", why, g_FollowHandle);
            g_FollowHandle = 0;
        }

        // The key (gate: the option is on and the satellite view is up).
        void DoFollowKey()
        {
            void* const user = UserObject();
            uint32_t handles[Policy::kSelectCapacity];
            const int n = ReadSelection(handles);
            uint32_t firstOwn = 0;
            for (int i = 0; i < n && firstOwn == 0; ++i)
            {
                void* const obj = SafeGetObj(handles[i]);
                if (obj && obj != user && IsPlayerTeam(obj))
                    firstOwn = handles[i];
            }
            const uint32_t userHandle = user ? SafeGetHandle(user) : 0;
            const uint32_t next = Policy::FollowKeyTarget(firstOwn, userHandle, g_FollowHandle);
            if (next == 0)
            {
                StopFollow("key");
                return;
            }
            void* const obj = SafeGetObj(next);
            if (!obj || !SafeOverViewSetObject(obj))
            {
                LogBudgeted(L"[RTS] follow camera: could not centre on 0x%08X\n", next);
                return;
            }
            g_FollowHandle = next;
            LogBudgeted(L"[RTS] follow camera on 0x%08X (%hs)\n", next, next == userHandle ? "player" : "selected unit");
        }

        // Every frame while following (frameStarted drain): re-centre the
        // overview on the unit. Whether this lands before or after the stock
        // pan step is UNVERIFIED live (Docs/RTS_COMMANDS.md).
        void TickFollowCamera()
        {
            if (g_FollowHandle == 0)
                return;
            void* const obj = SafeGetObj(g_FollowHandle);
            const Policy::FollowTick tick = Policy::ClassifyFollowTick(
                g_FollowActive.load(std::memory_order_acquire), IsSatelliteOverviewActive(),
                WorldInteractive() && !EditorActive(), obj != nullptr);
            if (tick == Policy::FollowTick::Hold)
                return;
            if (tick != Policy::FollowTick::Recenter)
            {
                StopFollow(Policy::FollowTickName(tick));
                return;
            }
            if (!SafeOverViewSetObject(obj))
                StopFollow("SetObject faulted");
        }

        void DoBuildingCycle()
        {
            void* const user = UserObject();
            if (!user)
                return;
            const size_t n = SnapshotObjects(g_ObjectScratch, kMaxObjects);
            uint32_t buildings[512];
            int count = 0;
            for (size_t i = 0; i < n && count < static_cast<int>(sizeof(buildings) / sizeof(buildings[0])); ++i)
            {
                void* const obj = g_ObjectScratch[i];
                if (obj == user || !IsPlayerTeam(obj))
                    continue;
                const uintptr_t vtable = reinterpret_cast<uintptr_t>(ReadPtr(reinterpret_cast<uintptr_t>(obj)));
                RttiNameBuffer name;
                if (!vtable ||
                    !Policy::IsBaseStructure(VtableDerivesFrom(vtable, ".?AVBuilding@@"), RttiName(obj, name)))
                    continue;
                const uint32_t handle = SafeGetHandle(obj);
                if (handle != 0)
                    buildings[count++] = handle;
            }
            Policy::SortNewestFirst(buildings, count);
            int current = 0;
            ReadInt(reinterpret_cast<uintptr_t>(user) + kGameObjectTargetHandleOffset, current);
            const uint32_t next = Policy::NextInCycle(buildings, count, static_cast<uint32_t>(current));
            void* const target = SafeGetObj(next);
            if (!target)
                return;
            if (SafeSetTarget(user, target))
                LogBudgeted(L"[RTS] target -> building 0x%08X (%d buildings)\n", next, count);
        }

        bool IsLiveObject(void* obj, size_t snapshotCount)
        {
            for (size_t i = 0; i < snapshotCount; ++i)
            {
                if (g_ObjectScratch[i] == obj)
                    return true;
            }
            return false;
        }

        void DoAreaSelect(bool wide)
        {
            const size_t n = SnapshotObjects(g_ObjectScratch, kMaxObjects);
            if (n == 0)
                return;
            uint32_t selected[Policy::kSelectCapacity];
            const int selectedCount = ReadSelection(selected);

            // Family: the reticle object when it is an own commandable unit
            // with a family, else the first selected unit.
            void* const picked = ReadPtr(g_ReticleAddr + kReticleObjectOffset);
            const bool pickedLive = picked && IsLiveObject(picked, n);
            Policy::Family family = Policy::Family::None;
            RttiNameBuffer name;
            const bool persons = g_PersonOrdersActive.load(std::memory_order_acquire);
            if (pickedLive && IsPlayerTeam(picked) && SafeCanCommand(picked))
                family = Policy::ClassifyFamilyWithPersons(RttiName(picked, name), persons);
            void* first = nullptr;
            if (selectedCount > 0)
                first = SafeGetObj(selected[0]);
            if (family == Policy::Family::None && first)
                family = Policy::ClassifyFamilyWithPersons(RttiName(first, name), persons);
            if (family == Policy::Family::None)
            {
                LogBudgeted(L"[RTS] area select: no unit family under the reticle or selected\n");
                return;
            }

            // Centre: the reticle object, else the ground under the reticle,
            // else (satellite view, sky) the first selected unit.
            float centre[3] = {};
            bool haveCentre = pickedLive && SafeGetPosition(picked, centre);
            if (!haveCentre)
            {
                const uintptr_t ground = reinterpret_cast<uintptr_t>(ReadPtr(g_ReticleAddr + kReticleGroundPosOffset));
                haveCentre = ground && ReadBytes(ground, centre, sizeof(centre));
            }
            if (!haveCentre)
                haveCentre = first && SafeGetPosition(first, centre);
            if (!haveCentre)
                return;

            static Policy::AreaCandidate candidates[kMaxObjects];
            int candidateCount = 0;
            for (size_t i = 0; i < n; ++i)
            {
                void* const obj = g_ObjectScratch[i];
                if (!IsPlayerTeam(obj) || obj == UserObject())
                    continue;
                const Policy::Family f = Policy::ClassifyFamilyWithPersons(RttiName(obj, name), persons);
                if (f != family)
                    continue;
                Policy::AreaCandidate& c = candidates[candidateCount];
                c.handle = SafeGetHandle(obj);
                c.family = f;
                c.ownCommandable = c.handle != 0 && SafeCanCommand(obj) && SafeGetPosition(obj, c.pos);
                if (c.ownCommandable)
                    ++candidateCount;
            }
            uint32_t add[Policy::kSelectCapacity];
            const float radius = wide ? Policy::kAreaRadiusWide : Policy::kAreaRadius;
            const int count = Policy::PlanAreaAdd(selected, selectedCount, candidates, candidateCount, family, centre,
                                                  radius, add, Policy::kSelectCapacity);
            int added = 0;
            for (int i = 0; i < count; ++i)
            {
                // Re-read: SelectAdd appends with no room check.
                int now = 0;
                if (!ReadInt(g_ControlPanelAddr + kSelectNumOffset, now) || now >= Policy::kSelectCapacity)
                    break;
                void* const obj = SafeGetObj(add[i]);
                if (obj)
                    PrepareSelect(obj, family);
                if (obj && SafeSelectAdd(reinterpret_cast<void*>(g_ControlPanelAddr), obj))
                    ++added;
            }
            LogBudgeted(L"[RTS] area select (%hs, %.0f m): %d added to %d selected\n", Policy::FamilyName(family),
                        radius, added, selectedCount);
        }

        // ---- idle units --------------------------------------------------------

        // GameObject::aiProcess is kAiProcessOffset (above);
        // ScavengerProcess curState +0x1C and task +0x58; RecycleTask curState
        // +0x48 (SCAVENGER_RETARGET_RE_20261117.md sections 1 and 5).
        constexpr uintptr_t kScavProcessStateOffset = 0x1C;
        constexpr uintptr_t kScavProcessTaskOffset = 0x58;
        constexpr uintptr_t kRecycleTaskStateOffset = 0x48;

        struct ScavStateCache
        {
            uint32_t handle;
            int process;
            int recycle;
        };
        ScavStateCache g_ScavStateCache[16] = {};
        volatile LONG g_ScavStateLogBudget = 300;

        // Player-team scavengers run ScavengerFriend, AI-team ones
        // ScavengerEnemy; both derive from ScavengerProcess and add no fields
        // (1.5 decomp: their constructors only swap the vtable).
        bool IsScavengerProcessName(const char* name)
        {
            return std::strcmp(name, ".?AVScavengerFriend@@") == 0 ||
                   std::strcmp(name, ".?AVScavengerEnemy@@") == 0 ||
                   std::strcmp(name, ".?AVScavengerProcess@@") == 0;
        }

        // True while a scavenger's AI process is working on scrap. Logs each
        // change of (process state, recycle state) per scavenger.
        bool ScavengerBusy(void* obj, uint32_t handle)
        {
            int processState = -1;
            int recycleState = -1;
            bool recycleTask = false;
            void* const process = ReadPtr(reinterpret_cast<uintptr_t>(obj) + kAiProcessOffset);
            RttiNameBuffer name;
            const char* processName = process ? RttiName(process, name) : nullptr;
            if (processName && IsScavengerProcessName(processName) &&
                ReadInt(reinterpret_cast<uintptr_t>(process) + kScavProcessStateOffset, processState))
            {
                void* const task = ReadPtr(reinterpret_cast<uintptr_t>(process) + kScavProcessTaskOffset);
                RttiNameBuffer taskName;
                const char* taskRtti = task ? RttiName(task, taskName) : nullptr;
                recycleTask = taskRtti && std::strcmp(taskRtti, ".?AVRecycleTask@@") == 0;
                if (recycleTask && !ReadInt(reinterpret_cast<uintptr_t>(task) + kRecycleTaskStateOffset, recycleState))
                    recycleTask = false;
            }
            ScavStateCache* slot = nullptr;
            for (ScavStateCache& c : g_ScavStateCache)
            {
                if (c.handle == handle)
                {
                    slot = &c;
                    break;
                }
                if (!slot && c.handle == 0)
                    slot = &c;
            }
            if (!slot)
                slot = &g_ScavStateCache[handle % 16];
            if ((slot->handle != handle || slot->process != processState || slot->recycle != recycleState) &&
                InterlockedDecrement(&g_ScavStateLogBudget) >= 0)
                Log(L"[RTS] scav state handle=0x%08X process=%hs/%d recycle=%d\n", handle,
                    processName ? processName : "?", processState, recycleState);
            *slot = { handle, processState, recycleState };
            return Policy::ScavengerGathering(processState, recycleTask, recycleState);
        }

        // The eligibility the idle features and the ammo alert share.
        // False unless it is an alive (in the object list snapshot), own,
        // commandable unit of a known family (so never a building), and not
        // the player's own piloted object (as DoAreaSelect skips it).
        bool EvaluateOwnUnit(void* obj, void* user, uint32_t& handle, Policy::Family& family)
        {
            if (!obj || obj == user || !IsPlayerTeam(obj))
                return false;
            RttiNameBuffer name;
            family = Policy::ClassifyFamilyWithPersons(RttiName(obj, name),
                                                       g_PersonOrdersActive.load(std::memory_order_acquire));
            if (!Policy::IdleTracksFamily(family) || !SafeCanCommand(obj))
                return false;
            handle = SafeGetHandle(obj);
            return handle != 0;
        }

        // The idle state of an EvaluateOwnUnit unit.
        bool ReadIdleState(void* obj, uint32_t handle, Policy::Family family, bool& idle, int& current, int& pending)
        {
            const uintptr_t base = reinterpret_cast<uintptr_t>(obj);
            if (!ReadInt(base + RtsPlacement::kCurrentRecordOffset + RtsPlacement::kRecordWhatOffset, current) ||
                !ReadInt(base + RtsPlacement::kPendingRecordOffset + RtsPlacement::kRecordWhatOffset, pending))
                return false;
            idle = Policy::IsIdle(current, pending);
            if (idle && family == Policy::Family::Scavenger && ScavengerBusy(obj, handle))
                idle = false;
            return true;
        }

        // Reads one object for the idle features (EvaluateOwnUnit, then its
        // idle state).
        bool EvaluateIdleUnit(void* obj, void* user, uint32_t& handle, bool& idle, int& current, int& pending,
                              Policy::Family& family)
        {
            return EvaluateOwnUnit(obj, user, handle, family) &&
                   ReadIdleState(obj, handle, family, idle, current, pending);
        }

        // The first letter of the player's current object's ODF name (BZP
        // GetNation), through engine_flames.cpp's TryGetCraftOdfName; '\0'
        // when unreadable (the policy then picks the American clip).
        char PlayerNation(void* user)
        {
            char odf[16] = {};
            return user && TryGetCraftOdfName(user, odf, sizeof(odf)) ? odf[0] : '\0';
        }

        void DoIdleSelect(bool all)
        {
            void* const panel = reinterpret_cast<void*>(g_ControlPanelAddr);
            void* const user = UserObject();
            static uint32_t idleHandles[Policy::kIdleTrackCapacity];
            int idleCount = 0;
            const size_t n = SnapshotObjects(g_ObjectScratch, kMaxObjects);
            for (size_t i = 0; i < n && idleCount < Policy::kIdleTrackCapacity; ++i)
            {
                uint32_t handle = 0;
                bool idle = false;
                int current = 0;
                int pending = 0;
                Policy::Family family = Policy::Family::None;
                if (EvaluateIdleUnit(g_ObjectScratch[i], user, handle, idle, current, pending, family) && idle)
                    idleHandles[idleCount++] = handle;
            }
            Policy::SortHandlesAscending(idleHandles, idleCount);
            uint32_t pick[Policy::kSelectCapacity];
            const int count =
                Policy::PlanIdleSelect(idleHandles, idleCount, g_LastIdlePick, all, pick, Policy::kSelectCapacity);
            int added = 0;
            if (count > 0 && SafeSelectNone(panel))
            {
                for (int i = 0; i < count; ++i)
                {
                    // Re-read: SelectAdd appends with no room check.
                    int now = 0;
                    if (!ReadInt(g_ControlPanelAddr + kSelectNumOffset, now) || now >= Policy::kSelectCapacity)
                        break;
                    void* const obj = SafeGetObj(pick[i]);
                    if (obj && IsPersonObject(obj))
                        PrepareSelect(obj, Policy::Family::Person);
                    if (obj && SafeSelectAdd(panel, obj))
                        ++added;
                }
            }
            const uint32_t first = count > 0 ? pick[0] : 0;
            Log(L"[RTS] idle unit select n=%d picked=0x%08X shift=%d\n", idleCount, first, all ? 1 : 0);
            if (added > 0)
            {
                g_LastIdlePick = pick[count - 1];
                SafePlayClick();
            }
            else
            {
                SafePlaySound(kRefuseSound);
            }
        }

        // The scrap-full alert: the local team's scrap against its maximum
        // (Policy::ScrapFullDetector).
        void ScanScrapAlert(void* user, ULONGLONG now)
        {
            void* const team = SafeGetLocalTeam();
            int scrap = 0;
            int maxScrap = 0;
            if (!team || !SafeGetValue(g_FnGetScrap, team, scrap) || !SafeGetValue(g_FnGetMaxScrap, team, maxScrap))
                return;
            if (!g_ScrapDetector.Observe(scrap, maxScrap, now))
                return;
            SafePlaySound(Policy::ScrapFullAlertSound(PlayerNation(user)));
            if (InterlockedDecrement(&g_AlertLogBudget) >= 0)
                Log(L"[RTS] scrap full alert scrap=%d/%d\n", scrap, maxScrap);
        }

        // Auto resupply ([Gameplay] RtsAutoResupply, v3 2026-12-12): own
        // depleted units - player and AI teams alike - are serviced by their
        // team's buildings.
        //   * idle + under fire + deficit -> walk to the nearest repair depot
        //     (hangar) or supply depot; no pod calls mid-battle (user).
        //   * still for kResupplyStillMs + deficit -> the stock Get Repair /
        //     Get Reload order (menu modes 5 and 6, the calls
        //     ControlPanel::DispatchMode makes): the team's armory catapults
        //     an aprepa / apammo pod to the unit. Each trigger sends two
        //     requests and re-sends while the unit stays below its
        //     thresholds (user). No idle gate: units with standing orders
        //     (Follow, Defend, ...) also get pods (v3, user's live match -
        //     pods do not change orders); only the under-fire walks above
        //     stay order-free-only.
        //   * minelayers out of mines -> the stock reload order instead of
        //     the lay task walking its pattern empty (user).
        // Everything after an order is stock.
        constexpr ULONGLONG kAutoResupplyCooldownMs = 10000; // re-send window while below thresholds (user)
        constexpr ULONGLONG kMinelayerDryGraceMs = 3000;     // estimate: stop the grind after this long dry
        constexpr ULONGLONG kMinelayerReloadCooldownMs = 30000;
        constexpr ULONGLONG kApcReloadCooldownMs = 60000;   // APC soldier-reload trip re-check
        constexpr ULONGLONG kScrapReleaseCooldownMs = 15000; // scrap-pile release re-check

        struct ResupplyCooldown
        {
            struct Entry
            {
                uint32_t handle;
                ULONGLONG ms;
            };
            Entry entries[Policy::kIdleTrackCapacity] = {};
            int count = 0;
            void Clear() { count = 0; }
            bool Ready(uint32_t handle, ULONGLONG now, ULONGLONG windowMs = kAutoResupplyCooldownMs) const
            {
                for (int i = 0; i < count; ++i)
                    if (entries[i].handle == handle)
                        return now - entries[i].ms >= windowMs;
                return true;
            }
            void Note(uint32_t handle, ULONGLONG now)
            {
                for (int i = 0; i < count; ++i)
                    if (entries[i].handle == handle)
                    {
                        entries[i].ms = now;
                        return;
                    }
                if (count >= Policy::kIdleTrackCapacity)
                    --count; // drop the oldest slot's occupant
                else if (count > 0)
                    std::memmove(&entries[1], &entries[0], sizeof(Entry) * static_cast<size_t>(count));
                entries[0] = { handle, now };
                ++count;
            }
        };
        ResupplyCooldown g_ResupplyCooldown;
        ResupplyCooldown g_AirborneCooldown;
        ResupplyCooldown g_PilotCooldown;
        ResupplyCooldown g_HowitzerCooldown;
        ResupplyCooldown g_HuntResumeCooldown;
        ResupplyCooldown g_ScrapReleaseCooldown;
        ResupplyCooldown g_BuildRaidCooldown;
        ResupplyCooldown g_SiegeCooldown;
        long g_ResupplyLogBudget = 0;
        volatile long g_SiegeLogBudget = 96;
        constexpr ULONGLONG kSiegeCooldownMs = 15000;
        constexpr unsigned long long kSiegeMemoryFreshMs = 90000ull;

        // ---- resupply v2 helpers (2026-12-12) --------------------------------
        // World position read for the still gate and the retreat orders (raw
        // reads, like service_depot.cpp's SafeReadPosition).
        bool SafeReadObjectPosition(void* obj, float& x, float& y, float& z)
        {
            __try
            {
                const uint8_t* base = static_cast<const uint8_t*>(obj);
                x = *reinterpret_cast<const volatile float*>(base + kObjectPosXOffset);
                y = *reinterpret_cast<const volatile float*>(base + kObjectPosYOffset);
                z = *reinterpret_cast<const volatile float*>(base + kObjectPosZOffset);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        // Service buildings: classLabel "repairdepot" (hangar) repairs,
        // "supplydepot" (supply) reloads; the "servicedepot" alias
        // (service_depot.cpp) does both; "armory" launches pods.
        constexpr uint8_t kSiteRepair = 1;
        constexpr uint8_t kSiteSupply = 2;
        constexpr uint8_t kSiteArmory = 4;
        constexpr uint8_t kSitePilots = 8; // barracks or recycler: the APC soldier source
        constexpr int kMaxServiceSites = 64;

        struct ServiceSite
        {
            uint8_t team;
            uint8_t kinds; // kSiteRepair | kSiteSupply | kSiteArmory | kSitePilots
            float x;
            float y;
            float z;
            float r; // footprint radius (m), for the approach-slot target
            void* obj; // 1.1.0.262: the site's game object (direct armory pod order)
        };

        bool TeamHasServiceSite(int team, const ServiceSite* sites, int count, uint8_t kind)
        {
            for (int i = 0; i < count; ++i)
                if (sites[i].team == team && (sites[i].kinds & kind) != 0)
                    return true;
            return false;
        }

        const ServiceSite* NearestServiceSite(int team, const ServiceSite* sites, int count, uint8_t kind,
                                              float x, float z)
        {
            const ServiceSite* best = nullptr;
            float bestD2 = 0.0f;
            for (int i = 0; i < count; ++i)
            {
                if (sites[i].team != team || (sites[i].kinds & kind) == 0)
                    continue;
                const float dx = sites[i].x - x;
                const float dz = sites[i].z - z;
                const float d2 = dx * dx + dz * dz;
                if (!best || d2 < bestD2)
                {
                    best = &sites[i];
                    bestD2 = d2;
                }
            }
            return best;
        }

        // Nearest site of a kind for the team, as a squared XZ distance;
        // false (and the caller's -1.0 sentinel) when the team has none.
        bool NearestServiceDistSq(int team, const ServiceSite* sites, int count, uint8_t kind, float x, float z,
                                  double& outD2)
        {
            const ServiceSite* const best = NearestServiceSite(team, sites, count, kind, x, z);
            if (!best)
                return false;
            const double dx = static_cast<double>(best->x) - static_cast<double>(x);
            const double dz = static_cast<double>(best->z) - static_cast<double>(z);
            outD2 = dx * dx + dz * dz;
            return true;
        }

        // The retreat order uses GameObject::SetCommand(where) with AiCommand
        // 3 (go to a ground position). The engine row binds on first use; RTS
        // Build at Nav binds the same row when that feature is enabled.
        bool EnsureSetCommandWhereBound()
        {
            if (g_FnNavSetCommandWhere)
                return true;
            const HookEngine::EngineRow rows[] = {
                { "GameObjectSetCommandWhere", &g_NavSetCommandWhereAddr },
            };
            if (!HookEngine::BindEngineRows("RTS resupply retreat", rows) || g_NavSetCommandWhereAddr == 0)
                return false;
            g_FnNavSetCommandWhere = reinterpret_cast<FnSetCommandWhere>(g_NavSetCommandWhereAddr);
            return true;
        }

        // Per-unit tracking for the v2 rules: last health (a drop = under
        // fire), last position and move time (the ~1 minute still gate), and
        // the dry-since time for minelayers with no mines left.
        constexpr int kUnitTrackCapacity = 512;
        struct UnitTrack
        {
            uint32_t handle;
            float lastHealth;
            float lastX;
            float lastZ;
            ULONGLONG lastMoveMs;
            int lastAmmo;       // ammo at the previous scan; a change = firing / pod pickup
            ULONGLONG lastFireMs;
            ULONGLONG underFireUntilMs;
            ULONGLONG drySinceMs;
            int detourSide;     // last sidestep side (+1/-1) for the path layer
            ULONGLONG shimGoToMs; // last Go To issued by the shim itself (1.1.0.186)
            float shimGoToX;
            float shimGoToZ;
            // 1.1.0.297: the destination the player gave this unit (a manual
            // Go To, or the exact spot our terrain rescue resumed it to) so the
            // manual-order rule holds after our own resume re-issues the order.
            float playerDestX;
            float playerDestZ;
            ULONGLONG playerDestMs;
            int savedWhat;      // the targeted order an override pulled us off
            uint32_t savedWho;  // its target handle; 0 = nothing captured
            ULONGLONG savedSinceMs;
            // Service stay (1.1.0.189): at a supply depot / hangar until full.
            ULONGLONG staySinceMs;
            ULONGLONG stayGainMs;
            float stayHealth;
            int stayAmmo;
            ULONGLONG stayBlockedUntilMs;
        };
        UnitTrack g_UnitTracks[kUnitTrackCapacity];
        int g_UnitTrackCount = 0;

        UnitTrack& UnitTrackFor(uint32_t handle)
        {
            for (int i = 0; i < g_UnitTrackCount; ++i)
                if (g_UnitTracks[i].handle == handle)
                    return g_UnitTracks[i];
            if (g_UnitTrackCount >= kUnitTrackCapacity)
            {
                std::memmove(&g_UnitTracks[0], &g_UnitTracks[1],
                             sizeof(UnitTrack) * static_cast<size_t>(kUnitTrackCapacity - 1));
                --g_UnitTrackCount;
            }
            UnitTrack& track = g_UnitTracks[g_UnitTrackCount++];
            track = UnitTrack{};
            track.handle = handle;
            return track;
        }

        void NoteShimGoToOrder(void* obj, float x, float z)
        {
            if (!obj)
                return;
            const uint32_t handle = SafeGetHandle(obj);
            if (handle == 0)
                return;
            UnitTrack& track = UnitTrackFor(handle);
            track.shimGoToMs = GetTickCount64();
            track.shimGoToX = x;
            track.shimGoToZ = z;
        }

        // Remembers the unit's current targeted order before an override
        // replaces it; an already-saved order wins (the first override keeps
        // the player's intent, later service churn does not overwrite it).
        void CaptureOrderForResume(void* obj, UnitTrack& track, ULONGLONG now)
        {
            if (track.savedWhat != 0)
                return;
            int what = 0;
            int who = 0;
            if (!ReadInt(reinterpret_cast<uintptr_t>(obj) + kCurCmdWhatOffset, what) ||
                !ReadInt(reinterpret_cast<uintptr_t>(obj) + kCurCmdWhoOffset, who))
                return;
            if (!Policy::OrderResumable(what, static_cast<uint32_t>(who)))
                return;
            track.savedWhat = what;
            track.savedWho = static_cast<uint32_t>(who);
            track.savedSinceMs = now;
        }

        // Landed pods of one resupply scan, collected ONCE per pass (1.1.0.196
        // perf: the old NearestLandedPod ran TryGetCraftClassLabel over every
        // object in the snapshot for every unit and every pod kind, a
        // units x objects label storm - TryGetCraftClassLabel was 1% of the
        // game thread in the 1.1.0.195 sample).
        struct PodSite
        {
            void* obj;
            uint8_t team;
            uint8_t kind; // 1 repairkit, 2 ammopack
            float x;
            float y;
            float z;
        };
        constexpr int kMaxPodSites = 256;

        // Nearest friendly landed pod of the given classLabel within the
        // stock 30 m fallback radius (3D, so mid-flight arc pods hundreds of
        // metres up never qualify). Fills distSq; null when none.
        void* NearestLandedPod(int team, const char* label, float px, float py, float pz, double& distSq,
                               const PodSite* pods, int podCount)
        {
            distSq = -1.0;
            void* best = nullptr;
            if (pods == nullptr || label == nullptr)
                return nullptr;
            const uint8_t wantKind = std::strcmp(label, "repairkit") == 0 ? 1 : 2;
            for (int i = 0; i < podCount; ++i)
            {
                const PodSite& ps = pods[i];
                void* const other = ps.obj;
                if (!other || ps.team != team || ps.kind != wantKind)
                    continue;
                const float ox = ps.x;
                const float oy = ps.y;
                const float oz = ps.z;
                // Horizontal reach with only an extreme-height cutoff: pods
                // stacked on a turret or heap count at any stack height (user
                // 2026-12-25), mid-flight arc pods stay out.
                const double dx = ox - px;
                const double dy = oy - py;
                const double dz = oz - pz;
                if (dy > Policy::kPodStackVerticalReachMeters || dy < -Policy::kPodStackVerticalReachMeters)
                    continue;
                const double d2 = dx * dx + dz * dz;
                if (d2 > Policy::kPodNearRadiusSq)
                    continue; // the calm look-around; the policy picks per state
                if (best == nullptr || d2 < distSq)
                {
                    best = other;
                    distSq = d2;
                }
            }
            return best;
        }

        // Hand a parked pod's power to a deployed craft: Health/AmmoPowerup::
        // GivePower(pod, craft) is the engine's own pickup callback (applies
        // the repair/ammo, plays its sound and sets the pod's consumed flag).
        bool TryGiveParkedPodToCraft(void* pod, void* craft, bool repair)
        {
            const FnGivePower give = repair ? g_FnHealthGivePower : g_FnAmmoGivePower;
            if (!give || !pod || !craft)
                return false;
            bool applied = false;
            __try { applied = give(pod, craft); }
            __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
            return applied;
        }

        // ---- pathing awareness (1.1.0.180) ------------------------------------
        // Layers 1-4 of the "units see their surroundings" work; rules in
        // include/pathing_awareness_policy.h. The stock planner (AiPath over
        // the static terrain cell grid) is blind to buildings, craft and heaps:
        // it hands back a straight BAD_PATH line and the unit wedges. The shim
        // already owns the 250 ms object snapshot and the order calls, so:
        //  1. destinations are clearance-checked & candidate slots are scored
        //     with the engine's own plan (FindPlanForObject, BAD_PATH rejected);
        //  2. a Go To order that stalls beside a blocker gets a sidestep
        //     waypoint around it and the original destination is resumed;
        //  3. an idle friendly unit sitting in another unit's lane is nudged
        //     aside (yield);
        //  4. target choice uses the same plan-validated candidates.
        // Kill switch OPENSHIM_DISABLE_PATH_AWARENESS; SP only (the pass rides
        // the alerts scan and the resupply pass' move stamps).
        constexpr char kPathAwareKillSwitch[] = "OPENSHIM_DISABLE_PATH_AWARENESS";
        // AiPath layout (rts_placement_policy.h: count +4, points +8): the
        // path type sits at +0x10; 3 = BAD_PATH (ai_odf_tuning.cpp probe).
        constexpr size_t kPlanTypeOffset = 0x10;
        constexpr int kPlanBadType = 3;
        constexpr ULONGLONG kPathDetourCooldownMs = 8000;
        constexpr ULONGLONG kPathYieldCooldownMs = 15000;
        constexpr ULONGLONG kPathReplanCooldownMs = 12000;
        volatile long g_PathAwareLogBudget = 96;

        uint32_t g_PathFindPlanAddr = 0;
        uint32_t g_PathLengthAddr = 0;
        uint32_t g_PathDeleteAddr = 0;
        using FnPathFindPlan = void*(__cdecl*)(void* craft, float x, float z);
        using FnPathLength = float(__thiscall*)(void* path);
        using FnPathDelete = void*(__thiscall*)(void* path, uint32_t flags);
        FnPathFindPlan g_FnPathFindPlan = nullptr;
        FnPathLength g_FnPathLength = nullptr;
        FnPathDelete g_FnPathDelete = nullptr;
        bool g_PathProbeTried = false;

        bool EnsurePathProbeBound()
        {
            if (g_FnPathFindPlan && g_FnPathLength && g_FnPathDelete)
                return true;
            if (g_PathProbeTried)
                return false;
            g_PathProbeTried = true;
            const HookEngine::EngineRow rows[] = {
                { "FindPlanForObject", &g_PathFindPlanAddr },
                { "AiPathGetLength", &g_PathLengthAddr },
                { "AiPathDelete", &g_PathDeleteAddr },
            };
            if (!HookEngine::BindEngineRows("RTS path awareness", rows))
                return false;
            g_FnPathFindPlan = reinterpret_cast<FnPathFindPlan>(g_PathFindPlanAddr);
            g_FnPathLength = reinterpret_cast<FnPathLength>(g_PathLengthAddr);
            g_FnPathDelete = reinterpret_cast<FnPathDelete>(g_PathDeleteAddr);
            return g_FnPathFindPlan && g_FnPathLength && g_FnPathDelete;
        }

        struct PathObstacles
        {
            PPath::Obstacle items[192];
            void* objs[192];
            int count;
        };

        bool WorldLabel(void* obj, char* out, size_t outSize);

        // Builds the obstacle set from the current object snapshot (buildings
        // and craft, any team); `skipA`/`skipB` are left out (the mover and an
        // optional target).
        void BuildPathObstacles(void* skipA, void* skipB, PathObstacles& set)
        {
            set.count = 0;
            for (size_t i = 0; i < g_ObjectScratchCount && set.count < 192; ++i)
            {
                void* const other = g_ObjectScratch[i];
                if (!other || other == skipA || other == skipB)
                    continue;
                char label[24] = {};
                if (!TryGetCraftClassLabel(other, label, sizeof(label)) && !WorldLabel(other, label, sizeof(label)))
                    continue;
                if (!PPath::IsBlockingLabel(label))
                    continue;
                const float r = PPath::FootprintRadius(label);
                if (!(r > 0.0f))
                    continue;
                float ox = 0.0f, oy = 0.0f, oz = 0.0f;
                if (!SafeReadObjectPosition(other, ox, oy, oz))
                    continue;
                set.items[set.count] = PPath::Obstacle{ ox, oz, r };
                set.objs[set.count] = other;
                ++set.count;
            }
        }

        // Engine plan probe: valid (not BAD_PATH) plan to (x, z)? When the
        // rows are unavailable the geometric checks still apply (answers true).
        bool ProbeCraftPlan(void* craft, float x, float z, float& lengthOut)
        {
            lengthOut = 0.0f;
            if (!EnsurePathProbeBound())
                return true;
            bool ok = false;
            __try
            {
                void* const path = g_FnPathFindPlan(craft, x, z);
                if (path)
                {
                    const int type = *reinterpret_cast<const int*>(static_cast<const uint8_t*>(path) + kPlanTypeOffset);
                    if (type != kPlanBadType)
                    {
                        lengthOut = g_FnPathLength(path);
                        ok = true;
                    }
                    g_FnPathDelete(path, 1);
                }
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                ok = false;
            }
            return ok;
        }

        // Layer 1 + 4: the destination to order for `craft`. The wanted point
        // is used when it stands clear and the engine plans to it; otherwise
        // the nearest clear ring slot around it whose engine plan is valid
        // (multiple scenarios, scored by distance to the unit). Falls back to
        // the wanted point when nothing can be validated.
        void ChooseOrderTarget(void* craft, float ux, float uz, float tx, float tz, float targetRadius,
                               const PathObstacles& set, float& outX, float& outZ, bool& adjusted)
        {
            adjusted = false;
            PPath::Candidate slots[6] = {};
            const int n = PPath::RankApproachSlots(ux, uz, tx, tz, targetRadius, set.items, set.count, slots, 6);
            float length = 0.0f;
            if (PPath::TargetClear(tx, tz, set.items, set.count) && ProbeCraftPlan(craft, tx, tz, length))
            {
                outX = tx;
                outZ = tz;
                return;
            }
            for (int i = 0; i < n; ++i)
            {
                if (ProbeCraftPlan(craft, slots[i].x, slots[i].z, length))
                {
                    outX = slots[i].x;
                    outZ = slots[i].z;
                    adjusted = true;
                    return;
                }
            }
            if (n > 0)
            {
                outX = slots[0].x;
                outZ = slots[0].z;
                adjusted = true;
                return;
            }
            outX = tx;
            outZ = tz;
        }

        // Stored detour trips: the original destination of a unit given a
        // sidestep waypoint, resumed when the record goes idle or the wait
        // expires.
        struct PathResumeEntry
        {
            uint32_t handle;
            float x, z;
            ULONGLONG untilMs;
        };
        PathResumeEntry g_PathResume[64] = {};
        int g_PathResumeCount = 0;
        ResupplyCooldown g_PathDetourCooldown;
        ResupplyCooldown g_PathYieldCooldown;
        ResupplyCooldown g_PathReplanCooldown;
        ResupplyCooldown g_PathTerrainCooldown;

        PathResumeEntry* PathResumeFor(uint32_t handle)
        {
            for (int i = 0; i < g_PathResumeCount; ++i)
                if (g_PathResume[i].handle == handle)
                    return &g_PathResume[i];
            return nullptr;
        }

        void PathResumeSet(uint32_t handle, float x, float z, ULONGLONG untilMs)
        {
            if (PathResumeEntry* const existing = PathResumeFor(handle))
            {
                existing->x = x;
                existing->z = z;
                existing->untilMs = untilMs;
                return;
            }
            if (g_PathResumeCount >= 64)
            {
                std::memmove(&g_PathResume[1], &g_PathResume[0], sizeof(PathResumeEntry) * 63);
                --g_PathResumeCount;
            }
            g_PathResume[g_PathResumeCount++] = PathResumeEntry{ handle, x, z, untilMs };
        }

        void PathResumeDrop(int index)
        {
            if (index < 0 || index >= g_PathResumeCount)
                return;
            std::memmove(&g_PathResume[index], &g_PathResume[index + 1],
                         sizeof(PathResumeEntry) * static_cast<size_t>(g_PathResumeCount - index - 1));
            --g_PathResumeCount;
        }

        // Layer 3: if the blocker at `index` is an idle, mobile, non-deployed
        // friendly craft (never the player's own craft), nudge it sideways out
        // of the lane with a Go To. Returns true when the yield order was sent.
        bool TryYieldBlocker(void* mover, void* user, float ux, float uz, float tx, float tz,
                             const PathObstacles& set, int index, ULONGLONG now)
        {
            if (index < 0 || index >= set.count)
                return false;
            void* const blocker = set.objs[index];
            if (!blocker || blocker == mover || blocker == user)
                return false;
            char label[24] = {};
            if (!TryGetCraftClassLabel(blocker, label, sizeof(label)) || !PPath::IsBlockingLabel(label))
                return false;
            int32_t blockerDeploy = 0;
            if (ReadInt(reinterpret_cast<uintptr_t>(blocker) + kCraftDeployState, blockerDeploy) &&
                blockerDeploy == kDeployed)
                return false; // a deployed craft holds its ground
            int moverTeam = 0, blockerTeam = 0;
            if (!ReadInt(reinterpret_cast<uintptr_t>(mover) + kObjectTeamOffset, moverTeam) ||
                !ReadInt(reinterpret_cast<uintptr_t>(blocker) + kObjectTeamOffset, blockerTeam) ||
                moverTeam != blockerTeam)
                return false; // only friendly units move aside
            // 1.1.0.186: the player's own units never yield - the player places
            // them where they want them.
            int humanTeam = 0;
            if (user && ReadInt(reinterpret_cast<uintptr_t>(user) + kObjectTeamOffset, humanTeam) &&
                humanTeam != 0 && blockerTeam == humanTeam)
                return false;
            int cur = 0, pend = 0;
            if (!ReadInt(reinterpret_cast<uintptr_t>(blocker) + kCurCmdWhatOffset, cur) ||
                !ReadInt(reinterpret_cast<uintptr_t>(blocker) + RtsPlacement::kPendingRecordOffset +
                             RtsPlacement::kRecordWhatOffset,
                         pend))
                return false;
            if (!Policy::IsIdle(cur, pend))
                return false; // only an idle unit yields
            const uint32_t blockerHandle = SafeGetHandle(blocker);
            if (blockerHandle == 0 || !g_PathYieldCooldown.Ready(blockerHandle, now, kPathYieldCooldownMs))
                return false;
            float bx = 0.0f, by = 0.0f, bz = 0.0f;
            if (!SafeReadObjectPosition(blocker, bx, by, bz) || !EnsureSetCommandWhereBound())
                return false;
            PPath::Obstacle others[192];
            int otherCount = 0;
            for (int i = 0; i < set.count && otherCount < 192; ++i)
                if (set.objs[i] != blocker)
                    others[otherCount++] = set.items[i];
            PPath::Candidate yield{};
            int usedSide = 0;
            if (!PPath::ChooseYieldPoint(ux, uz, bx, bz, 1, others, otherCount, yield, usedSide))
                return false;
            const float target[3] = { yield.x, by, yield.z };
            if (!SafeSetCommandWhere(blocker, kCmdGoToPosition, target, 1u))
                return false;
            g_PathYieldCooldown.Note(blockerHandle, now);
            if (InterlockedDecrement(&g_PathAwareLogBudget) >= 0)
                Log(L"[RTS] yield handle=0x%08X aside (%.0f, %.0f) for mover 0x%08X\n", blockerHandle,
                    static_cast<double>(yield.x), static_cast<double>(yield.z), SafeGetHandle(mover));
            return true;
        }

        // Class label through the raw class pointer (+0xF8 -> class+0x18), for
        // objects that are not craft-classed (scrap heaps).
        bool WorldLabel(void* obj, char* out, size_t outSize)
        {
            if (out && outSize)
                out[0] = '\0';
            if (!obj || !out || outSize < 2)
                return false;
            __try
            {
                int cls = 0;
                int labelPtr = 0;
                if (!ReadInt(reinterpret_cast<uintptr_t>(obj) + kGameObjectClassOffset, cls) || cls == 0 ||
                    !ReadInt(static_cast<uintptr_t>(static_cast<uint32_t>(cls)) + 0x18, labelPtr) || labelPtr == 0)
                    return false;
                char buf[24] = {};
                if (!ReadBytes(static_cast<uintptr_t>(static_cast<uint32_t>(labelPtr)), buf, 16))
                    return false;
                buf[15] = '\0';
                for (size_t i = 0; i + 1 < outSize && buf[i]; ++i)
                    out[i] = buf[i];
                out[outSize - 1] = '\0';
                return out[0] != '\0';
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                if (out && outSize)
                    out[0] = '\0';
                return false;
            }
        }


        void TryAutoResupplyUnit(void* obj, uint32_t handle, int level, int team, bool mayFlee, ULONGLONG now,
                                 bool hasArmory, const ServiceSite* sites, int siteCount, const PodSite* pods,
                                 int podCount)
        {
            int ammo = 0;
            int maxAmmo = 0;
            if (!SafeGetValue(g_FnGetAmmo, obj, ammo) || !SafeGetValue(g_FnMaxAmmo, obj, maxAmmo))
                return;
            float health = 0.0f;
            float maxHealth = 0.0f;
            if (!SafeGetFloat(g_FnGetHealth, obj, health) || !SafeGetFloat(g_FnMaxHealth, obj, maxHealth))
                return;
            float px = 0.0f;
            float py = 0.0f;
            float pz = 0.0f;
            const bool havePos = SafeReadObjectPosition(obj, px, py, pz);

            UnitTrack& track = UnitTrackFor(handle);
            if (track.lastAmmo != ammo)
            {
                if (track.lastAmmo != 0) // not the first sample
                    track.lastFireMs = now;
                track.lastAmmo = ammo;
            }
            if (track.lastMoveMs == 0 && havePos)
            {
                track.lastX = px;
                track.lastZ = pz;
                track.lastMoveMs = now;
            }
            if (havePos)
            {
                const float dx = px - track.lastX;
                const float dz = pz - track.lastZ;
                if (dx * dx + dz * dz > Policy::kResupplyMoveEpsilonSq)
                {
                    track.lastX = px;
                    track.lastZ = pz;
                    track.lastMoveMs = now;
                }
            }
            if (health < track.lastHealth - 0.5f) // estimate: any real hit takes more than half a hull point
                track.underFireUntilMs = now + Policy::kUnderFireDamageWindowMs;
            track.lastHealth = health;

            // Deployed defense craft (Craft +0x228 == 2): a walk order would
            // pack it up and abandon its ground, so the policy keeps it
            // pod-only (user, 2026-12-16).
            int deployState = 0;
            const bool deployed =
                ReadInt(reinterpret_cast<uintptr_t>(obj) + kCraftDeployState, deployState) && deployState == kDeployed;

            // Service stay (1.1.0.189, user ask 2026-12-25: "when units use the
            // supply or hangar to stay there till they are filled, then return
            // to whatever they were doing prior. units that deploy are
            // excluded"): a mobile unit inside the shipped 50 m range of its
            // team's supply depot (ammo) or hangar / repair depot (hull) is
            // refilled by the depot every tick - hold it there until hull AND
            // ammo are at max, then let the saved order resume. Deployed craft
            // never stay. Give up after 20 s without refill progress or 60 s
            // total so a busy/capped depot cannot trap a unit.
            bool stayHold = false;
            {
                const bool needRepair = ServiceStayPolicy::NeedsRepair(health, maxHealth);
                const bool needReload = ServiceStayPolicy::NeedsReload(ammo, maxAmmo);
                bool served = false;
                bool atDepot = false;
                if (havePos && !deployed)
                {
                    for (int si = 0; si < siteCount; ++si)
                    {
                        const ServiceSite& site = sites[si];
                        if (site.team != team)
                            continue;
                        if ((site.kinds & (kSiteRepair | kSiteSupply)) == 0)
                            continue;
                        if (!ServiceStayPolicy::InRange(px, pz, site.x, site.z))
                            continue;
                        atDepot = true;
                        if ((needRepair && (site.kinds & kSiteRepair) != 0) ||
                            (needReload && (site.kinds & kSiteSupply) != 0))
                            served = true;
                    }
                }
                const bool filled = !needRepair && !needReload;
                if (served && !ServiceStayPolicy::StayBlocked(now, track.stayBlockedUntilMs))
                {
                    if (track.staySinceMs == 0)
                    {
                        track.staySinceMs = now;
                        track.stayGainMs = now;
                        track.stayHealth = health;
                        track.stayAmmo = ammo;
                        if (InterlockedDecrement(&g_ResupplyLogBudget) >= 0)
                            Log(L"[RTS] service stay handle=0x%08X team=%d hull=%.0f/%.0f ammo=%d/%d\n", handle,
                                team, health, maxHealth, ammo, maxAmmo);
                    }
                    else
                    {
                        // Watermarks, not last samples: a unit taking fire
                        // while the hangar repairs it still shows progress
                        // (1.1.0.189 live: an attacked recycler's hull fell
                        // from 2286 to 1526 at the depot and the hold gave
                        // up as "no gain").
                        if (health > track.stayHealth + 0.5f)
                        {
                            track.stayHealth = health;
                            track.stayGainMs = now;
                        }
                        if (ammo > track.stayAmmo)
                        {
                            track.stayAmmo = ammo;
                            track.stayGainMs = now;
                        }
                    }
                    if (ServiceStayPolicy::StayGaveUp(now, track.staySinceMs, track.stayGainMs))
                    {
                        track.stayBlockedUntilMs = now + ServiceStayPolicy::kGiveUpCooldownMs;
                        track.staySinceMs = 0;
                        track.stayGainMs = 0;
                        if (InterlockedDecrement(&g_ResupplyLogBudget) >= 0)
                            Log(L"[RTS] service stay gave up handle=0x%08X team=%d hull=%.0f/%.0f ammo=%d/%d atDepot=%d\n",
                                handle, team, health, maxHealth, ammo, maxAmmo, atDepot ? 1 : 0);
                    }
                    else
                    {
                        stayHold = true;
                    }
                }
                else if (track.staySinceMs != 0)
                {
                    if (filled && atDepot)
                    {
                        if (InterlockedDecrement(&g_ResupplyLogBudget) >= 0)
                            Log(L"[RTS] service filled handle=0x%08X team=%d hull=%.0f/%.0f ammo=%d/%d\n", handle,
                                team, health, maxHealth, ammo, maxAmmo);
                    }
                    track.staySinceMs = 0;
                    track.stayGainMs = 0;
                }
            }

            // Order resume (user, 2026-12-16; player and AI alike): a unit an
            // override pulled off a targeted order goes back to it once the
            // deficit cleared. The capture happens where we override below.
            if (track.savedWhat != 0)
            {
                int currentWhat = 0;
                ReadInt(reinterpret_cast<uintptr_t>(obj) + kCurCmdWhatOffset, currentWhat);
                // While a service stay holds the unit the resume waits for
                // "fully filled" (the stay ends on its own then).
                const bool needsService = stayHold || Policy::ResupplyHullDeficit(level, health, maxHealth) ||
                                          Policy::ResupplyAmmoDeficit(level, true, ammo, maxAmmo);
                if (Policy::ShouldResumeOrder(track.savedWhat, static_cast<uint32_t>(track.savedWho), needsService,
                                              currentWhat))
                {
                    // Targetless orders (Hunt) replay through SetCommand;
                    // targeted ones through the object variant.
                    bool resumed = false;
                    if (track.savedWhat == Policy::kWhatHunt)
                        resumed = SafeSetCommand(obj, Policy::kWhatHunt);
                    else
                    {
                        void* const whoObj = SafeGetObj(track.savedWho);
                        bool allowed = whoObj != nullptr;
                        // 1.1.0.287 (user 2026-12-30: "i see 1 scout fighting the
                        // other"): an ATTACK order saved before auto-resupply was
                        // replayed by raw handle with no friendliness test - if the
                        // target died and the handle now maps to another object (or
                        // was a friendly all along) the unit got an attack order on
                        // a friend. Refuse to replay an attack on a non-hostile.
                        if (allowed && track.savedWhat == Policy::kCmdAttack && g_FnIsAlly != nullptr)
                        {
                            bool ally = true;
                            __try
                            {
                                ally = g_FnIsAlly(obj, whoObj) != 0;
                            }
                            __except (EXCEPTION_EXECUTE_HANDLER)
                            {
                                ally = true;
                            }
                            if (ally)
                            {
                                allowed = false;
                                if (InterlockedDecrement(&g_ResupplyLogBudget) >= 0)
                                    Log(L"[RTS] resume refused: handle=0x%08X saved attack 0x%08X is friendly now\n",
                                        handle, track.savedWho);
                            }
                        }
                        // SafeSetCommandObj is the file's existing helper over
                        // the same GameObjectSetCommandObj row (bound with the
                        // shared RTS hooks; it answers false until then).
                        resumed = allowed && SafeSetCommandObj(obj, track.savedWhat, whoObj);
                    }
                    if (InterlockedDecrement(&g_ResupplyLogBudget) >= 0)
                        Log(L"[RTS] resume order handle=0x%08X what=%d who=0x%08X resumed=%d\n", handle,
                            track.savedWhat, track.savedWho, resumed ? 1 : 0);
                    track.savedWhat = 0;
                    track.savedWho = 0;
                }
                else if (!stayHold && now - track.savedSinceMs > kResumeTimeoutMs)
                {
                    track.savedWhat = 0;
                    track.savedWho = 0;
                }
            }
            if (stayHold)
                return; // stay at the depot until filled: no pods, no re-orders

            // Minelayers with no mines left: the stock lay task keeps walking
            // its pattern with nothing to drop, so send the stock reload order
            // after a short grace instead (no idle gate: interrupting the
            // grind is the point).
            if (ammo <= 0 && maxAmmo > 0)
            {
                char label[24] = {};
                if (TryGetCraftClassLabel(obj, label, sizeof(label)) && std::strcmp(label, "minelayer") == 0)
                {
                    if (track.drySinceMs == 0)
                        track.drySinceMs = now;
                    const bool service = hasArmory || TeamHasServiceSite(team, sites, siteCount, kSiteSupply);
                    if (service && now - track.drySinceMs >= kMinelayerDryGraceMs &&
                        g_ResupplyCooldown.Ready(handle, now, kMinelayerReloadCooldownMs))
                    {
                        bool accepted = false;
                        if (SafeExecuteMode(obj, Policy::kModeGetReload, accepted) && accepted)
                        {
                            g_ResupplyCooldown.Note(handle, now);
                            if (InterlockedDecrement(&g_ResupplyLogBudget) >= 0)
                                Log(L"[RTS] minelayer dry handle=0x%08X team=%d -> reload\n", handle, team);
                        }
                    }
                    return; // the generic rules do not apply while dry
                }
            }
            track.drySinceMs = 0;

            // Idle no longer gates the whole rule (policy v3, 2026-12-12):
            // the route itself uses `idle` for the under-fire walks only, so
            // a unit with standing orders (Follow, Defend, ...) still gets
            // calm armory pods once it has been still - user's live match:
            // a followed unit never requested ammo or repair and stood
            // useless while dry and hurt.
            bool idle = false;
            int current = 0;
            int pending = 0;
            if (!ReadIdleState(obj, handle, Policy::Family::Combat, idle, current, pending))
                return;
            double armoryD2 = -1.0;
            double repairD2 = -1.0;
            double supplyD2 = -1.0;
            double repairPodD2 = -1.0;
            double ammoPodD2 = -1.0;
            if (havePos)
            {
                NearestServiceDistSq(team, sites, siteCount, kSiteArmory, px, pz, armoryD2);
                NearestServiceDistSq(team, sites, siteCount, kSiteRepair, px, pz, repairD2);
                NearestServiceDistSq(team, sites, siteCount, kSiteSupply, px, pz, supplyD2);
                // Landed pods of the unit's own team: the catapult leaves them
                // where the unit was, and only a unit that moves onto one
                // collects it (live 2026-12-16: five pods sat on a deployed
                // turret, 70+ littered the map, nothing was collected).
                NearestLandedPod(team, "repairkit", px, py, pz, repairPodD2, pods, podCount);
                NearestLandedPod(team, "ammopack", px, py, pz, ammoPodD2, pods, podCount);
            }
            const bool still = havePos && now - track.lastMoveMs >= Policy::kResupplyStillMs;
            const bool underFire = now < track.underFireUntilMs;
            // APC resupply (user 2026-12-25): an APC's "ammo" is its soldier
            // complement - the class carries no numeric ammo capacity, so the
            // generic reload rule never sees a deficit. The stock Get Reload
            // order (mode 6) makes APCProcess drive the APC to the nearest
            // barracks or deployed recycler and fill it there (the engine picks
            // the nearer of the two); an APC that is already full clears the
            // order on its own first tick. Hull deficits keep the generic
            // routes below; an idle, healthy, mobile APC is sent to reload on
            // a long cooldown when its team has a barracks or recycler.
            const bool hullDeficit = Policy::ResupplyHullDeficit(level, health, maxHealth);
            if (!deployed && !hullDeficit && maxAmmo <= 0 && idle)
            {
                char apcLabel[24] = {};
                if (TryGetCraftClassLabel(obj, apcLabel, sizeof(apcLabel)) && std::strcmp(apcLabel, "apc") == 0 &&
                    TeamHasServiceSite(team, sites, siteCount, kSitePilots) &&
                    g_ResupplyCooldown.Ready(handle, now, kApcReloadCooldownMs))
                {
                    bool accepted = false;
                    if (SafeExecuteMode(obj, Policy::kModeGetReload, accepted) && accepted)
                    {
                        g_ResupplyCooldown.Note(handle, now);
                        if (InterlockedDecrement(&g_ResupplyLogBudget) >= 0)
                            Log(L"[RTS] auto resupply APC reload handle=0x%08X team=%d -> nearest barracks/recycler\n",
                                handle, team);
                    }
                    return; // the stock APC reload is the only service for it
                }
            }
            (void)hullDeficit;
            // The caller proved the family armed (AmmoTracksFamily), so
            // `armed` is true here.
            const Policy::ResupplyRoute route = Policy::DecideResupplyRoute(
                level, idle, still, underFire, true, deployed, mayFlee, ammo, maxAmmo, health, maxHealth,
                armoryD2, repairD2, supplyD2, repairPodD2, ammoPodD2);
            if (route == Policy::ResupplyRoute::None || !g_ResupplyCooldown.Ready(handle, now))
                return;
            if (route == Policy::ResupplyRoute::Pod)
            {
                if (deployed && havePos)
                {
                    // A deployed craft cannot drive onto a pod (a landed pod
                    // only applies on contact while moving: live 2026-12-16
                    // five sat on one turret for minutes; live 2026-12-25 a
                    // loaded save carried 134 uncollected repairkits while the
                    // armory kept lobbing pods at deployed turret-tanks). A
                    // matching pod parked within the stock 30 m pod-fetch
                    // radius is handed to the craft with the engine's own
                    // GivePower callback instead: it applies the repair or
                    // ammo, plays its sound and consumes the pod. Only when
                    // that cannot apply is one parked within 6 m waited on
                    // (re-requesting would only pile more on it).
                    const bool wantRepairP = Policy::ResupplyHullDeficit(level, health, maxHealth);
                    double parkedD2 = -1.0;
                    void* const parked =
                        NearestLandedPod(team, wantRepairP ? "repairkit" : "ammopack", px, py, pz, parkedD2, pods,
                                         podCount);
                    if (parked != nullptr && parkedD2 <= Policy::kDeployedPodGiveRadiusSq &&
                        TryGiveParkedPodToCraft(parked, obj, wantRepairP))
                    {
                        g_ResupplyCooldown.Note(handle, now);
                        if (InterlockedDecrement(&g_ResupplyLogBudget) >= 0)
                            Log(L"[RTS] auto resupply parked pod applied handle=0x%08X team=%d kind=%hs "
                                L"dist=%.0f ammo=%d/%d hull=%.0f/%.0f\n",
                                handle, team, wantRepairP ? "repair" : "reload", std::sqrt(parkedD2), ammo,
                                maxAmmo, health, maxHealth);
                        return;
                    }
                    if (parked != nullptr && parkedD2 <= 72.0) // 1.1.0.288: twice the doubled 60 m pod radius, still waiting
                    {
                        g_ResupplyCooldown.Note(handle, now);
                        if (InterlockedDecrement(&g_ResupplyLogBudget) >= 0)
                            Log(L"[RTS] auto resupply waiting on parked pod handle=0x%08X team=%d kind=%hs dist=%.0f\n",
                                handle, team, wantRepairP ? "repair" : "reload", std::sqrt(parkedD2));
                        return;
                    }
                }
                CaptureOrderForResume(obj, track, now);
                const bool repairNeeded = Policy::ResupplyHullDeficit(level, health, maxHealth);
                const int mode = Policy::ResupplyMode(repairNeeded ? Policy::ResupplyAction::Repair
                                                                   : Policy::ResupplyAction::Reload);
                // 1.1.0.262 (user 2026-12-27: "allied armories are not hitting
                // their targets when resupplying"): order the team's armory
                // directly with the engine's own pod command (what 10 GET_REPAIR
                // / 11 GET_RELOAD - the order the player's own mode dispatch
                // issues to the armory). Live 1.1.0.261: ExecuteMode(unit, 5)
                // answered accepted every 10 s for eight deployed ally units
                // (hull 22..226 of 2000, never healing) while the armory - idle,
                // 252 scrap, registered in the team's slot 3 - never received a
                // single command and no repairkit/ammopack ever spawned. The
                // engine's unit-side dispatch fell through its checks (Redux
                // 0x5FAD00 case 10) without ordering anything. SetCommand
                // (armory, 10/11, unit) is the call that dispatch makes when it
                // succeeds: the armory builds the kit and lobs it at the unit.
                if (havePos)
                {
                    const ServiceSite* const armSite =
                        NearestServiceSite(team, sites, siteCount, kSiteArmory, px, pz);
                    void* const armoryObj = armSite ? armSite->obj : nullptr;
                    // 1.1.0.292 (user 2026-12-30: "i place an armory and it stops moving after i move it
                    // half way"): never send the armory order to a PLAYER-team armory. The armory is a
                    // mobile craft (bvslf: CraftClass/HoverCraftClass): a what 10/11 order replaces its
                    // own command record, so the shim's resupply order stopped the player's armory
                    // (handle 0xEB500470, team 1) mid move. AI teams keep the 1.1.0.262 armory order.
                    if (armoryObj != nullptr && !IsPlayerTeam(armoryObj))
                    {
                        int aw = -1;
                        int apw = 0;
                        if (ReadInt(reinterpret_cast<uintptr_t>(armoryObj) + kCurCmdWhatOffset, aw) &&
                            ReadInt(reinterpret_cast<uintptr_t>(armoryObj) + kCurCmdWhatOffset + 0x20, apw) &&
                            Policy::IsIdleWhat(aw) && Policy::IsIdleWhat(apw) &&
                            SafeSetCommandObj(armoryObj, repairNeeded ? 10 : 11, obj))
                        {
                            g_ResupplyCooldown.Note(handle, now);
                            if (InterlockedDecrement(&g_ResupplyLogBudget) >= 0)
                                Log(L"[RTS] auto resupply armory order handle=0x%08X team=%d order=%hs armory=0x%08X what=%d ammo=%d/%d hull=%.0f/%.0f deployed=%d\n",
                                    handle, team, repairNeeded ? "repair" : "reload", SafeGetHandle(armoryObj),
                                    repairNeeded ? 10 : 11, ammo, maxAmmo, health, maxHealth, deployed ? 1 : 0);
                            return;
                        }
                    }
                }
                bool accepted = false;
                if (!SafeExecuteMode(obj, mode, accepted) || !accepted)
                {
                    if (deployed && InterlockedDecrement(&g_ResupplyLogBudget) >= 0)
                        Log(L"[RTS] deployed resupply refused by the engine handle=0x%08X mode=%d\n", handle, mode);
                    return;
                }
                // Send two pods per trigger so one service cycle can top the
                // unit back over its thresholds (user, 2026-12-12).
                bool acceptedSecond = false;
                SafeExecuteMode(obj, mode, acceptedSecond);
                g_ResupplyCooldown.Note(handle, now);
                if (InterlockedDecrement(&g_ResupplyLogBudget) >= 0)
                {
                    const bool repair = Policy::ResupplyHullDeficit(level, health, maxHealth);
                    Log(L"[RTS] auto resupply handle=0x%08X team=%d order=%hs ammo=%d/%d hull=%.0f/%.0f mode=%d x2=%d deployed=%d\n",
                        handle, team, repair ? "repair" : "reload", ammo, maxAmmo, health, maxHealth, mode,
                        acceptedSecond ? 1 : 0, deployed ? 1 : 0);
                }
                return;
            }
            if (route == Policy::ResupplyRoute::PodWalk)
            {
                // Walk the unit onto the nearest landed pod and let the stock
                // contact collect it (the no-Armory fallback's own mechanic).
                if (!havePos || !EnsureSetCommandWhereBound())
                    return;
                const bool wantRepair = Policy::ResupplyHullDeficit(level, health, maxHealth);
                double podD2 = -1.0;
                void* const pod =
                    NearestLandedPod(team, wantRepair ? "repairkit" : "ammopack", px, py, pz, podD2, pods, podCount);
                if (pod == nullptr)
                    return;
                // A pod stacked on a turret or a heap is out of the engine's
                // contact reach (user 2026-12-25: "they are too high ... pick
                // it up regardless of stack"). Inside the pod-walk radius the
                // shim hands the pod over with the engine's own pickup callback
                // (repair/ammo applied, pickup sound, pod consumed) at any
                // stack height; beyond it the unit still walks to the heap.
                if (podD2 <= Policy::kPodGiveRangeSq && TryGiveParkedPodToCraft(pod, obj, wantRepair))
                {
                    g_ResupplyCooldown.Note(handle, now);
                    if (InterlockedDecrement(&g_ResupplyLogBudget) >= 0)
                        Log(L"[RTS] auto resupply pod collected handle=0x%08X team=%d kind=%hs dist=%.0f "
                            L"ammo=%d/%d hull=%.0f/%.0f\n",
                            handle, team, wantRepair ? "repair" : "reload", std::sqrt(podD2 < 0.0 ? 0.0 : podD2),
                            ammo, maxAmmo, health, maxHealth);
                    return;
                }
                float podX = 0.0f;
                float podY = 0.0f;
                float podZ = 0.0f;
                if (!SafeReadObjectPosition(pod, podX, podY, podZ))
                    return;
                CaptureOrderForResume(obj, track, now);
                // Walk to the pod's ground spot (the unit's own height), never
                // to the top of a stack; if that spot sits inside a turret or
                // a building footprint, take the nearest open side instead.
                PathObstacles set;
                BuildPathObstacles(obj, nullptr, set);
                float rx = podX;
                float rz = podZ;
                bool adjusted = false;
                ChooseOrderTarget(obj, px, pz, podX, podZ, 4.0f, set, rx, rz, adjusted);
                const float target[3] = { rx, py, rz };
                if (!SafeSetCommandWhere(obj, kCmdGoToPosition, target, 1u))
                    return;
                g_ResupplyCooldown.Note(handle, now);
                if (InterlockedDecrement(&g_ResupplyLogBudget) >= 0)
                    Log(L"[RTS] auto resupply pod-walk handle=0x%08X team=%d kind=%hs dist=%.0f ammo=%d/%d hull=%.0f/%.0f\n",
                        handle, team, wantRepair ? "repair" : "reload", std::sqrt(podD2 < 0.0 ? 0.0 : podD2),
                        ammo, maxAmmo, health, maxHealth);
                return;
            }
            // Retreat: walk the unit to the chosen service building (the
            // stock Get Repair / Get Reload would call an armory pod instead).
            if (!havePos || !EnsureSetCommandWhereBound())
                return;
            const ServiceSite* const site = NearestServiceSite(
                team, sites, siteCount, route == Policy::ResupplyRoute::RetreatRepair ? kSiteRepair : kSiteSupply,
                px, pz);
            if (!site)
                return;
            CaptureOrderForResume(obj, track, now);
            // Layer 1: walk to an open approach side of the building, not
            // into its footprint (the hull does not fit through it).
            PathObstacles set;
            BuildPathObstacles(obj, nullptr, set);
            float rx = site->x;
            float rz = site->z;
            bool adjusted = false;
            ChooseOrderTarget(obj, px, pz, site->x, site->z, site->r, set, rx, rz, adjusted);
            const float target[3] = { rx, site->y, rz };
            if (!SafeSetCommandWhere(obj, kCmdGoToPosition, target, 1u))
                return;
            g_ResupplyCooldown.Note(handle, now);
            if (InterlockedDecrement(&g_ResupplyLogBudget) >= 0)
            {
                const float dx = site->x - px;
                const float dz = site->z - pz;
                Log(L"[RTS] auto retreat handle=0x%08X team=%d kind=%hs dist=%.0f ammo=%d/%d hull=%.0f/%.0f\n",
                    handle, team, route == Policy::ResupplyRoute::RetreatRepair ? "repair" : "supply",
                    std::sqrt(dx * dx + dz * dz), ammo, maxAmmo, health, maxHealth);
            }
        }

        // One pass over the object snapshot: first collect every team's
        // armory (the pod source) and its repair/supply service buildings,
        // then apply the resupply rules to each depleted unit (under fire ->
        // retreat to a service building; calm and still -> armory pods).
        void ScanAutoResupply(size_t n, void* user, ULONGLONG now)
        {
            const int level = g_AutoResupplyLevel.load(std::memory_order_acquire);
            g_ObjectScratchCount = n;
            if (level <= 0 || !g_AlertsReady)
                return;
            uint32_t armoryTeams = 0;
            ServiceSite sites[kMaxServiceSites];
            int siteCount = 0;
            PodSite pods[kMaxPodSites];
            int podCount = 0;
            for (size_t i = 0; i < n; ++i)
            {
                void* const obj = g_ObjectScratch[i];
                if (!obj)
                    continue;
                char label[24] = {};
                if (!TryGetCraftClassLabel(obj, label, sizeof(label)))
                    continue;
                if (std::strcmp(label, "repairkit") == 0 || std::strcmp(label, "ammopack") == 0)
                {
                    if (podCount < kMaxPodSites)
                    {
                        int pteam = 0;
                        float px = 0.0f;
                        float py = 0.0f;
                        float pz = 0.0f;
                        if (ReadInt(reinterpret_cast<uintptr_t>(obj) + kObjectTeamOffset, pteam) && pteam >= 1 &&
                            pteam < 32 && SafeReadObjectPosition(obj, px, py, pz))
                            pods[podCount++] = PodSite{ obj, static_cast<uint8_t>(pteam),
                                                        static_cast<uint8_t>(std::strcmp(label, "repairkit") == 0 ? 1 : 2),
                                                        px, py, pz };
                    }
                    continue;
                }
                if (std::strcmp(label, "armory") == 0)
                {
                    int team = 0;
                    float ax = 0.0f;
                    float ay = 0.0f;
                    float az = 0.0f;
                    if (!ReadInt(reinterpret_cast<uintptr_t>(obj) + kObjectTeamOffset, team) || team < 1 || team >= 32)
                        continue;
                    armoryTeams |= 1u << team;
                    if (siteCount < kMaxServiceSites && SafeReadObjectPosition(obj, ax, ay, az))
                        sites[siteCount++] = ServiceSite{ static_cast<uint8_t>(team), kSiteArmory, ax, ay, az,
                                                         PPath::FootprintRadius(label), obj };
                    continue;
                }
                uint8_t kinds = 0;
                if (std::strcmp(label, "repairdepot") == 0 || std::strcmp(label, "servicedepot") == 0)
                    kinds |= kSiteRepair;
                if (std::strcmp(label, "supplydepot") == 0 || std::strcmp(label, "servicedepot") == 0)
                    kinds |= kSiteSupply;
                if (std::strcmp(label, "barracks") == 0 || std::strcmp(label, "recycler") == 0)
                    kinds |= kSitePilots;
                if (kinds == 0 || siteCount >= kMaxServiceSites)
                    continue;
                int team = 0;
                float x = 0.0f;
                float y = 0.0f;
                float z = 0.0f;
                if (!ReadInt(reinterpret_cast<uintptr_t>(obj) + kObjectTeamOffset, team) || team < 1 || team >= 32 ||
                    !SafeReadObjectPosition(obj, x, y, z))
                    continue;
                sites[siteCount++] = ServiceSite{ static_cast<uint8_t>(team), kinds, x, y, z, PPath::FootprintRadius(label), obj };
            }
            if (armoryTeams == 0 && siteCount == 0)
                return;
            const bool persons = g_PersonOrdersActive.load(std::memory_order_acquire);
            for (size_t i = 0; i < n; ++i)
            {
                void* const obj = g_ObjectScratch[i];
                if (!obj || obj == user)
                    continue;
                RttiNameBuffer name;
                const Policy::Family family = Policy::ClassifyFamilyWithPersons(RttiName(obj, name), persons);
                if (!Policy::AmmoTracksFamily(family) || !SafeCanCommand(obj))
                    continue;
                int team = 0;
                if (!ReadInt(reinterpret_cast<uintptr_t>(obj) + kObjectTeamOffset, team) || team < 1 || team >= 32)
                    continue;
                const bool hasArmory = (armoryTeams & (1u << team)) != 0;
                if (!hasArmory &&
                    !TeamHasServiceSite(team, sites, siteCount,
                                        static_cast<uint8_t>(kSiteRepair | kSiteSupply | kSitePilots)))
                    continue;
                const uint32_t handle = SafeGetHandle(obj);
                // Parity (user, 2026-12-16): EVERY team's non-deployed unit
                // may flee under fire - the player's included. Deployed
                // craft never walk: the policy answers pods for them first.
                constexpr bool kMayFlee = true;
                if (handle != 0)
                    TryAutoResupplyUnit(obj, handle, level, team, kMayFlee, now, hasArmory, sites, siteCount, pods,
                                        podCount);
            }
        }

        // True for world junk that must never be an engagement target: scrap
        // piles and landed repair/ammo pods. Labels come from the shipped ODFs
        // (npscr*/sscr_1 = "scrap", aprepa/sprepa = "repairkit", *pammo =
        // "ammopack"). The craft-label helper answers for craft-classed
        // objects; scrap and pod objects are not craft-classed, so the direct
        // class pointer (+0xF8) -> label pointer (class +0x18) is the fallback.
        bool IsWorldJunkTarget(void* obj)
        {
            char label[24] = {};
            bool have = TryGetCraftClassLabel(obj, label, sizeof(label));
            if (!have)
            {
                int cls = 0;
                int labelPtr = 0;
                if (ReadInt(reinterpret_cast<uintptr_t>(obj) + kGameObjectClassOffset, cls) && cls != 0 &&
                    ReadInt(static_cast<uintptr_t>(static_cast<uint32_t>(cls)) + 0x18, labelPtr) &&
                    labelPtr != 0)
                {
                    int len = 0;
                    char buf[24] = {};
                    // 12 bytes: the longest junk label is "repairkit" + NUL.
                    // A shorter read keeps the touch inside the string's own
                    // allocation instead of possibly crossing a page.
                    if (ReadBytes(static_cast<uintptr_t>(static_cast<uint32_t>(labelPtr)), buf, 12) &&
                        (len = static_cast<int>(std::strlen(buf))) > 0 && len < static_cast<int>(sizeof(buf)))
                    {
                        std::memcpy(label, buf, static_cast<size_t>(len) + 1);
                        have = true;
                    }
                }
            }
            return have && (std::strcmp(label, "scrap") == 0 || std::strcmp(label, "repairkit") == 0 ||
                            std::strcmp(label, "ammopack") == 0);
        }

        // Pilot behavior (user ask, 2026-12-20): "change the behavior of
        // pilots to keep attacking and if they cant find a target to return
        // to base when they drop from an apc. any other pilots should be the
        // same behavior. pilots should return when they run out of ammo."
        // Every pilot without a standing attack order gets the nearest
        // hostile in reach; with nothing to fight, or a dry rifle, it walks
        // back to its team's base building (recycler first, then factory,
        // armory). Parity: every real team, the player's included.
        void ScanPilotBehavior(size_t n, void* user, ULONGLONG now)
        {
            if (g_FnIsAlly == nullptr)
                return;
            struct PilotBase
            {
                void* obj;
                float x;
                float y;
                float z;
                bool recy;
            };
            PilotBase bases[32] = {};
            bool baseSeen[32] = {};
            for (size_t i = 0; i < n; ++i)
            {
                void* const obj = g_ObjectScratch[i];
                if (!obj)
                    continue;
                char label[24] = {};
                if (!TryGetCraftClassLabel(obj, label, sizeof(label)))
                    continue;
                const bool recy = std::strcmp(label, "recycler") == 0;
                if (!recy && std::strcmp(label, "factory") != 0 && std::strcmp(label, "armory") != 0)
                    continue;
                int team = 0;
                float x = 0.0f;
                float y = 0.0f;
                float z = 0.0f;
                if (!ReadInt(reinterpret_cast<uintptr_t>(obj) + kGameObjectActualTeamOffset, team) ||
                    team < 1 || team >= 32 || !SafeReadObjectPosition(obj, x, y, z))
                    continue;
                // One base slot per team; a recycler always wins the slot.
                if (!baseSeen[team] || (recy && !bases[team].recy))
                {
                    bases[team] = PilotBase{ obj, x, y, z, recy };
                    baseSeen[team] = true;
                }
            }
            for (size_t i = 0; i < n; ++i)
            {
                void* const obj = g_ObjectScratch[i];
                if (!obj || obj == user)
                    continue;
                char label[24] = {};
                if (!TryGetCraftClassLabel(obj, label, sizeof(label)) || std::strcmp(label, "person") != 0)
                    continue;
                int team = 0;
                if (!ReadInt(reinterpret_cast<uintptr_t>(obj) + kGameObjectActualTeamOffset, team) ||
                    team < 1 || team >= 32)
                    continue;
                // Cargo is not commandable; only free pilots get orders.
                if (!SafeCanCommand(obj))
                    continue;
                const uint32_t handle = SafeGetHandle(obj);
                if (handle == 0)
                    continue;
                int currentWhat = 0;
                if (ReadInt(reinterpret_cast<uintptr_t>(obj) + RtsPlacement::kCurrentRecordOffset +
                                RtsPlacement::kRecordWhatOffset,
                            currentWhat) &&
                    currentWhat == Policy::kCmdAttack)
                    continue; // already fighting: keep attacking
                if (!g_PilotCooldown.Ready(handle, now, kPilotOrderCooldownMs))
                    continue;
                float x = 0.0f;
                float y = 0.0f;
                float z = 0.0f;
                if (!SafeReadObjectPosition(obj, x, y, z))
                    continue;
                bool dry = false;
                int ammo = 0;
                int maxAmmo = 0;
                if (SafeGetValue(g_FnGetAmmo, obj, ammo) && SafeGetValue(g_FnMaxAmmo, obj, maxAmmo) &&
                    maxAmmo > 0)
                    dry = ammo <= 0 || Policy::AmmoLow(ammo, maxAmmo);
                void* best = nullptr;
                double bestD2 = -1.0;
                for (size_t j = 0; j < n; ++j)
                {
                    void* const other = g_ObjectScratch[j];
                    if (!other || other == obj)
                        continue;
                    // Neutral world objects (scrap piles, debris) are not
                    // targets: a team-0 "not-an-ally" out-ranked real enemies
                    // when it stood nearer (user, live 2026-12-19: "the pilots
                    // are aiming and shooting at scrap instead of enemies").
                    // The deployed-howitzer scan gates its targets the same way;
                    // plenty of scrap lives within the 150 m reach.
                    int otherTeam = 0;
                    if (!ReadInt(reinterpret_cast<uintptr_t>(other) + kGameObjectActualTeamOffset, otherTeam) ||
                        otherTeam < 1)
                        continue;
                    // World junk stays out even when it carries a team (scrap
                    // piles, landed repair/ammo pods - live 2026-12-19: "the
                    // pilots are shooting at scrap").
                    if (IsWorldJunkTarget(other))
                        continue;
                    float ox = 0.0f;
                    float oy = 0.0f;
                    float oz = 0.0f;
                    if (!SafeReadObjectPosition(other, ox, oy, oz))
                        continue;
                    const double dx = static_cast<double>(ox) - static_cast<double>(x);
                    const double dy = static_cast<double>(oy) - static_cast<double>(y);
                    const double dz = static_cast<double>(oz) - static_cast<double>(z);
                    const double d2 = dx * dx + dy * dy + dz * dz;
                    if (d2 > kPilotEngageRangeSq)
                        continue;
                    bool ally = true;
                    __try
                    {
                        ally = g_FnIsAlly(obj, other) != 0;
                    }
                    __except (EXCEPTION_EXECUTE_HANDLER)
                    {
                        continue;
                    }
                    if (ally)
                        continue;
                    if (best == nullptr || d2 < bestD2)
                    {
                        best = other;
                        bestD2 = d2;
                    }
                }
                bool atBase = false;
                if (baseSeen[team])
                {
                    const PilotBase& b = bases[team];
                    const double dx = static_cast<double>(b.x) - static_cast<double>(x);
                    const double dy = static_cast<double>(b.y) - static_cast<double>(y);
                    const double dz = static_cast<double>(b.z) - static_cast<double>(z);
                    atBase = dx * dx + dy * dy + dz * dz <= kPilotBaseRadiusSq;
                }
                const Policy::PilotAction action = Policy::PilotDecide(dry, best != nullptr, atBase);
                if (action == Policy::PilotAction::Attack)
                {
                    if (!SafeSetCommandObj(obj, Policy::kCmdAttack, best))
                        continue;
                    g_PilotCooldown.Note(handle, now);
                    if (InterlockedDecrement(&g_PilotLogBudget) >= 0)
                        Log(L"[RTS] pilot engage handle=0x%08X target=0x%08X d=%.0f team=%d\n", handle,
                            SafeGetHandle(best), std::sqrt(bestD2 < 0.0 ? 0.0 : bestD2), team);
                }
                else if (action == Policy::PilotAction::ReturnToBase && baseSeen[team])
                {
                    // The base building itself as the target; same record
                    // shape as an attack order with what=kCmdGo (a plain
                    // move-to-object, like clicking a friendly building).
                    void* const home = bases[team].obj;
                    if (home == nullptr || !SafeSetCommandObj(obj, Policy::kCmdGo, home))
                        continue;
                    g_PilotCooldown.Note(handle, now);
                    if (InterlockedDecrement(&g_PilotLogBudget) >= 0)
                        Log(L"[RTS] pilot return base=0x%08X reason=%hs team=%d\n", SafeGetHandle(home),
                            dry ? "dry" : "no target", team);
                }
            }
        }

        // Every kIdleScanIntervalMs, while any of the idle, ammo-out or
        // Every kIdleScanIntervalMs, while any of the idle, ammo-out or
        // scrap-full alerts is on: one object snapshot per pass tracks each
        // own unit's idle state (Policy::IdleTracker, kIdleAlertSound on an
        // allowed busy->idle flip) and armed units' ammo (Policy::AmmoTracker,
        // the nation's ammo clip on an allowed not-low->low flip).
        // Airborne engagement covers every real team, not only the player's
        // (standing rule: anything the player gets, the AI gets too).
        bool EvaluateAnyTeamUnit(void* obj, void* user, uint32_t& handle, Policy::Family& family)
        {
            if (!obj || obj == user)
                return false;
            int team = 0;
            if (!ReadInt(reinterpret_cast<uintptr_t>(obj) + kGameObjectActualTeamOffset, team) || team < 1 ||
                team >= 32)
                return false;
            RttiNameBuffer name;
            family = Policy::ClassifyFamilyWithPersons(
                RttiName(obj, name), g_PersonOrdersActive.load(std::memory_order_acquire));
            if (!Policy::IdleTracksFamily(family) || !SafeCanCommand(obj))
                return false;
            handle = SafeGetHandle(obj);
            return handle != 0;
        }

        // Armed units take an attack order on the nearest hostile AIRBORNE
        // person (a falling paratrooper) in reach. Live 2026-12-16: CR
        // aiCore's soldier rain went completely unengaged.
        void ScanAirborneEngage(size_t n, void* user, ULONGLONG now)
        {
            if (g_FnFloorQuery == nullptr || g_FnIsAlly == nullptr)
                return;
            struct PersonSite
            {
                void* obj;
                float x;
                float y;
                float z;
            };
            PersonSite persons[kAirborneMaxPersons];
            int personCount = 0;
            for (size_t i = 0; i < n && personCount < kAirborneMaxPersons; ++i)
            {
                void* const obj = g_ObjectScratch[i];
                if (!obj || obj == user)
                    continue;
                char label[24] = {};
                if (!TryGetCraftClassLabel(obj, label, sizeof(label)) || std::strcmp(label, "person") != 0)
                    continue;
                float x = 0.0f;
                float y = 0.0f;
                float z = 0.0f;
                if (!SafeReadObjectPosition(obj, x, y, z))
                    continue;
                persons[personCount++] = PersonSite{ obj, x, y, z };
            }
            if (personCount == 0)
                return;
            for (size_t i = 0; i < n; ++i)
            {
                void* const obj = g_ObjectScratch[i];
                uint32_t handle = 0;
                Policy::Family family = Policy::Family::None;
                if (!EvaluateAnyTeamUnit(obj, user, handle, family))
                    continue;
                if (!Policy::AmmoTracksFamily(family))
                    continue;
                // A DEPLOYED craft never gets the order (user, 2026-12-17:
                // "turrets i placed move and get destroyed because they moved
                // position"): an attack order makes the engine pack the turret
                // up the moment its target leaves reach, and it drives off its
                // ground into the open. Its own deployed gun already engages
                // anything inside its range, so skipping costs nothing.
                int32_t deployState = 0;
                if (ReadInt(reinterpret_cast<uintptr_t>(obj) + kCraftDeployState, deployState) &&
                    deployState == kDeployed)
                    continue;
                if (!g_AirborneCooldown.Ready(handle, now, kAirborneEngageCooldownMs))
                    continue;
                float ux = 0.0f;
                float uy = 0.0f;
                float uz = 0.0f;
                if (!SafeReadObjectPosition(obj, ux, uy, uz))
                    continue;
                // A unit already on an attack order is left to finish it.
                int currentWhat = 0;
                if (ReadInt(reinterpret_cast<uintptr_t>(obj) + RtsPlacement::kCurrentRecordOffset +
                                RtsPlacement::kRecordWhatOffset,
                            currentWhat) &&
                    currentWhat == Policy::kCmdAttack)
                    continue;
                void* best = nullptr;
                double bestD2 = -1.0;
                for (int p = 0; p < personCount; ++p)
                {
                    const PersonSite& s = persons[p];
                    bool ally = true;
                    __try
                    {
                        ally = g_FnIsAlly(obj, s.obj) != 0;
                    }
                    __except (EXCEPTION_EXECUTE_HANDLER)
                    {
                        continue;
                    }
                    if (ally)
                        continue;
                    const double dx = static_cast<double>(s.x) - static_cast<double>(ux);
                    const double dy = static_cast<double>(s.y) - static_cast<double>(uy);
                    const double dz = static_cast<double>(s.z) - static_cast<double>(uz);
                    const double d2 = dx * dx + dy * dy + dz * dz;
                    if (d2 > Policy::kAirborneEngageRangeSq)
                        continue;
                    float floorY = 0.0f;
                    FloorNormal floorNormal{};
                    void* floorObj = nullptr;
                    __try
                    {
                        g_FnFloorQuery(0, static_cast<double>(s.x), static_cast<double>(s.y),
                                       static_cast<double>(s.z), &floorY, &floorNormal, &floorObj);
                    }
                    __except (EXCEPTION_EXECUTE_HANDLER)
                    {
                        continue;
                    }
                    if (static_cast<double>(s.y) - static_cast<double>(floorY) <= Policy::kAirborneMinHeight)
                        continue;
                    if (best == nullptr || d2 < bestD2)
                    {
                        best = s.obj;
                        bestD2 = d2;
                    }
                }
                if (best == nullptr)
                    continue;
                if (!SafeSetCommandObj(obj, Policy::kCmdAttack, best))
                    continue;
                g_AirborneCooldown.Note(handle, now);
                if (InterlockedDecrement(&g_AirborneEngageLogBudget) >= 0)
                    Log(L"[RTS] airborne engage handle=0x%08X target=0x%08X dist=%.0f family=%hs\n", handle,
                        SafeGetHandle(best), std::sqrt(bestD2 < 0.0 ? 0.0 : bestD2), Policy::FamilyName(family));
            }
        }

        // Deployed howitzers fire on their own: any howitzer-family craft
        // with the deploy state takes an attack order on the nearest hostile
        // non-person object inside the shell reach (575 m since 1.1.0.234).
        // Live
        // behaviour otherwise (user ask 2026-12-16 night: "once deployed to
        // attack enemies in range"); the engine's shotDelay paces volleys.
        void ScanDeployedHowitzers(size_t n, void* user, ULONGLONG now)
        {
            for (size_t i = 0; i < n; ++i)
            {
                void* const obj = g_ObjectScratch[i];
                uint32_t handle = 0;
                Policy::Family family = Policy::Family::None;
                if (!EvaluateAnyTeamUnit(obj, user, handle, family))
                    continue;
                if (family != Policy::Family::Howitzer)
                    continue;
                int32_t deployState = 0;
                if (!ReadInt(reinterpret_cast<uintptr_t>(obj) + kCraftDeployState, deployState) ||
                    deployState != kDeployed)
                    continue;
                if (!g_HowitzerCooldown.Ready(handle, now, kHowitzerReengageCooldownMs))
                    continue;
                float ux = 0.0f;
                float uy = 0.0f;
                float uz = 0.0f;
                if (!SafeReadObjectPosition(obj, ux, uy, uz))
                    continue;
                int currentWhat = 0;
                int currentWho = 0;
                ReadInt(reinterpret_cast<uintptr_t>(obj) + RtsPlacement::kCurrentRecordOffset +
                            RtsPlacement::kRecordWhatOffset,
                        currentWhat);
                ReadInt(reinterpret_cast<uintptr_t>(obj) + RtsPlacement::kCurrentRecordOffset +
                            RtsPlacement::kRecordWhoOffset,
                        currentWho);
                // Counter-battery first (user, 2026-12-16 night: "the enemy
                // howitzers are destroying mine even if they are 2 to 1"):
                // a hostile HOWITZER label inside range always wins over the
                // plain nearest object, so the battery answers the battery.
                void* best = nullptr;
                double bestD2 = -1.0;
                void* bestAny = nullptr;
                double bestAnyD2 = -1.0;
                for (size_t j = 0; j < n; ++j)
                {
                    void* const other = g_ObjectScratch[j];
                    if (!other || other == obj)
                        continue;
                    int otherTeam = 0;
                    if (!ReadInt(reinterpret_cast<uintptr_t>(other) + kObjectTeamOffset, otherTeam) ||
                        otherTeam < 1)
                        continue;
                    char label[24] = {};
                    if (!TryGetCraftClassLabel(other, label, sizeof(label)))
                        continue;
                    if (std::strcmp(label, "person") == 0)
                        continue; // the shells are for materiel, not infantry
                    const bool isHowitzer = std::strcmp(label, "howitzer") == 0;
                    bool ally = true;
                    __try
                    {
                        ally = g_FnIsAlly(obj, other) != 0;
                    }
                    __except (EXCEPTION_EXECUTE_HANDLER)
                    {
                        continue;
                    }
                    if (ally)
                        continue;
                    float ox = 0.0f;
                    float oy = 0.0f;
                    float oz = 0.0f;
                    if (!SafeReadObjectPosition(other, ox, oy, oz))
                        continue;
                    const double dx = static_cast<double>(ox) - static_cast<double>(ux);
                    const double dy = static_cast<double>(oy) - static_cast<double>(uy);
                    const double dz = static_cast<double>(oz) - static_cast<double>(uz);
                    const double d2 = dx * dx + dy * dy + dz * dz;
                    // 1.1.0.269: the real shell reach, not a flat 575 m - a
                    // target higher than the battery shrinks the reach (the
                    // engine's CalculateArc discriminant with g = 9.8).
                    if (d2 > Policy::kHowitzerEngageRangeSq)
                        continue;
                    {
                        const double horiz = std::sqrt(dx * dx + dz * dz);
                        if (!AiSiegePolicy::ShellCanReach(static_cast<float>(horiz), static_cast<float>(dy)))
                            continue;
                    }
                    if (isHowitzer && (best == nullptr || d2 < bestD2))
                    {
                        best = other;
                        bestD2 = d2;
                    }
                    if (bestAny == nullptr || d2 < bestAnyD2)
                    {
                        bestAny = other;
                        bestAnyD2 = d2;
                    }
                }
                const bool counterBattery = best != nullptr;
                if (best == nullptr)
                {
                    best = bestAny;
                    bestD2 = bestAnyD2;
                }
                if (best == nullptr)
                    continue;
                // Keep a live attack on the target we would pick again; switch
                // only when the pick changed (a nearer enemy, or an enemy
                // howitzer that just rolled into range).
                if (currentWhat == Policy::kCmdAttack && currentWho != 0 &&
                    static_cast<uint32_t>(currentWho) == SafeGetHandle(best))
                    continue;
                if (!SafeSetCommandObj(obj, Policy::kCmdAttack, best))
                    continue;
                g_HowitzerCooldown.Note(handle, now);
                if (InterlockedDecrement(&g_AirborneEngageLogBudget) >= 0)
                    Log(L"[RTS] deployed howitzer engage handle=0x%08X target=0x%08X dist=%.0f%hs\n", handle,
                        SafeGetHandle(best), std::sqrt(bestD2 < 0.0 ? 0.0 : bestD2),
                        counterBattery ? " counter-battery" : "");
            }
        }

        // AI siege (wishlist F2, 1.1.0.189): an AI howitzer with no orders
        // sieges the nearest enemy STRUCTURE its team remembers (ai_memory
        // fair-sight ledger, include/ai_memory_policy.h): inside the shell
        // reach it attacks the live object standing at the remembered place;
        // farther out it drives to a firing position validated by the
        // engine's own plan (candidates in include/ai_siege_policy.h, rings
        // and angles skipped when unreachable/blocked). Deployed howitzers
        // cannot move and only take the attack order. AI teams (2..15) only;
        // idle howitzers only, so aiCore's own fire missions are untouched.
        // Kill switch OPENSHIM_DISABLE_AI_SIEGE (with OPENSHIM_DISABLE_AI_MEMORY
        // the memory is empty and nothing happens).
        void* FindLiveStructureNear(void* self, const char* label, float mx, float mz, float radius)
        {
            if (!label || label[0] == '\0' || g_FnIsAlly == nullptr)
                return nullptr;
            void* best = nullptr;
            float bestD2 = radius * radius;
            for (size_t j = 0; j < g_ObjectScratchCount; ++j)
            {
                void* const other = g_ObjectScratch[j];
                if (!other || other == self)
                    continue;
                int otherTeam = 0;
                if (!ReadInt(reinterpret_cast<uintptr_t>(other) + kObjectTeamOffset, otherTeam) || otherTeam < 1)
                    continue;
                char otherLabel[24] = {};
                if (!TryGetCraftClassLabel(other, otherLabel, sizeof(otherLabel)) ||
                    std::strcmp(otherLabel, label) != 0)
                    continue;
                bool ally = true;
                __try
                {
                    ally = g_FnIsAlly(self, other) != 0;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    continue;
                }
                if (ally)
                    continue;
                float ox = 0.0f, oy = 0.0f, oz = 0.0f;
                if (!SafeReadObjectPosition(other, ox, oy, oz))
                    continue;
                const float dx = ox - mx;
                const float dz = oz - mz;
                const float d2 = dx * dx + dz * dz;
                if (d2 <= bestD2)
                {
                    best = other;
                    bestD2 = d2;
                }
            }
            return best;
        }

        bool g_AiSiegeKillSwitch = false;
        bool g_AiSiegeKillSwitchInit = false;

        void ScanAiSiege(size_t n, void* user, ULONGLONG now)
        {
            if (!g_AiSiegeKillSwitchInit)
            {
                g_AiSiegeKillSwitchInit = true;
                g_AiSiegeKillSwitch = GetEnvironmentVariableA("OPENSHIM_DISABLE_AI_SIEGE", nullptr, 0) != 0;
                if (g_AiSiegeKillSwitch)
                    Log(L"[RTS] ai siege disabled by OPENSHIM_DISABLE_AI_SIEGE\n");
            }
            if (g_AiSiegeKillSwitch || g_FnIsAlly == nullptr)
                return;
            const unsigned long long memNow = static_cast<unsigned long long>(static_cast<DWORD>(now));
            int scanSeen = 0, scanIdle = 0, scanNoMem = 0, scanReach = 0, scanEmpty = 0, scanMoved = 0,
                scanAttacked = 0, scanNoPos = 0;
            for (size_t i = 0; i < n; ++i)
            {
                void* const obj = g_ObjectScratch[i];
                uint32_t handle = 0;
                Policy::Family family = Policy::Family::None;
                if (!EvaluateAnyTeamUnit(obj, user, handle, family))
                    continue;
                if (family != Policy::Family::Howitzer || !SafeCanCommand(obj))
                    continue;
                int team = 0;
                if (!ReadInt(reinterpret_cast<uintptr_t>(obj) + kObjectTeamOffset, team) || team < 2 || team >= 16)
                    continue; // AI teams only (team 1 is the local player)
                ++scanSeen;
                if (!g_SiegeCooldown.Ready(handle, now, kSiegeCooldownMs))
                    continue;
                int currentWhat = 0;
                int pendingWhat = 0;
                if (!ReadInt(reinterpret_cast<uintptr_t>(obj) + RtsPlacement::kCurrentRecordOffset +
                                 RtsPlacement::kRecordWhatOffset,
                             currentWhat) ||
                    !ReadInt(reinterpret_cast<uintptr_t>(obj) + RtsPlacement::kPendingRecordOffset +
                                 RtsPlacement::kRecordWhatOffset,
                             pendingWhat))
                    continue;
                if (!Policy::IsIdle(currentWhat, pendingWhat))
                    continue; // busy: leave aiCore's / the engine's orders alone
                ++scanIdle;
                float ux = 0.0f, uy = 0.0f, uz = 0.0f;
                if (!SafeReadObjectPosition(obj, ux, uy, uz))
                    continue;
                int32_t deployState = 0;
                const bool deployed =
                    ReadInt(reinterpret_cast<uintptr_t>(obj) + kCraftDeployState, deployState) && deployState == kDeployed;
                // deployed: the shell reach (was the shipped rangeScan 400 m, out-ranged by the CR AI)
                const float searchRadius = deployed ? AiSiegePolicy::kShellReach : AiSiegePolicy::kMaxSearchRange;
                float tx = 0.0f, tz = 0.0f;
                char label[12] = {};
                if (!AiMemory::NearestStructure(team, ux, uz, memNow, kSiegeMemoryFreshMs, searchRadius, tx, tz, label,
                                                sizeof(label)))
                {
                    ++scanNoMem;
                    continue;
                }
                const float tdx = tx - ux;
                const float tdz = tz - uz;
                const float dist = std::sqrt(tdx * tdx + tdz * tdz);
                void* const target = FindLiveStructureNear(obj, label, tx, tz, 18.0f);
                // 1.1.0.269: height-aware shell reach for the attack order (a
                // deployed howitzer used to open fire at any remembered
                // structure inside the flat 575 m, even one on a ridge out of
                // the shell's ballistic reach).
                float liveX = 0.0f, liveY = 0.0f, liveZ = 0.0f;
                const bool livePos = target != nullptr && SafeReadObjectPosition(target, liveX, liveY, liveZ);
                float shellDist = dist;
                float shellDy = 0.0f;
                if (livePos)
                {
                    const float ldx = liveX - ux, ldz = liveZ - uz;
                    shellDist = std::sqrt(ldx * ldx + ldz * ldz);
                    shellDy = liveY - uy;
                }
                const bool inShellReach = livePos ? AiSiegePolicy::ShellCanReach(shellDist, shellDy)
                                                  : AiSiegePolicy::CanAttackFrom(dist);
                if (target != nullptr && inShellReach)
                {
                    if (!SafeSetCommandObj(obj, Policy::kCmdAttack, target))
                        continue;
                    g_SiegeCooldown.Note(handle, now);
                    ++scanAttacked;
                    if (InterlockedDecrement(&g_SiegeLogBudget) >= 0)
                        Log(L"[RTS] ai siege attack handle=0x%08X team=%d target=0x%08X (%hs) dist=%.0f deployed=%d\n",
                            handle, team, SafeGetHandle(target), label, dist, deployed ? 1 : 0);
                    continue;
                }
                if (deployed)
                    continue; // cannot move: only the attack order above applies
                if (inShellReach)
                {
                    ++scanReach;
                    continue; // in reach but nothing live stands at the remembered place
                }
                // 1.1.0.318 (user: "anything that deploys like howitzers and turrets
                // need to stay in place and only move when there are no enemies"):
                // no standoff drive while the team has a fresh enemy contact - the
                // attack order above still fires from where the howitzer stands.
                if (AiMemory::Count(team, memNow, 60000ull) > 0) // 60 s fresh contacts
                    continue;
                ++scanEmpty;
                PathObstacles set;
                BuildPathObstacles(obj, nullptr, set);
                AiSiegePolicy::Candidate cands[AiSiegePolicy::kMaxCandidates];
                const int cn = AiSiegePolicy::CandidateWaypoints(tx, tz, ux, uz, cands, AiSiegePolicy::kMaxCandidates);
                bool found = false;
                float wx = 0.0f, wz = 0.0f;
                for (int k = 0; k < cn && !found; ++k)
                {
                    float rx = cands[k].x;
                    float rz = cands[k].z;
                    bool adjusted = false;
                    ChooseOrderTarget(obj, ux, uz, cands[k].x, cands[k].z, 6.0f, set, rx, rz, adjusted);
                    const float rdx = rx - tx;
                    const float rdz = rz - tz;
                    if (!AiSiegePolicy::CanAttackFrom(std::sqrt(rdx * rdx + rdz * rdz)))
                        continue; // the clear slot left the shell reach
                    float length = 0.0f;
                    if (!ProbeCraftPlan(obj, rx, rz, length))
                        continue; // no engine path there: unreachable ring/angle
                    wx = rx;
                    wz = rz;
                    found = true;
                }
                if (!found)
                {
                    g_SiegeCooldown.Note(handle, now);
                    ++scanNoPos;
                    if (InterlockedDecrement(&g_SiegeLogBudget) >= 0)
                        Log(L"[RTS] ai siege no firing position handle=0x%08X team=%d target=(%.0f, %.0f) %hs dist=%.0f\n",
                            handle, team, tx, tz, label, dist);
                    continue;
                }
                const float where[3] = { wx, uy, wz };
                if (!SafeSetCommandWhere(obj, kCmdGoToPosition, where, 1u))
                    continue;
                g_SiegeCooldown.Note(handle, now);
                ++scanMoved;
                if (InterlockedDecrement(&g_SiegeLogBudget) >= 0)
                    Log(L"[RTS] ai siege move handle=0x%08X team=%d target=(%.0f, %.0f) %hs wp=(%.0f, %.0f) dist=%.0f\n",
                        handle, team, tx, tz, label, wx, wz, dist);
            }
            static ULONGLONG s_lastScanLogMs = 0;
            if (scanSeen > 0 && now - s_lastScanLogMs >= 30000)
            {
                s_lastScanLogMs = now;
                Log(L"[RTS] ai siege scan: howitzers=%d idle=%d nomem=%d moved=%d attacked=%d inreach_empty=%d nopos=%d\n",
                    scanSeen, scanIdle, scanNoMem, scanMoved, scanAttacked, scanReach, scanNoPos);
            }
        }

        // ---- AI expansion build orders (wishlist F3, 1.1.0.193, user) ----------
        // "when they place more factories and armories they get more scrap its
        // on their best interest": the want-writing AI commander only reaches
        // native-plan AI (Basic aip / Dynamic units). Teams on CR's aiCore
        // (Advanced / full) have no native plan to write, so this scan orders
        // their constructor directly: while the team is RICH (scrap at 60% of
        // its scrap cap, the 1.1.0.192 line) and its construction rig is idle
        // + not busy, the rig gets a BUILD order for the next building in the
        // team's interest - factory (scrap trickle on geysers, up to 6),
        // armory (up to 2), silo (up to 6), barracks (up to 6) - at the first
        // ring site around the team's base that its own GetCommand accepts
        // (CMD_DROPOFF 8, with the strict power filter) and the engine plan
        // probe reaches. The BUILD param is the building's GameObjectClass*
        // (mode ids above 0x1A are class pointers, FUN_0049d0e0), resolved
        // with GameObjectClassFindByName. Only teams without a native AI_Team
        // object (aiCore teams). Kill switch OPENSHIM_DISABLE_AI_EXPAND;
        // logs [RTS] ai expand ...; rides the AI commander switch.
        struct ExpandTeamTrack
        {
            ULONGLONG lastOrderMs;
            ULONGLONG lastFailMs;
            // 1.1.0.201: a rig parked on a finished Go record counts as idle;
            // these hold the reference position and when it was first seen.
            float rigX;
            float rigZ;
            ULONGLONG rigStillMs;
            ULONGLONG lastSkipLogMs;
            // 1.1.0.260: the spot and class of the BUILD order issued at
            // lastOrderMs, the stuck-retry counter and the spots that failed
            // to produce a building (trySite skips them, so a retry lands
            // somewhere else).
            float orderX;
            float orderZ;
            uint32_t orderClass;
            int stuckRetries;
            // 1.1.0.271: when this spot/class was FIRST ordered - repeated
            // re-orders of the same spot (rig stops 2 s -> parkedGo -> fresh
            // BUILD) used to reset lastOrderMs and the 45 s stuck watchdog
            // never fired (live 1.270: the same sbsilo spot ordered 7 times
            // over 2.5 min, 0 silos all match).
            ULONGLONG orderSinceMs;
            // 1.1.0.274: distance rig -> spot (m) at ordering time; the stuck
            // budget grows with it (live 1.273: silos out at the scrap piles
            // 300-600 m away were blacklisted after 45 s - the rig had not
            // even arrived).
            float orderDist;
            AiPlacementPolicy::Point badSpots[12];
            int badSpotCount;
            // 1.1.0.263: own mobile units pushed off the pending building site
            // (handle + when it was last pushed; 8 is plenty for one site).
            uint32_t clearedUnit[8];
            ULONGLONG clearedUnitMs[8];
            int clearedUnitCount;
            // 1.1.0.268: silo candidate probe throttle (why every scrap-pile
            // ring site was rejected).
            ULONGLONG lastSiloProbeMs;
            // 1.1.0.283: rotating kind pick (silos no longer starve barracks / towers).
            int expandKindCursor;
        };
        ExpandTeamTrack g_ExpandTrack[16];
        constexpr ULONGLONG kExpandCooldownMs = 15000;
        constexpr ULONGLONG kExpandFailCooldownMs = 30000;
        // 1.1.0.260 (user 2026-12-27: "constructor is not taking into account
        // where it can build and its building inside a wall and not able to
        // leave that loop. can it retry in a different spot automatically?"):
        // a BUILD order whose spot produced no building of this team within
        // kExpandStuckMs (45 s is well over the 16-30 s a build takes here)
        // is treated as stuck: the spot is blacklisted (kExpandBadSpotRadius
        // around it is skipped by trySite), a fresh BUILD order replaces the
        // stuck one, and after kExpandMaxStuckRetries the team pauses for the
        // fail cooldown instead of looping the rig.
        constexpr ULONGLONG kExpandStuckMs = 45000;
        // 1.1.0.274: travel allowance of the stuck watchdog: 0.35 s per metre
        // between the rig and the ordered spot (capped at 5 min).
        constexpr ULONGLONG kExpandTravelMsPerMetre = 350;
        constexpr ULONGLONG kExpandStuckCapMs = 300000;
        inline ULONGLONG ExpandStuckBudgetMs(float orderDistM)
        {
            const double extra = static_cast<double>(orderDistM) * static_cast<double>(kExpandTravelMsPerMetre);
            const ULONGLONG total = kExpandStuckMs + static_cast<ULONGLONG>(extra > 0.0 ? extra : 0.0);
            return total > kExpandStuckCapMs ? kExpandStuckCapMs : total;
        }
        constexpr int kExpandMaxStuckRetries = 4;
        constexpr float kExpandBadSpotRadius = 26.0f;
        // 1.1.0.263 (user 2026-12-27: "when AI should check how many units are
        // around a spot its building on. it should move any units on its
        // building site. if a constructor builds the AI's own units should move
        // away from the building site"): a candidate site with this many of the
        // team's own mobile units inside the clearance radius is skipped in
        // favour of a quieter one, and the units on the chosen spot are moved
        // off it while the BUILD order is pending.
        constexpr int kExpandMaxCrowd = 2;
        constexpr float kExpandSiteClearRadius = 34.0f;
        constexpr int kExpandMinScrap = 12;
        // 1.1.0.198 F4/F5: gun tower cap for the rich builder and how fresh a
        // remembered enemy sighting may be to steer a tower site.
        // 1.1.0.285 (user 2026-12-30: "have the AI build more barracks and gun
        // towers ... the AI should build around the other factories and
        // armories. i dont see enough building from them"): more towers, more
        // barracks, and both go out beside the outlying factories / armories.
        // 1.1.0.315 (user: "make the base building similar to mine"): the
        // player's own NSDF base at ~36 min (live probe of team 1): 4 factories
        // on geysers (74/160/233/269 m), 1 armory on a geyser (226 m),
        // 4 power plants (215-355 m), 5 barracks in a row (375-394 m),
        // 1 comm tower (179 m), repair depot 142 m, supply depot 140 m,
        // 18 gun towers (109-463 m). The AI builds the same recipe in
        // Dynamic and Advanced: tower cap 18 (was 60), base belt 10 (was 16),
        // barracks 5 (was 4), powers 4 (was 1), silos 2 (was 6); factories 4
        // (was 6) and armory 1 (was 3) live in the rich-unit block below.
        constexpr int kExpandMaxTurrets = 18;
        // 1.1.0.300 (user 2026-12-31: "also have AI build more gun towers. in its
        // base"): a dedicated belt of gun towers around the Recycler, built
        // before outpost / corridor towers; the census counts towers within
        // kBaseBeltRadius of the Recycler against kBaseBeltTowers.
        constexpr int kBaseBeltTowers = 10; // 1.1.0.315: 16 -> 10 (the 18-tower cap leaves room for outpost belts)
        constexpr float kBaseBeltRadius = 130.0f;
        constexpr float kBaseBeltRing = 84.0f;
        constexpr float kBaseBeltRingAlt = 102.0f;
        constexpr int kExpandMaxBarracks = 5; // 1.1.0.315: 4 -> 5 (player base: 5 barracks in a row)
        constexpr int kExpandMaxPowers = 4;   // 1.1.0.315: player base: 4 power plants
        constexpr int kExpandMaxSilos = 2;    // 1.1.0.315: was 6
        // 1.1.0.275: while enemies are known to be out, towers come first up to this many.
        constexpr int kExpandThreatTurretCap = 8;
        // 1.1.0.279 (user 2026-12-28: "the other factories dont have defenses or
        // units to protect them"): a deployed factory/armory farther than this
        // from the Recycler is an outpost; a gun tower within kOutpostCoverRadius
        // covers it, and the wave answers a hostile craft inside kDefLineRadius
        // of an outpost the same way it answers one at the base line.
        constexpr float kOutpostMinDist = 200.0f;
        constexpr float kOutpostCoverRadius = 70.0f; // 1.1.0.285: 60 -> 70 (4-tower belt around an outpost)
        // 1.1.0.280 (user 2026-12-28: "add turrets and gun towers next to
        // factories"): every outpost wants gun towers; 1.1.0.285 raises the
        // pair to four so the factory / armory stands inside its own tower belt.
        constexpr int kOutpostCoverTowers = 4;
        // 1.1.0.279 (user 2026-12-28: "turrets should not be moving from positions
        // once deployed"): a deployed turret tank is pinned to its post.
        constexpr float kTurretPinRadius = 8.0f;
        constexpr ULONGLONG kTurretPinOrderMs = 4000;
        // 1.1.0.280 (user 2026-12-28: "add turrets and gun towers next to
        // factories"): turret tanks garrison outposts on a ring of this radius
        // around the factory/armory, up to kOutpostTurretsMax within
        // kOutpostGarrisonRadius of it.
        constexpr float kOutpostTurretRing = 34.0f;
        constexpr float kOutpostGarrisonRadius = 48.0f;
        constexpr int kOutpostTurretsMax = 6; // 1.1.0.285: 4 -> 6 turret tanks per outpost
        constexpr unsigned long long kExpandThreatFreshMs = 120000ull;
        uintptr_t g_FnGameObjectClassFindByName = 0;
        bool g_AiExpandBound = false;
        bool g_AiExpandOff = false;
        bool g_AiExpandOffRead = false;
        volatile long g_ExpandLogBudget = 64;
        ULONGLONG g_ExpandLogWindowMs = 0;

        bool BindAiExpandOnce()
        {
            if (g_AiExpandBound)
                return true;
            uint32_t findClass = 0;
            const HookEngine::EngineRow rows[] = {
                { "GameObjectClassFindByName", &findClass },
            };
            if (!HookEngine::BindEngineRows("RTS AI expansion", rows) || findClass == 0)
            {
                Log(L"[RTS] ai expand: engine rows did not bind; off\n");
                g_AiExpandOff = true;
                return false;
            }
            g_FnGameObjectClassFindByName = findClass;
            g_AiExpandBound = true;
            return true;
        }

        bool ReadExpandTeamScrap(int team, int& scrap, int& scrapMax)
        {
            __try
            {
                const uintptr_t table = EngineGlobals::TeamPointerTable();
                if (table == 0 || team < 0 || team >= 16)
                    return false;
                const uintptr_t teamPtr = *reinterpret_cast<const uint32_t*>(table + static_cast<size_t>(team) * 4);
                if (teamPtr == 0)
                    return false;
                scrap = static_cast<int>(*reinterpret_cast<const uint32_t*>(teamPtr + 0x16C) ^ 0x33333333u);
                scrapMax = *reinterpret_cast<const int*>(teamPtr + 0x170);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        // Buildings (base centroid + faction prefix only; turrets count as base).
        bool ExpandIsBuildingLabel(const char* label)
        {
            static const char* const kBase[] = {
                "recycler", "factory", "armory", "barracks", "supplydepot", "servicedepot",
                "repairdepot", "comm", "commtower", "powerplant", "turret", "hangar", "scrapsilo", "silo",
                "bunk",
            };
            if (label == nullptr)
                return false;
            for (const char* k : kBase)
            {
                if (std::strcmp(label, k) == 0)
                    return true;
            }
            return false;
        }

        void ScanAiRichBuild(size_t n, void* user, ULONGLONG now)
        {
            if (!g_AiExpandOffRead)
            {
                g_AiExpandOffRead = true;
                g_AiExpandOff = GetEnvironmentVariableA("OPENSHIM_DISABLE_AI_EXPAND", nullptr, 0) != 0;
                if (g_AiExpandOff)
                    Log(L"[RTS] ai expand disabled by OPENSHIM_DISABLE_AI_EXPAND\n");
            }
            if (g_AiExpandOff || !BindAiExpandOnce())
                return;
            // 1.1.0.260: the log budget used to be one 64-line allowance for
            // the whole session (it ran out in play and hid every later line);
            // refill it once a minute instead.
            if (now < g_ExpandLogWindowMs || now - g_ExpandLogWindowMs >= 60000)
            {
                g_ExpandLogWindowMs = now;
                g_ExpandLogBudget = 48;
            }
            typedef void* (__cdecl* FnFindClassByName)(const char*);
            FnFindClassByName findClass = reinterpret_cast<FnFindClassByName>(g_FnGameObjectClassFindByName);
            for (int team = 2; team < 16; ++team)
            {
                // 1.1.0.197: the old gate skipped every team with a native
                // AI-table slot - but an Advanced (full) AI team has one with
                // an EMPTY plan (aiCore does its building), so the ally never
                // got orders. The skirmish config says which teams are aiCore.
                // 1.1.0.278: Dynamic (Units) teams get the helpers too.
                if (!Hooks::SkirmishTeamUsesAiHelpers(team))
                    continue;
                int scrap = 0, scrapMax = 0;
                if (!ReadExpandTeamScrap(team, scrap, scrapMax))
                    continue;
                if (scrap < kExpandMinScrap || scrapMax <= 0)
                    continue;
                if (static_cast<long long>(scrap) * 100 < static_cast<long long>(scrapMax) * 40 &&
                    scrap < 10) // 1.1.0.300: was 20 - the constructor keeps building gun towers at low scrap
                    continue; // 1.1.0.207: the constructor keeps building from 40% of the cap down
                ExpandTeamTrack& tr = g_ExpandTrack[team];
                if (tr.lastOrderMs != 0 && now - tr.lastOrderMs < kExpandCooldownMs)
                    continue;
                if (tr.lastFailMs != 0 && now - tr.lastFailMs < kExpandFailCooldownMs)
                    continue;

                int factories = 0, armories = 0, silos = 0, barracks = 0, turrets = 0;
                int powers = 0, comms = 0, supplies = 0, hangars = 0;
                // 1.1.0.300: own gun tower positions, for the base belt count.
                AiPlacementPolicy::Point towerPts[64] = {};
                int towerPtCount = 0;
                float bx = 0.0f, by = 0.0f, bz = 0.0f;
                int bcount = 0;
                char prefix = 0;
                void* rig = nullptr;
                // 1.1.0.198 F5: scrap piles near the base steer the silo site.
                // 1.1.0.268: every scrap chunk on the map (live 1.1.0.266 the
                // first 64 chunk objects all sat around the enemy base 650 m+
                // away - the AI's own piles were never offered).
                AiPlacementPolicy::Point scrapPiles[256];
                int scrapPileCount = 0;
                // 1.1.0.211: geysers steer the factory/armory site (they need power).
                AiPlacementPolicy::Point geysers[32];
                int geyserCount = 0;
                // 1.1.0.228: every building on the map (both teams) - a new site
                // must stay clear of them. Live 1.1.0.227: 5 factories of team 2
                // and 4 of team 3 landed within a few metres of each other, all
                // at the same first valid ring spot: ConstructionRig::GetCommand's
                // CanBuildHere does not test placed structures, so the search
                // kept picking the identical spot for every building.
                AiPlacementPolicy::Point blocks[160];
                int blockCount = 0;
                // 1.1.0.260: this team's own buildings; the stuck-order watchdog
                // needs them to tell "the build landed" from "nothing ever came".
                AiPlacementPolicy::Point ownBld[96];
                int ownBldCount = 0;
                // 1.1.0.279: own gun towers and own factories/armories for the outpost guard.
                struct OutpostBld { float x; float y; float z; };
                AiPlacementPolicy::Point ownTowerPts[48];
                int ownTowerPtCount = 0;
                OutpostBld outpostBlds[24];
                int outpostBldCount = 0;
                // 1.1.0.262 (user 2026-12-27: "was a good amount of buildings
                // but the ai did not know where it was placing things. what
                // can we make it aware"): anchor the ring search on the
                // RECYCLER, not the mean of every building - live 1.1.0.260 a
                // factory 630 m and the armory 1.3 km out dragged the centroid
                // ~330 m away from the base. Also keep the first scavenger
                // object: a silo spot must have a valid ground plan for it
                // (scavengers have to reach the silo to deliver).
                float recyX = 0.0f;
                float recyZ = 0.0f;
                bool haveRecycler = false;
                void* scavObj = nullptr;
                struct OwnMobile { void* obj; float x; float y; float z; };
                OwnMobile ownMobiles[128];
                int ownMobileCount = 0;
                for (size_t i = 0; i < n; ++i)
                {
                    void* const obj = g_ObjectScratch[i];
                    char label[24] = {};
                    const bool labelled = TryGetCraftClassLabel(obj, label, sizeof(label)) && label[0] != '\0';
                    if (labelled && std::strcmp(label, "scrap") == 0)
                    {
                        float sx = 0.0f, sy = 0.0f, sz = 0.0f;
                        if (scrapPileCount < 256 && SafeReadObjectPosition(obj, sx, sy, sz))
                            scrapPiles[scrapPileCount++] = AiPlacementPolicy::Point{ sx, sz };
                        continue;
                    }
                    if (labelled && std::strcmp(label, "geyser") == 0)
                    {
                        float gx = 0.0f, gy = 0.0f, gz = 0.0f;
                        if (geyserCount < 32 && SafeReadObjectPosition(obj, gx, gy, gz))
                            geysers[geyserCount++] = AiPlacementPolicy::Point{ gx, gz };
                        continue;
                    }
                    if (!labelled)
                        continue;
                    if (ExpandIsBuildingLabel(label) && blockCount < 160)
                    {
                        float ox = 0.0f, oy = 0.0f, oz = 0.0f;
                        if (SafeReadObjectPosition(obj, ox, oy, oz))
                            blocks[blockCount++] = AiPlacementPolicy::Point{ ox, oz };
                    }
                    int objTeam = 0;
                    if (!ReadInt(reinterpret_cast<uintptr_t>(obj) + kGameObjectActualTeamOffset, objTeam) ||
                        objTeam != team)
                        continue;
                    if (scavObj == nullptr && std::strcmp(label, "scavenger") == 0)
                        scavObj = obj;
                    // 1.1.0.263: this team's moving combat units (Army / Turret
                    // role or a howitzer, not deployed): the ones that crowd a
                    // building site.
                    if (ownMobileCount < 128 && !ExpandIsBuildingLabel(label))
                    {
                        char mOdf[24] = {};
                        if (TryGetCraftOdfName(obj, mOdf, sizeof(mOdf)) && mOdf[0] != '\0')
                        {
                            const AiCommander::Role mRole = AiCommander::ClassifyName(mOdf);
                            const bool mHow = std::strstr(mOdf, "artl") != nullptr;
                            int32_t mDeploy = 0;
                            const bool mDeployed =
                                ReadInt(reinterpret_cast<uintptr_t>(obj) + kCraftDeployState, mDeploy) &&
                                mDeploy == kDeployed;
                            if (!mDeployed &&
                                (mRole == AiCommander::Role::Army || mRole == AiCommander::Role::Turret || mHow))
                            {
                                float mx = 0.0f, my = 0.0f, mz = 0.0f;
                                if (SafeReadObjectPosition(obj, mx, my, mz))
                                    ownMobiles[ownMobileCount++] = OwnMobile{ obj, mx, my, mz };
                            }
                        }
                    }
                    if (std::strcmp(label, "factory") == 0)
                        ++factories;
                    else if (std::strcmp(label, "armory") == 0)
                        ++armories;
                    else if (std::strcmp(label, "scrapsilo") == 0)
                        ++silos;
                    else if (std::strcmp(label, "barracks") == 0)
                        ++barracks;
                    else if (std::strcmp(label, "turret") == 0)
                    {
                        ++turrets;
                        float tx = 0.0f, ty = 0.0f, tz = 0.0f;
                        if (towerPtCount < 64 && SafeReadObjectPosition(obj, tx, ty, tz))
                            towerPts[towerPtCount++] = AiPlacementPolicy::Point{ tx, tz };
                    }
                    else if (std::strcmp(label, "powerplant") == 0)
                        ++powers;
                    else if (std::strcmp(label, "commtower") == 0)
                        ++comms;
                    else if (std::strcmp(label, "supplydepot") == 0)
                        ++supplies;
                    else if (std::strcmp(label, "repairdepot") == 0)
                        ++hangars;
                    else if (std::strcmp(label, "constructor") == 0)
                    {
                        if (rig == nullptr)
                            rig = obj;
                    }
                    // 1.1.0.204: the class label is not "constructor" for every
                    // faction (live 1.1.0.202: no team's rig was found by label);
                    // the ODF stem always carries "cnst" (avcnst, svcnst, ...).
                    if (rig == nullptr)
                    {
                        char rigOdf[24] = {};
                        if (TryGetCraftOdfName(obj, rigOdf, sizeof(rigOdf)) &&
                            std::strstr(rigOdf, "cnst") != nullptr)
                            rig = obj;
                    }
                    if (ExpandIsBuildingLabel(label))
                    {
                        float px = 0.0f, py = 0.0f, pz = 0.0f;
                        if (SafeReadObjectPosition(obj, px, py, pz))
                        {
                            bx += px;
                            by += py;
                            bz += pz;
                            ++bcount;
                            if (ownBldCount < 96)
                                ownBld[ownBldCount++] = AiPlacementPolicy::Point{ px, pz };
                            if (std::strcmp(label, "turret") == 0 && ownTowerPtCount < 48)
                                ownTowerPts[ownTowerPtCount++] = AiPlacementPolicy::Point{ px, pz };
                            else if ((std::strcmp(label, "factory") == 0 || std::strcmp(label, "armory") == 0) &&
                                     outpostBldCount < 24)
                                outpostBlds[outpostBldCount++] = OutpostBld{ px, py, pz };
                            if (haveRecycler == false && std::strcmp(label, "recycler") == 0)
                            {
                                recyX = px;
                                recyZ = pz;
                                haveRecycler = true;
                            }
                        }
                        if (prefix == 0)
                        {
                            char odf[24] = {};
                            if (TryGetCraftOdfName(obj, odf, sizeof(odf)) &&
                                (odf[0] == 'a' || odf[0] == 's' || odf[0] == 'c' || odf[0] == 'b'))
                                prefix = odf[0];
                        }
                    }
                }
                if (rig == nullptr || bcount == 0 || prefix == 0)
                {
                    if (tr.lastSkipLogMs == 0 || now - tr.lastSkipLogMs >= 30000)
                    {
                        tr.lastSkipLogMs = now;
                        if (rig == nullptr && InterlockedDecrement(&g_ExpandLogBudget) >= 0)
                            Log(L"[RTS] ai expand team %d: no construction rig in the census (bldg %d)\n", team,
                                bcount);
                    }
                    continue;
                }
                // 1.1.0.263: while a BUILD order is pending (no building yet),
                // move this team's own mobile units off the site so the rig can
                // drop the structure there ("it should move any units on its
                // building site ... the AI's own units should move away from the
                // building site"). Runs every 250 ms pass, also while the rig is
                // busy building; a unit is pushed again at most every 2.5 s.
                if (tr.orderClass != 0 && tr.lastOrderMs != 0 &&
                    now - tr.lastOrderMs < ExpandStuckBudgetMs(tr.orderDist) && ownMobileCount > 0)
                {
                    int pushed = 0;
                    for (int m = 0; m < ownMobileCount; ++m)
                    {
                        const float dx = ownMobiles[m].x - tr.orderX;
                        const float dz = ownMobiles[m].z - tr.orderZ;
                        const float d2 = dx * dx + dz * dz;
                        if (d2 >= kExpandSiteClearRadius * kExpandSiteClearRadius)
                            continue;
                        const uint32_t h = SafeGetHandle(ownMobiles[m].obj);
                        int slot = -1;
                        for (int c = 0; c < tr.clearedUnitCount; ++c)
                            if (tr.clearedUnit[c] == h)
                            {
                                slot = c;
                                break;
                            }
                        if (slot >= 0 && now - tr.clearedUnitMs[slot] < 2500)
                            continue;
                        float ux = 0.0f, uz = 0.0f;
                        const float d = std::sqrt(d2);
                        if (d < 0.5f)
                        {
                            const float ang = 2.39996323f * static_cast<float>(h & 255);
                            ux = std::cos(ang);
                            uz = std::sin(ang);
                        }
                        else
                        {
                            ux = dx / d;
                            uz = dz / d;
                        }
                        const float target[3] = { tr.orderX + ux * 50.0f, ownMobiles[m].y,
                                                  tr.orderZ + uz * 50.0f };
                        if (!SafeSetCommandWhere(ownMobiles[m].obj, kCmdGoToPosition, target, 1u))
                            continue;
                        if (slot < 0)
                        {
                            if (tr.clearedUnitCount >= 8)
                            {
                                for (int c2 = 1; c2 < 8; ++c2)
                                {
                                    tr.clearedUnit[c2 - 1] = tr.clearedUnit[c2];
                                    tr.clearedUnitMs[c2 - 1] = tr.clearedUnitMs[c2];
                                }
                                tr.clearedUnitCount = 7;
                            }
                            slot = tr.clearedUnitCount++;
                            tr.clearedUnit[slot] = h;
                        }
                        tr.clearedUnitMs[slot] = now;
                        ++pushed;
                    }
                    if (pushed > 0 && InterlockedDecrement(&g_ExpandLogBudget) >= 0)
                        Log(L"[RTS] ai expand team %d: moved %d own units off the building site (%.0f, %.0f)\n", team,
                            pushed, static_cast<double>(tr.orderX), static_cast<double>(tr.orderZ));
                }
                int curWhat = 0, pendWhat = 0, rigBusy = 1;
                if (!ReadInt(reinterpret_cast<uintptr_t>(rig) + RtsPlacement::kCurrentRecordOffset +
                                 RtsPlacement::kRecordWhatOffset,
                             curWhat) ||
                    !ReadInt(reinterpret_cast<uintptr_t>(rig) + RtsPlacement::kPendingRecordOffset +
                                 RtsPlacement::kRecordWhatOffset,
                             pendWhat) ||
                    !ReadInt(reinterpret_cast<uintptr_t>(rig) + kRigBusyOffset, rigBusy))
                    continue;
                // 1.1.0.201: aiCore leaves the rig parked on a finished Go record
                // (what=3, busy 0, pending empty) - seen for whole minutes live on
                // the ally team, which made the 1.1.0.197-200 scan skip forever.
                // Treat that as idle once the rig has not moved for 2 s.
                bool parkedGo = false;
                {
                    float rx = 0.0f, ry = 0.0f, rz = 0.0f;
                    if (SafeReadObjectPosition(rig, rx, ry, rz))
                    {
                        if (tr.rigStillMs == 0 || std::fabs(rx - tr.rigX) > 1.0f || std::fabs(rz - tr.rigZ) > 1.0f)
                        {
                            tr.rigX = rx;
                            tr.rigZ = rz;
                            tr.rigStillMs = now;
                        }
                        else if ((curWhat == Policy::kCmdGo || curWhat == Policy::kCmdBuild) &&
                                 Policy::IsIdleWhat(pendWhat) && rigBusy == 0 && now - tr.rigStillMs >= 2000)
                        {
                            // 1.1.0.209: a stale finished Build record (what=21,
                            // busy 0, no pending) is the same parked state; live
                            // 1.1.0.208: team 2's rig sat on what=21 busy=0 for
                            // the whole session and the builder skipped it.
                            parkedGo = true;
                        }
                    }
                }
                // 1.1.0.208: the CanCommand vtable test answers 0 for AI-owned
                // rigs on a loaded save (live 1.1.0.207: every skip canCmd=0),
                // which blocked the builder outright; the BUILD order itself is
                // still validated by SafeSetCommandWhere below.
                // 1.1.0.260: stuck-order watchdog (see kExpandStuckMs). The
                // engine promotes a new pending command on its next GetWhat, so
                // a fresh BUILD order below is also what cancels the stuck one.
                bool stuckRetry = false;
                if (tr.lastOrderMs != 0 && tr.orderClass != 0)
                {
                    const ULONGLONG stuckBudget = ExpandStuckBudgetMs(tr.orderDist);
                    bool produced = false;
                    for (int o = 0; o < ownBldCount; ++o)
                    {
                        const float dx = ownBld[o].x - tr.orderX;
                        const float dz = ownBld[o].z - tr.orderZ;
                        if (dx * dx + dz * dz <= kExpandBadSpotRadius * kExpandBadSpotRadius)
                        {
                            produced = true;
                            break;
                        }
                    }
                    if (produced)
                    {
                        tr.stuckRetries = 0;
                        tr.orderClass = 0;
                        tr.orderSinceMs = 0;
                        tr.orderDist = 0.0f;
                    }
                    else if (now - (tr.orderSinceMs != 0 ? tr.orderSinceMs : tr.lastOrderMs) >= stuckBudget)
                    {
                        if (tr.badSpotCount >= 12)
                        {
                            for (int bs = 1; bs < 12; ++bs)
                                tr.badSpots[bs - 1] = tr.badSpots[bs];
                            tr.badSpotCount = 11;
                        }
                        tr.badSpots[tr.badSpotCount++] = AiPlacementPolicy::Point{ tr.orderX, tr.orderZ };
                        const uint32_t missedClass = tr.orderClass;
                        const float missedX = tr.orderX;
                        const float missedZ = tr.orderZ;
                        tr.orderClass = 0;
                        tr.orderSinceMs = 0;
                        tr.orderDist = 0.0f;
                        tr.lastOrderMs = 0;
                        tr.lastFailMs = 0;
                        if (++tr.stuckRetries > kExpandMaxStuckRetries)
                        {
                            tr.stuckRetries = 0;
                            tr.lastFailMs = now;
                            if (InterlockedDecrement(&g_ExpandLogBudget) >= 0)
                                Log(L"[RTS] ai expand team %d: build class=0x%08X stuck %d times; expansion paused %d s (bad spots %d)\n",
                                    team, missedClass, kExpandMaxStuckRetries,
                                    static_cast<int>(kExpandFailCooldownMs / 1000), tr.badSpotCount);
                            continue;
                        }
                        stuckRetry = true;
                        if (InterlockedDecrement(&g_ExpandLogBudget) >= 0)
                            Log(L"[RTS] ai expand team %d: build at (%.0f, %.0f) produced no building in %d s - spot blacklisted, retrying elsewhere (bad %d, retry %d/%d)\n",
                                team, static_cast<double>(missedX), static_cast<double>(missedZ),
                                static_cast<int>(stuckBudget / 1000), tr.badSpotCount,
                                tr.stuckRetries, kExpandMaxStuckRetries);
                    }
                }
                if (((!Policy::IsIdle(curWhat, pendWhat) && !parkedGo) || rigBusy != 0) && !stuckRetry)
                {
                    if (tr.lastSkipLogMs == 0 || now - tr.lastSkipLogMs >= 30000)
                    {
                        tr.lastSkipLogMs = now;
                        if (InterlockedDecrement(&g_ExpandLogBudget) >= 0)
                            Log(L"[RTS] ai expand team %d: rig busy what=%d pend=%d busy=%d\n", team, curWhat,
                                pendWhat, rigBusy);
                    }
                    continue;
                }

                // 1.1.0.208: the shipped building stems are not one pattern
                // (NSDF avmuf / abbarr / abtowe / avslf, CCA cvmuf ...; live
                // 1.1.0.207: "class cmuf not found"). Try the candidates per kind.
                // 1.1.0.219 (user 2026-12-26: "let the AI build turrets and spread
                // them out"): the kinds are tried IN ORDER in one pass - a kind
                // that finds no site falls through to the next instead of
                // spending the whole 30 s fail cooldown on the same unplaceable
                // one. Live 1.1.0.218: both aiCore teams logged "no site for
                // avmuf/svmuf" every 30 s (factories < 6 for the whole match),
                // so the turret branch below was never reached and no gun tower
                // was ever ordered.
                // 1.1.0.255 (user 2026-12-27: "why is the constructor unit
                // building armories and factories? it should not be building
                // those. those come from the recycler. compare the lists both
                // of them can build"): the shipped ODF lists -
                //   avcnst.odf [ProducerClass] buildItem1..7 = abspow, abtowe,
                //     abcomm, abbarr, absilo, absupp, abhang  (sv/cv/bv use
                //     sb..., cb..., bb...)
                //   avrecy.odf buildItem6 = avmuf (Factory), buildItem7 = avslf
                //     (Armory) - the Recycler's jobs, not the rig's.
                // The factory and armory kinds moved to the Recycler (the
                // rich-unit scan builds them there and sends them to a geyser).
                enum ExpandKind
                {
                    kKindSilo,
                    kKindBarracks,
                    kKindTurret,
                    kKindPower,
                    kKindComm,
                    kKindSupply,
                    kKindHangar
                };
                // 1.1.0.275 (user 2026-12-27, stage 1 of 3: "Defence priority
                // first then Wave attack then Defend the defensive line"): while
                // hostile units are known to be out (fresh AI-memory contacts,
                // 120 s) the constructor builds GUN TOWERS first, before another
                // silo or barracks. Live 1.273: turr 0 for the whole 39 min while
                // 53 sbsilo orders went first every pass - the base had no
                // towers at all when the player's army arrived.
                int freshThreats = 0;
                {
                    AiMemoryPolicy::Entry memEnts[AiMemoryPolicy::kMaxEntries];
                    const unsigned long long memNow =
                        static_cast<unsigned long long>(static_cast<DWORD>(now));
                    const int memN =
                        AiMemory::Snapshot(team, memEnts, AiMemoryPolicy::kMaxEntries, memNow, 120000ull);
                    for (int e = 0; e < memN; ++e)
                        if (memEnts[e].isStructure || memEnts[e].sightings > 0)
                            ++freshThreats;
                }
                // 1.1.0.300: base belt of gun towers around the Recycler (user:
                // "also have AI build more gun towers. in its base").
                int baseTowerCount = 0;
                if (haveRecycler)
                {
                    for (int t = 0; t < towerPtCount; ++t)
                    {
                        const float ddx = towerPts[t].x - recyX, ddz = towerPts[t].z - recyZ;
                        if (ddx * ddx + ddz * ddz <= kBaseBeltRadius * kBaseBeltRadius)
                            ++baseTowerCount;
                    }
                }
                const bool baseBeltNeeded = haveRecycler && baseTowerCount < kBaseBeltTowers;
                const bool defenceFirst = freshThreats > 0 && turrets < kExpandThreatTurretCap;
                ExpandKind kinds[8];
                int kindN = 0;
                if (defenceFirst || baseBeltNeeded)
                    kinds[kindN++] = kKindTurret;
                // 1.1.0.283 (live 2026-12-30, user: "contructor is not building
                // more barracks or gun towers"): the list was a fixed order with
                // the silo first while silos < 6, and a silo always found a
                // scrap-pile site, so the rig got 26 cbsilo orders in a row and
                // never one for a barracks or a gun tower (live: 4 silos built,
                // barr 0, turr 0 after 24 min). The wanted kinds now ROTATE: after
                // each order the next pass starts at the following kind, so
                // silos, barracks and gun towers all get their turn.
                ExpandKind want[8];
                int wantN = 0;
                if (silos < kExpandMaxSilos)
                    want[wantN++] = kKindSilo;
                // 1.1.0.268: live 1.1.0.266 had 6 barracks crowded around the
                // Recycler (all scrap went there instead of units); 2 was room
                // for the pilots. 1.1.0.285 (user: "build more barracks"): 4,
                // and new ones go beside the outlying factories / armories first.
                if (barracks < kExpandMaxBarracks)
                    want[wantN++] = kKindBarracks;
                if (turrets < kExpandMaxTurrets)
                    want[wantN++] = kKindTurret;
                if (powers < kExpandMaxPowers)
                    want[wantN++] = kKindPower;
                if (comms < 1)
                    want[wantN++] = kKindComm;
                if (supplies < 1)
                    want[wantN++] = kKindSupply;
                if (hangars < 1)
                    want[wantN++] = kKindHangar;
                int rotateStart = 0;
                if (wantN > 0)
                {
                    if (!defenceFirst && tr.expandKindCursor > 0)
                        rotateStart = tr.expandKindCursor % wantN;
                    for (int w = 0; w < wantN; ++w)
                        kinds[kindN++] = want[(rotateStart + w) % wantN];
                }
                if (kindN == 0)
                    continue; // everything capped: nothing more to build

                // Site: rings around the base centroid; the rig's own GetCommand
                // validates the spot (CMD_DROPOFF 8), the strict power filter and
                // the engine plan probe narrow it down.
                const float cx = haveRecycler ? recyX : bx / static_cast<float>(bcount);
                const float cy = by / static_cast<float>(bcount);
                const float cz = haveRecycler ? recyZ : bz / static_cast<float>(bcount);
                // 1.1.0.279 (user 2026-12-28: "the other factories dont have
                // defenses or units to protect them"): outlying factories and
                // armories with no gun tower within kOutpostCoverRadius.
                float outX[8] = {}, outY[8] = {}, outZ[8] = {};
                int outN = 0;
                if (haveRecycler)
                {
                    for (int q = 0; q < outpostBldCount && outN < 8; ++q)
                    {
                        const float dx = outpostBlds[q].x - recyX, dz = outpostBlds[q].z - recyZ;
                        if (dx * dx + dz * dz <= kOutpostMinDist * kOutpostMinDist)
                            continue;
                        int nearTowers = 0;
                        for (int t = 0; t < ownTowerPtCount; ++t)
                        {
                            const float tx = ownTowerPts[t].x - outpostBlds[q].x;
                            const float tz = ownTowerPts[t].z - outpostBlds[q].z;
                            if (tx * tx + tz * tz <= kOutpostCoverRadius * kOutpostCoverRadius)
                                ++nearTowers;
                        }
                        if (nearTowers < kOutpostCoverTowers)
                        {
                            outX[outN] = outpostBlds[q].x;
                            outY[outN] = outpostBlds[q].y;
                            outZ[outN] = outpostBlds[q].z;
                            ++outN;
                        }
                    }
                }
                bool placed = false;
                float pos[3] = { 0.0f, 0.0f, 0.0f };
                float siteY = cy; // 1.1.0.279: outpost towers probe at the outpost's own height
                int siteTries = 0; // per-pass budget: the fall-through runs several kinds
                constexpr float kExpandClearance = 34.0f;       // metres from any standing building
                constexpr float kExpandTurretClearance = 14.0f; // 1.1.0.233: gun towers are small - live 1.1.0.231/232 'no site for cbtowe'
                float siteClearance = kExpandClearance;
                int siteKindNow = -1;
                const char* siteReject = "none"; // 1.1.0.268: last trySite refusal, for the silo probe
                const auto trySite = [&](float sx, float sz) -> bool {
                    if (siteTries >= 1200)
                    {
                        siteReject = "budget";
                        return false;
                    }
                    ++siteTries;
                    // 1.1.0.262: resource awareness. The AI used to place
                    // blind: a building could land on a scrap pile (scavengers
                    // lose the pile), on a free geyser (no room left for the
                    // Recycler's factory/armory) or on ground a scavenger
                    // cannot path to.
                    // - keep every geyser 22 m clear;
                    // - never on a scrap pile: silos 12 m off it (delivery range
                    //   is wider), every other building 18 m off it;
                    // - a silo spot must pass the same engine plan probe for
                    //   the team's scavenger (ground) when one exists.
                    for (int g = 0; g < geyserCount; ++g)
                    {
                        const float dx = geysers[g].x - sx;
                        const float dz = geysers[g].z - sz;
                        if (dx * dx + dz * dz < 22.0f * 22.0f)
                        {
                            siteReject = "geyser";
                            return false;
                        }
                    }
                    for (int sp = 0; sp < scrapPileCount; ++sp)
                    {
                        const float dx = scrapPiles[sp].x - sx;
                        const float dz = scrapPiles[sp].z - sz;
                        const float lim = (siteKindNow == static_cast<int>(kKindSilo)) ? 12.0f : 18.0f;
                        if (dx * dx + dz * dz < lim * lim)
                        {
                            siteReject = "scrap";
                            return false;
                        }
                    }
                    for (int bs = 0; bs < tr.badSpotCount; ++bs)
                    {
                        const float dx = tr.badSpots[bs].x - sx;
                        const float dz = tr.badSpots[bs].z - sz;
                        if (dx * dx + dz * dz < kExpandBadSpotRadius * kExpandBadSpotRadius)
                        {
                            siteReject = "badspot";
                            return false;
                        }
                    }
                    for (int b = 0; b < blockCount; ++b)
                    {
                        const float dx = blocks[b].x - sx;
                        const float dz = blocks[b].z - sz;
                        if (dx * dx + dz * dz < siteClearance * siteClearance)
                        {
                            siteReject = "block";
                            return false;
                        }
                    }
                    // 1.1.0.263: "it should check how many units are around a
                    // spot its building on" - a crowded candidate is skipped
                    // for a quieter one (the constructor cannot drop there).
                    if (ownMobileCount > 0)
                    {
                        int crowd = 0;
                        for (int m = 0; m < ownMobileCount; ++m)
                        {
                            const float dx = ownMobiles[m].x - sx;
                            const float dz = ownMobiles[m].z - sz;
                            if (dx * dx + dz * dz < siteClearance * siteClearance)
                                ++crowd;
                        }
                        if (crowd >= kExpandMaxCrowd)
                        {
                            siteReject = "crowd";
                            return false;
                        }
                    }
                    pos[0] = sx;
                    pos[1] = siteY;
                    pos[2] = sz;
                    int result = 0;
                    SuppressRtsGhostRecord(true);
                    const bool queried = SafeRigGetCommand(rig, pos, result);
                    SuppressRtsGhostRecord(false);
                    if (!queried)
                    {
                        siteReject = "rigquery";
                        return false;
                    }
                    result = FilterRtsPowerPlacement(rig, result);
                    if (result != Policy::kCmdDropoff)
                    {
                        siteReject = "rigresult";
                        return false;
                    }
                    float length = 0.0f;
                    if (!ProbeCraftPlan(rig, pos[0], pos[2], length))
                    {
                        siteReject = "rigplan";
                        return false;
                    }
                    if (siteKindNow == static_cast<int>(kKindSilo) && scavObj != nullptr)
                    {
                        float scavLen = 0.0f;
                        if (!ProbeCraftPlan(scavObj, pos[0], pos[2], scavLen))
                        {
                            siteReject = "scavplan";
                            return false;
                        }
                    }
                    return true;
                };
                const uintptr_t rigModeList = reinterpret_cast<uintptr_t>(rig) + 0x1A4;
                int modeSelSaved = -1;
                ReadInt(rigModeList + 0x30, modeSelSaved);
                for (int ki = 0; ki < kindN && !placed; ++ki)
                {
                    const ExpandKind kind = kinds[ki];
                    siteKindNow = static_cast<int>(kind);
                    char odf[16] = {};
                    const bool wantTurret = kind == kKindTurret;
                    siteClearance = wantTurret ? kExpandTurretClearance : kExpandClearance;
                    const bool wantSilo = kind == kKindSilo;
                    const bool wantBarracks = kind == kKindBarracks; // 1.1.0.285: barracks beside outposts
                    const char* cands[4] = {};
                    int candN = 0;
                    const auto addCand = [&](const char* s) {
                        if (candN < 4)
                            cands[candN++] = s;
                    };
                    static char buf0[16], buf1[16], buf2[16];
                    switch (kind)
                    {
                    case kKindPower:
                        buf0[0] = prefix; strcpy(buf0 + 1, "bspow"); addCand(buf0);
                        buf1[0] = prefix; strcpy(buf1 + 1, "spow"); addCand(buf1);
                        break;
                    case kKindComm:
                        buf0[0] = prefix; strcpy(buf0 + 1, "bcomm"); addCand(buf0);
                        buf1[0] = prefix; strcpy(buf1 + 1, "comm"); addCand(buf1);
                        break;
                    case kKindSupply:
                        buf0[0] = prefix; strcpy(buf0 + 1, "bsupp"); addCand(buf0);
                        buf1[0] = prefix; strcpy(buf1 + 1, "supp"); addCand(buf1);
                        break;
                    case kKindHangar:
                        buf0[0] = prefix; strcpy(buf0 + 1, "bhang"); addCand(buf0);
                        buf1[0] = prefix; strcpy(buf1 + 1, "hang"); addCand(buf1);
                        break;
                    case kKindSilo:
                        buf0[0] = prefix; strcpy(buf0 + 1, "bsilo"); addCand(buf0);
                        buf1[0] = prefix; strcpy(buf1 + 1, "vsilo"); addCand(buf1);
                        buf2[0] = prefix; strcpy(buf2 + 1, "silo"); addCand(buf2);
                        break;
                    case kKindBarracks:
                        buf0[0] = prefix; strcpy(buf0 + 1, "bbarr"); addCand(buf0);
                        buf1[0] = prefix; strcpy(buf1 + 1, "barr"); addCand(buf1);
                        break;
                    case kKindTurret:
                        // 1.1.0.198 F4: gun towers on the threat corridor.
                        buf0[0] = prefix; strcpy(buf0 + 1, "btowe"); addCand(buf0);
                        buf1[0] = prefix; strcpy(buf1 + 1, "towe"); addCand(buf1);
                        break;
                    }
                    void* cls = nullptr;
                    for (int ci = 0; ci < candN && cls == nullptr; ++ci)
                    {
                        strncpy_s(odf, sizeof(odf), cands[ci], _TRUNCATE);
                        __try
                        {
                            cls = findClass(odf);
                        }
                        __except (EXCEPTION_EXECUTE_HANDLER)
                        {
                            cls = nullptr;
                        }
                    }
                    if (cls == nullptr)
                    {
                        if (InterlockedDecrement(&g_ExpandLogBudget) >= 0)
                            Log(L"[RTS] ai expand team %d: class %hs not found\n", team, odf);
                        continue; // next kind
                    }
                    // 1.1.0.223: the rig has to have the building class picked as
                    // its ACTIVE MODE before ConstructionRig::GetCommand(pos) -
                    // with mode 1 it answers 3 (plain Go) at every spot and
                    // trySite (result == kCmdDropoff 8) rejects all of them.
                    // Live 1.1.0.222: 64 ai expand attempts, every one 'no site',
                    // geyser probe q=1 stock=3 strict=3 probe=1 (= mode 1).
                    // 1.1.0.224: Producer::SetActiveMode (0x5AEAB0) does NOT write
                    // the rig's drop class - ConstructionRig::SetActiveMode
                    // (0x49D0E0, vtable slot 11) is the one that stores the picked
                    // building class at rig+0x370 (live 1.1.0.223: still stock=3
                    // and rig+0x370 == 0 after the Producer call).
                    // 1.1.0.225: SetActiveMode issues CMD_BUILD on the rig, which
                    // leaves it BUSY ([rig+0x228] != 0) for a while, and
                    // ConstructionRig::GetCommand answers 0 while busy (live
                    // 1.1.0.224: geyser probe stock=0 right after the call; a
                    // minute later the ModeList at rig+0x1A4 has selected index 4
                    // -> the class and +0x228 is 0 again). So pick the class as the
                    // rig mode on this pass, and let the NEXT pass (rig settled,
                    // mode already the class) do the GetCommand probe. Never call
                    // SetActiveMode again while the mode already is the class.
                    // 1.1.0.227: live 1.1.0.225: the 'picked ... as the rig mode'
                    // line repeated every 250 ms, always 'was 0x1' - the rig's
                    // ModeList (u32[11] entries at rig+0x1A4, selected index at
                    // +0x30) is rebuilt back to its default list between passes,
                    // so a mode picked on one pass is gone by the next. The probe
                    // has to run in the SAME pass: select the class by writing
                    // the ModeList slot + selected index and the drop class at
                    // rig+0x370 (what ConstructionRig::GetCommand 0x49D230 reads:
                    // mode = list[selected], > 0x1A = picked building class), then
                    // probe right away. The old selected index is put back after
                    // the kind loop (the engine's own UpdateModeList refills the
                    // list anyway).
                    {
                        const int clsInt = static_cast<int>(reinterpret_cast<uintptr_t>(cls));
                        int slot = -1;
                        for (int i = 0; i < 11; ++i)
                        {
                            int v = 0;
                            if (ReadInt(rigModeList + static_cast<uintptr_t>(i) * 4, v) && v == clsInt)
                            {
                                slot = i;
                                break;
                            }
                        }
                        if (slot < 0)
                        {
                            slot = 10; // spare slot: put the wanted class there
                            WriteBytes(rigModeList + 40, &clsInt, sizeof(clsInt));
                        }
                        WriteBytes(rigModeList + 0x30, &slot, sizeof(slot));
                        WriteBytes(reinterpret_cast<uintptr_t>(rig) + 0x370, &clsInt, sizeof(clsInt));
                    }
                    // 1.1.0.198 F4/F5: preferred sites first - silos toward the
                    // nearest scrap pile, towers on the threat corridor.
                    const char* siteTag = "rings";
                    AiPlacementPolicy::Point cand[AiPlacementPolicy::kMaxSiloCandidates];
                    int candCount = 0;
                    if (wantSilo)
                    {
                        // 1.1.0.266 (user: "silos should be way out. where the
                        // scrap piles are. its redundant to have silos next to
                        // recycler"): silo sites stand AT the scrap piles (ring
                        // around each pile, nearest pile first), not between
                        // the base and the pile.
                        candCount = AiPlacementPolicy::SiloNearScrapSites(cx, cz, scrapPiles, scrapPileCount, cand,
                                                                          AiPlacementPolicy::kMaxSiloCandidates);
                        for (int c = 0; c < candCount && !placed; ++c)
                            if (trySite(cand[c].x, cand[c].z))
                            {
                                placed = true;
                                siteTag = "scrap";
                            }
                    }
                    else if (wantBarracks)
                    {
                        // 1.1.0.285 (user: "the AI should build around the other
                        // factories and armories. i dont see enough building from
                        // them"): a new barracks goes beside an outlying factory /
                        // armory first (26 / 40 / 56 m around it), the base rings
                        // below only when no outpost takes it.
                        static const float kOutpostBarracksRing[] = { 26.0f, 40.0f, 56.0f };
                        for (int q = 0; q < outpostBldCount && !placed; ++q)
                        {
                            const float odx = outpostBlds[q].x - recyX, odz = outpostBlds[q].z - recyZ;
                            if (odx * odx + odz * odz <= kOutpostMinDist * kOutpostMinDist)
                                continue;
                            siteY = outpostBlds[q].y;
                            for (int rr = 0; rr < 3 && !placed; ++rr)
                                for (int aa = 0; aa < 12 && !placed; ++aa)
                                {
                                    const float ang = 0.5235988f * static_cast<float>(aa);
                                    if (trySite(outpostBlds[q].x + std::cos(ang) * kOutpostBarracksRing[rr],
                                                outpostBlds[q].z + std::sin(ang) * kOutpostBarracksRing[rr]))
                                    {
                                        placed = true;
                                        siteTag = "outpost";
                                    }
                                }
                        }
                        siteY = cy;
                    }
                    else if (wantTurret)
                    {
                        // 1.1.0.300: the base belt first - gun towers on the ring
                        // around the Recycler (16 bearings, alternating 84 / 102 m),
                        // before outpost and corridor towers.
                        if (haveRecycler && baseTowerCount < kBaseBeltTowers)
                        {
                            siteY = cy;
                            for (int aa = 0; aa < 16 && !placed; ++aa)
                            {
                                const int slot = (aa + team * 3 + baseTowerCount) & 15;
                                const float ang = (3.14159265f * 2.0f / 16.0f) * static_cast<float>(slot);
                                const float rad = (slot & 1) ? kBaseBeltRing : kBaseBeltRingAlt;
                                if (trySite(cx + rad * std::cos(ang), cz + rad * std::sin(ang)))
                                {
                                    placed = true;
                                    siteTag = "basebelt";
                                }
                            }
                            siteY = cy;
                        }
                        // 1.1.0.279: a gun tower of its own for every outlying
                        // factory / armory comes before the corridor towers.
                        // 1.1.0.285: four rings x 12 bearings for the 4-tower belt.
                        static const float kOutpostRing[] = { 18.0f, 28.0f, 40.0f, 54.0f };
                        for (int q = 0; q < outN && !placed; ++q)
                        {
                            siteY = outY[q];
                            for (int rr = 0; rr < 4 && !placed; ++rr)
                                for (int aa = 0; aa < 12 && !placed; ++aa)
                                {
                                    const float ang = 0.5235988f * static_cast<float>(aa);
                                    if (trySite(outX[q] + std::cos(ang) * kOutpostRing[rr],
                                                outZ[q] + std::sin(ang) * kOutpostRing[rr]))
                                    {
                                        placed = true;
                                        siteTag = "outpost";
                                    }
                                }
                        }
                        siteY = cy;
                        if (!placed)
                        {
                            const unsigned long long memNow =
                                static_cast<unsigned long long>(static_cast<DWORD>(now));
                            AiMemoryPolicy::Entry ents[AiMemoryPolicy::kMaxEntries];
                            const int memCount = AiMemory::Snapshot(team, ents, AiMemoryPolicy::kMaxEntries, memNow,
                                                                    kExpandThreatFreshMs);
                            AiPlacementPolicy::Point threats[AiMemoryPolicy::kMaxEntries];
                            int threatCount = 0;
                            for (int e = 0; e < memCount; ++e)
                                threats[threatCount++] = AiPlacementPolicy::Point{ ents[e].x, ents[e].z };
                            candCount = AiPlacementPolicy::CorridorSites(cx, cz, threats, threatCount, cand,
                                                                         AiPlacementPolicy::kMaxCandidates);
                            // 1.1.0.207: no fresh sighting = no corridor site; the ring
                            // search below still places the tower (the constructor keeps
                            // building defensive towers).
                            for (int c = 0; c < candCount && !placed; ++c)
                                if (trySite(cand[c].x, cand[c].z))
                                {
                                    placed = true;
                                    siteTag = "corridor";
                                }
                        }
                    }
                    // 1.1.0.270: live 1.1.0.269 (a save whose base sits inside the
                    // scrap fields) every 36..152 m ring spot for the turret and
                    // the support buildings was rejected (scrap 18 m / building
                    // 14-34 m) - the rings now run out to 350 m.
                    static const float kRingR[] = { 36.0f, 52.0f, 68.0f, 84.0f,  100.0f, 116.0f, 134.0f,
                                                    152.0f, 175.0f, 200.0f, 230.0f, 265.0f, 305.0f, 350.0f };
                    // 1.1.0.266 (user: "its redundant to have silos next to
                    // recycler"): a silo never uses the inner base rings.
                    // 1.1.0.273: live 1.272 every pile-ring candidate was
                    // rejected (rigresult/crowd, base-leftover piles 43-130 m
                    // out) and the silo never built; a silo with no pile spot
                    // now falls back to the OUTER rings only (152..350 m from
                    // the Recycler, kRingR index 7+). No pile data at all ->
                    // every ring as before.
                    // 1.1.0.315: per-kind starting ring, matching how the player
                    // lays a base out (live probe): powers 215-355 m, comm 179 m,
                    // supply 140 m / hangar 142 m, barracks row ~380 m.
                    int ringStart = 0;
                    if (wantSilo && candCount > 0)
                        ringStart = 7;
                    else if (kind == kKindPower)
                        ringStart = 10; // 230..350 m
                    else if (kind == kKindComm)
                        ringStart = 8; // 175..350 m
                    else if (kind == kKindSupply || kind == kKindHangar)
                        ringStart = 5; // 116..350 m
                    else if (kind == kKindBarracks)
                        ringStart = 11; // 265..350 m when no outpost site exists
                    for (int r = ringStart; r < 14 && !placed; ++r)
                    {
                        for (int a = 0; a < 16 && !placed; ++a)
                        {
                            // 1.1.0.219: a new tower starts 3 slots further round
                            // the ring than the last one (turrets count), so the
                            // gun towers are spread around the base instead of
                            // filling one angle first.
                            const int slot = (a + team * 3 + (wantTurret ? turrets * 3 : 0)) & 15;
                            const float ang = (3.14159265f * 2.0f / 16.0f) * static_cast<float>(slot);
                            if (trySite(cx + kRingR[r] * std::cos(ang), cz + kRingR[r] * std::sin(ang)))
                                placed = true;
                        }
                    }
                    if (!placed)
                    {
                        if (InterlockedDecrement(&g_ExpandLogBudget) >= 0)
                            Log(L"[RTS] ai expand team %d: no site for %hs around (%.0f, %.0f) scrap %d/%d geys=%d\n", team,
                                odf, static_cast<double>(cx), static_cast<double>(cz), scrap, scrapMax, geyserCount);
                        if (wantSilo && candCount > 0 && now - tr.lastSiloProbeMs >= 10000)
                        {
                            tr.lastSiloProbeMs = now;
                            Log(L"[RTS] ai expand team %d: silo probe cand (%.0f, %.0f) of %d pile-ring sites "
                                L"rejected at %hs\n",
                                team, static_cast<double>(cand[0].x), static_cast<double>(cand[0].z), candCount,
                                siteReject);
                        }
                        continue; // next kind in the same pass
                    }
                    if (!SafeSetCommandWhere(rig, Policy::kCmdBuild, pos, static_cast<uint32_t>(reinterpret_cast<uintptr_t>(cls))))
                    {
                        tr.lastFailMs = now;
                        placed = false;
                        if (InterlockedDecrement(&g_ExpandLogBudget) >= 0)
                            Log(L"[RTS] ai expand team %d: BUILD order refused for %hs\n", team, odf);
                        break;
                    }
                    // 1.1.0.271: a re-order of the SAME spot and class keeps the
                    // original orderSinceMs so the stuck watchdog still fires
                    // after kExpandStuckMs of no building.
                    const uint32_t newOrderClass = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(cls));
                    {
                        const float odx = pos[0] - tr.orderX;
                        const float odz = pos[2] - tr.orderZ;
                        const bool sameOrder = tr.orderClass == newOrderClass && tr.orderSinceMs != 0 &&
                                               odx * odx + odz * odz <= 25.0f;
                        if (!sameOrder)
                            tr.orderSinceMs = now;
                        // 1.1.0.274: travel distance for the stuck budget.
                        float rx = 0.0f, ry = 0.0f, rz = 0.0f;
                        float ordDist = 0.0f;
                        if (SafeReadObjectPosition(rig, rx, ry, rz))
                        {
                            const float rdx = pos[0] - rx, rdz = pos[2] - rz;
                            ordDist = std::sqrt(rdx * rdx + rdz * rdz);
                        }
                        tr.orderDist = (!sameOrder || ordDist > tr.orderDist) ? ordDist : tr.orderDist;
                    }
                    tr.lastOrderMs = now;
                    tr.orderX = pos[0];
                    tr.orderZ = pos[2];
                    tr.orderClass = newOrderClass;
                    tr.expandKindCursor = rotateStart + (ki >= (defenceFirst ? 1 : 0) ? (ki - (defenceFirst ? 1 : 0)) + 1 : 0); // 1.1.0.283: next kind first
                    if (InterlockedDecrement(&g_ExpandLogBudget) >= 0)
                        Log(L"[RTS] ai expand team %d rig=0x%08X build %hs class=0x%08X at (%.0f, %.0f) site=%hs scrap %d/%d (rich, fac %d arm %d silo %d barr %d turr %d thr %d%hs)\n",
                            team, SafeGetHandle(rig), odf, static_cast<uint32_t>(reinterpret_cast<uintptr_t>(cls)),
                            static_cast<double>(pos[0]), static_cast<double>(pos[2]), siteTag, scrap, scrapMax, factories,
                            armories, silos, barracks, turrets, freshThreats, defenceFirst ? " def-prio" : "");
                }
                if (modeSelSaved >= 0)
                    WriteBytes(rigModeList + 0x30, &modeSelSaved, sizeof(modeSelSaved));
                if (!placed)
                    tr.lastFailMs = now;
            }
        }

        // ---- Rich aiCore team war production + sorties (1.1.0.202, user) ------
        // "when its over the threshold it should keep building offensive and
        // defensive units. some should stay but most of them should be sent out
        // if there is abundance. the ally is not helping me if it does not
        // attack at least periodically."
        // Applies to the same teams as the expansion builder (skirmish
        // Advanced/full -> CR aiCore) while the team scrap is at/over 60% of
        // its cap:
        //   production: every idle Factory gets the stock build pick
        //     (Producer::SetActiveMode with the unit GameObjectClass*, the call
        //     the build menu makes) from the faction's available combat list
        //     (vtank, vturr, vwalk, vltnk, vrckt, vfigh, vapc - whichever exist),
        //     round robin -> offensive and defensive units both.
        //   sortie: every 45 s the idle combat units are counted; the ones
        //     nearest the base (max 6, a third of the army) stay as the reserve,
        //     the others get the Hunt order (what 20) so they go out and fight
        //     (the hunt keeper + hover-attack take it from there).
        // Kill switch OPENSHIM_DISABLE_AI_RICH_UNITS; logs [RTS] ai unit ...
        // 1.1.0.218 (user 2026-12-26: "so many units around my allys recycler
        // ... all the offensive should have been sent to hunt or attack"):
        // the surplus units this team's sortie sent out stay on a roster and
        // are re-ordered whenever aiCore's role pass (CR UpdateUnitRoles, 5 s
        // beat) puts them back on DEFEND the Recycler or idle. Live 1.1.0.217
        // session: the sortie's Hunt (what 20) was replaced by DEFEND
        // <recycler> 0.25-1 s later and 81 of 81 combat units sat around the
        // Recycler. The sortie now gives the surplus an explicit ATTACK on the
        // nearest hostile structure (craft when none is left) and the reclaim
        // step re-sends it every scan the unit is seen on DEFEND/idle again.
        struct RichSurplusUnit
        {
            uint32_t handle;
            uint32_t targetHandle; // the ATTACK target given (0 = Hunt fallback)
            ULONGLONG lastOrderMs;
        };
        constexpr int kRichSurplusMax = 160;
        struct RichUnitTrack
        {
            ULONGLONG lastOrderMs;
            ULONGLONG lastSortieMs;
            ULONGLONG lastFailMs;
            int nextPick;
            // 1.1.0.272: rotating factory cursor - the production step always
            // started the idle scan at factories[0], so one factory took every
            // order and the extra factories never got one (live 1.270: 6
            // deployed factories, only 0x29ca720 ever had a build class).
            int nextFactoryPick;
            RichSurplusUnit surplus[kRichSurplusMax];
            int surplusCount;
            ULONGLONG lastRecyOrderMs; // 1.1.0.255: Recycler build-order spacing
            ULONGLONG lastRecyFailMs;
            ULONGLONG lastProdDeployMs; // 1.1.0.255: go-to-geyser order spacing
            ULONGLONG lastScavOrderMs;  // 1.1.0.317: Recycler scavenger rebuild spacing
            ULONGLONG lastScavDefendMs; // 1.1.0.317: scavenger guard response spacing
            ULONGLONG lastNoTargetLogMs; // 1.1.0.282: "wave held - no hostile target" log beat
            bool hasHostileTarget;      // 1.1.0.282: any hostile building/craft exists for this team
        };
        RichUnitTrack g_RichUnitTrack[16];
        constexpr ULONGLONG kRichUnitOrderMs = 1000; // 1.1.0.299 (user 2026-12-31: "can you increase the units AI produces"): was 2000
        constexpr int kRichProduceBatch = 6;         // 1.1.0.299: was 3 (all factories a pass)
        constexpr ULONGLONG kRichUnitFailMs = 20000;
        constexpr ULONGLONG kRichSortieMs = 12000;
        constexpr ULONGLONG kRichSortieReactiveMs = 10000; // enemy craft seen out: answer fast
        constexpr int kRichSortieReserve = 10; // 1.1.0.207 (user): 10 stay, the rest hunt
        // 1.1.0.276 (user 2026-12-27, stage 2 of 3: "Wave attack"): idle combat
        // units gather until this many are ready and then go out together at
        // ONE shared target; fewer leave at once only when a hostile is at the
        // door (fresh contact within kWaveHomeThreatRadius of the base).
        constexpr int kWaveMinUnits = 6;
        constexpr float kWaveHomeThreatRadius = 250.0f;
        // 1.1.0.277 (user 2026-12-27, stage 3 of 3: "Defend the defensive line"):
        // the line is the turret ring around the Recycler (outer edge ~130 m).
        // A hostile CRAFT inside kDefLineRadius is the target every mobile
        // defender answers first; howitzers deploy INSIDE the line (76-86 m),
        // turrets on it (105-133 m).
        constexpr float kDefLineRadius = 140.0f;
        constexpr ULONGLONG kRichReclaimMs = 2000; // per-unit spacing of the DEFEND-override re-order
        // 1.1.0.268 (user 2026-12-28: "for advanced it should expand its
        // territory and use the other geysers since they are available"):
        // Advanced (aiCore) teams may run up to 6 factories and 3 armories, on
        // the map's free geysers further and further out; the geyser ceiling
        // below still bounds the producers by the geyser count. Dynamic /
        // Basic teams do not come through this code at all.
        // 1.1.0.317 (user: "have the AI build more scavengers i dont want it to
        // starve for scrap. apply it to both modes"): the Recycler keeps the team
        // at >= 8 scavengers (avrecy.odf buildItem1 = avscav, scrapCost 4; the
        // player fields 4). Counted before any other Recycler build order.
        constexpr int kAiScavengerTarget = 8;
        constexpr ULONGLONG kRichScavOrderMs = 1500;
        // 1.1.0.317 ("the defenses should keep the scavengers safe"): a hostile
        // craft this close to an own scavenger is attacked by the nearest idle
        // combat units (up to 2); the deployed turrets and gun towers fire on
        // their own range. Per-team cooldown.
        constexpr float kScavDefendRadius = 120.0f;
        constexpr ULONGLONG kScavDefendCooldownMs = 6000;
        // 1.1.0.318 (user: "have offensive units do the job anything that deploys
        // like howitzers and turrets need to stay in place and only move when
        // there are no enemies"): a deployable (turret tank / howitzer) gets no
        // move order from the shim while the team has a fresh enemy contact
        // (AiMemory::Count within 60 s > 0) - it holds its post and fires from
        // there; ring spread and siege standoff moves only run on a quiet field.
        // 1.1.0.318 ("offensive extra offensive units should defend scavengers"):
        // the kScavGuardReserve nearest-base idle combat units stay behind the
        // wave as the scavenger guard pool (the guard pass sends them).
        constexpr int kScavGuardReserve = 4;
        constexpr int kRichMaxFactories = 4; // 1.1.0.315: 6 -> 4 (player base: 4 factories)
        constexpr int kRichMaxUnits = 160;
        // 1.1.0.255: the Recycler builds the Factory and Armory (avrecy.odf
        // buildItem6/7); the constructor no longer does.
        // 1.1.0.257 (user 2026-12-27: "there are too many armories and
        // factories. it should only build up what the map makes"): a base
        // grows to 3 factories and 1 armory at most, and never more producer
        // structures than the map's geysers can hold (the Recycler counts as
        // one of them).
        constexpr int kRichMaxArmories = 1; // 1.1.0.315: 3 -> 1 (player base: 1 armory)
        constexpr ULONGLONG kRichRecyclerOrderMs = 2500; // 1.1.0.299: was 5000
        constexpr ULONGLONG kRichProcDeployMs = 8000;
        bool g_RichUnitsOff = false;
        bool g_RichUnitsOffRead = false;
        volatile long g_RichUnitLogBudget = 96;
        // 1.1.0.272: the budget was never refilled (declared 96, only ever
        // decremented) - after ~96 lines the production/sortie/spread logs went
        // silent for the rest of the session (live 1.270: 1 'factory 0x' line
        // in 50 min). Refilled once a minute like the expand budget.
        ULONGLONG g_RichUnitLogWindowMs = 0;

        // Combat-unit ODF stems after the faction letter: the menu's offensive
        // and defensive lines interleaved (user 2026-12-26: defense belongs to
        // turrets, howitzers and gun towers; the build list mixes them in so
        // the team keeps a static defense while the rest goes out). A missing
        // stem simply does not resolve and the pick moves on.
        const char* const kRichUnitStems[] = { "vtank", "vturr", "vwalk", "vartl", "vtank", "vltnk",
                                               "vrckt", "vturr", "vfigh", "vartl", "vapc", "vwalk" };
        constexpr int kRichUnitStemCount = static_cast<int>(sizeof(kRichUnitStems) / sizeof(kRichUnitStems[0]));

        bool RichFactoryIdle(void* factory, int& curWhat, int& pendWhat)
        {
            curWhat = 0;
            pendWhat = 0;
            int buildClass = 0;
            if (!ReadInt(reinterpret_cast<uintptr_t>(factory) + 0xAC, curWhat) ||
                !ReadInt(reinterpret_cast<uintptr_t>(factory) + 0xCC, pendWhat) ||
                !ReadInt(reinterpret_cast<uintptr_t>(factory) + 0x300, buildClass))
                return false;
            if (buildClass != 0)
                return false;
            const auto ok = [](int w) { return w == 0 || w == 1 || w == 2 || w == Policy::kCmdBuild; };
            return ok(curWhat) && ok(pendWhat);
        }

        // Nearest hostile structure (any enemy Building that is not a mine),
        // else the nearest hostile craft. Same target test as the APC raid
        // (ScanHuntBuildings): enemy team, not allied, Building/Craft RTTI.
        void* PickSortieTarget(void* self, float ux, float uy, float uz, size_t n, float& outDist)
        {
            outDist = 0.0f;
            if (g_FnIsAlly == nullptr)
                return nullptr;
            int ownTeam = 0;
            if (!ReadInt(reinterpret_cast<uintptr_t>(self) + kGameObjectActualTeamOffset, ownTeam))
                return nullptr;
            void* bestBuilding = nullptr;
            float bestBuildingSq = 0.0f;
            void* bestCraft = nullptr;
            float bestCraftSq = 0.0f;
            for (size_t i = 0; i < n; ++i)
            {
                void* const other = g_ObjectScratch[i];
                if (!other || other == self)
                    continue;
                int team = 0;
                if (!ReadInt(reinterpret_cast<uintptr_t>(other) + kGameObjectActualTeamOffset, team) || team < 1 ||
                    team == ownTeam)
                    continue;
                bool ally = true;
                __try
                {
                    ally = g_FnIsAlly(self, other) != 0;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    continue;
                }
                if (ally)
                    continue;
                const uintptr_t vtable = reinterpret_cast<uintptr_t>(ReadPtr(reinterpret_cast<uintptr_t>(other)));
                if (!vtable)
                    continue;
                RttiNameBuffer otherName;
                const bool building = VtableDerivesFrom(vtable, ".?AVBuilding@@");
                const bool craft = VtableDerivesFrom(vtable, ".?AVCraft@@");
                if (!Policy::IsHuntTarget(building, craft, RttiName(other, otherName)))
                    continue;
                float ox = 0.0f, oy = 0.0f, oz = 0.0f;
                if (!SafeReadObjectPosition(other, ox, oy, oz))
                    continue;
                const float dx = ox - ux, dy = oy - uy, dz = oz - uz;
                const float dSq = dx * dx + dy * dy + dz * dz;
                if (building)
                {
                    if (bestBuilding == nullptr || dSq < bestBuildingSq)
                    {
                        bestBuilding = other;
                        bestBuildingSq = dSq;
                    }
                }
                else if (bestCraft == nullptr || dSq < bestCraftSq)
                {
                    bestCraft = other;
                    bestCraftSq = dSq;
                }
            }
            void* const best = bestBuilding != nullptr ? bestBuilding : bestCraft;
            if (best != nullptr)
            {
                const float bestSq = bestBuilding != nullptr ? bestBuildingSq : bestCraftSq;
                outDist = bestSq > 0.0f ? static_cast<float>(std::sqrt(static_cast<double>(bestSq))) : 0.0f;
            }
            return best;
        }

        // 1.1.0.284 (user 2026-12-30: "apc's are just hitting a wall. can you
        // make their hunt behavior like the other offensive units for example
        // tanks"): PickSortieTarget's nearest hostile can sit behind a cliff or
        // in an unpathable pocket - the non-wingman sortie (APC / walker, no
        // stock Hunt state) was ordered to ATTACK it anyway and ground against
        // the wall for good. Same pick, but only targets the engine's own path
        // plan reaches from the unit (FindPlanForObject, BAD_PATH rejected):
        // nearest reachable building first, reachable craft when none.
        void* PickReachableSortieTarget(void* self, float ux, float uy, float uz, size_t n, float& outDist)
        {
            outDist = 0.0f;
            if (g_FnIsAlly == nullptr)
                return nullptr;
            int ownTeam = 0;
            if (!ReadInt(reinterpret_cast<uintptr_t>(self) + kGameObjectActualTeamOffset, ownTeam))
                return nullptr;
            struct Cand
            {
                void* obj;
                float dSq;
                float x;
                float z;
            };
            enum { kMaxCands = 10 };
            Cand blds[kMaxCands] = {};
            Cand crfts[kMaxCands] = {};
            int bldN = 0;
            int crftN = 0;
            for (size_t i = 0; i < n; ++i)
            {
                void* const other = g_ObjectScratch[i];
                if (!other || other == self)
                    continue;
                int team = 0;
                if (!ReadInt(reinterpret_cast<uintptr_t>(other) + kGameObjectActualTeamOffset, team) || team < 1 ||
                    team == ownTeam)
                    continue;
                bool ally = true;
                __try
                {
                    ally = g_FnIsAlly(self, other) != 0;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    continue;
                }
                if (ally)
                    continue;
                const uintptr_t vtable = reinterpret_cast<uintptr_t>(ReadPtr(reinterpret_cast<uintptr_t>(other)));
                if (!vtable)
                    continue;
                RttiNameBuffer otherName;
                const bool building = VtableDerivesFrom(vtable, ".?AVBuilding@@");
                const bool craft = VtableDerivesFrom(vtable, ".?AVCraft@@");
                if (!Policy::IsHuntTarget(building, craft, RttiName(other, otherName)))
                    continue;
                float ox = 0.0f, oy = 0.0f, oz = 0.0f;
                if (!SafeReadObjectPosition(other, ox, oy, oz))
                    continue;
                const float dx = ox - ux, dy = oy - uy, dz = oz - uz;
                const float dSq = dx * dx + dy * dy + dz * dz;
                Cand* list = building ? blds : crfts;
                int& cnt = building ? bldN : crftN;
                if (cnt < kMaxCands)
                {
                    list[cnt++] = Cand{ other, dSq, ox, oz };
                }
                else
                {
                    int worst = 0;
                    for (int k = 1; k < kMaxCands; ++k)
                        if (list[k].dSq > list[worst].dSq)
                            worst = k;
                    if (dSq < list[worst].dSq)
                        list[worst] = Cand{ other, dSq, ox, oz };
                }
            }
            for (int pass = 0; pass < 2; ++pass)
            {
                Cand* list = pass == 0 ? blds : crfts;
                const int cnt = pass == 0 ? bldN : crftN;
                for (int a = 1; a < cnt; ++a) // insertion sort by distance
                {
                    const Cand key = list[a];
                    int j = a - 1;
                    while (j >= 0 && list[j].dSq > key.dSq)
                    {
                        list[j + 1] = list[j];
                        --j;
                    }
                    list[j + 1] = key;
                }
                for (int k = 0; k < cnt; ++k)
                {
                    float planLen = 0.0f;
                    if (!ProbeCraftPlan(self, list[k].x, list[k].z, planLen))
                        continue;
                    outDist = static_cast<float>(std::sqrt(static_cast<double>(list[k].dSq)));
                    return list[k].obj;
                }
            }
            return nullptr;
        }

        // 1.1.0.284: the tank hunt's spot pick (HuntTask::Try_New_Hunt /
        // Choose_Next_Spot: a random scrap pile position, else a random object
        // position on the map) with the engine path plan as the gate, so a
        // roaming APC / walker gets a reachable spot instead of the fixed
        // 420 m golden-angle Go-To that used to end against a cliff or the map
        // edge. The roam keeper re-picks when the unit arrives or stalls.
        bool PickRoamSpot(void* craft, float ux, float uz, size_t n, float& outX, float& outZ)
        {
            static uint32_t rng = 0x9E3779B9u;
            const auto nextRand = []() -> uint32_t {
                rng = rng * 1664525u + 1013904223u;
                return rng >> 8;
            };
            float scrapX[256], scrapZ[256];
            int scrapN = 0;
            float objX[256], objZ[256];
            int objN = 0;
            for (size_t i = 0; i < n; ++i)
            {
                void* const other = g_ObjectScratch[i];
                if (!other || other == craft)
                    continue;
                float ox = 0.0f, oy = 0.0f, oz = 0.0f;
                if (!SafeReadObjectPosition(other, ox, oy, oz))
                    continue;
                if (objN < 256)
                {
                    objX[objN] = ox;
                    objZ[objN] = oz;
                    ++objN;
                }
                char lbl[16] = {};
                if (WorldLabel(other, lbl, sizeof(lbl)) && std::strcmp(lbl, "scrap") == 0 && scrapN < 256)
                {
                    scrapX[scrapN] = ox;
                    scrapZ[scrapN] = oz;
                    ++scrapN;
                }
            }
            for (int pass = 0; pass < 2; ++pass)
            {
                const float* px = pass == 0 ? scrapX : objX;
                const float* pz = pass == 0 ? scrapZ : objZ;
                const int count = pass == 0 ? scrapN : objN;
                if (count <= 0)
                    continue;
                for (int t = 0; t < 8; ++t)
                {
                    const int idx = static_cast<int>(nextRand() % static_cast<uint32_t>(count));
                    const float dx = px[idx] - ux, dz = pz[idx] - uz;
                    if (dx * dx + dz * dz < 25.0f * 25.0f)
                        continue;
                    float planLen = 0.0f;
                    if (!ProbeCraftPlan(craft, px[idx], pz[idx], planLen))
                        continue;
                    outX = px[idx];
                    outZ = pz[idx];
                    return true;
                }
            }
            return false;
        }

        // 1.1.0.277: nearest hostile CRAFT (the intruder at the defensive line).
        // Same hostile test as PickSortieTarget; structures are ignored.
        void* PickNearestHostileCraft(void* self, float ux, float uy, float uz, size_t n, float& outDist)
        {
            outDist = 0.0f;
            if (g_FnIsAlly == nullptr)
                return nullptr;
            int ownTeam = 0;
            if (!ReadInt(reinterpret_cast<uintptr_t>(self) + kGameObjectActualTeamOffset, ownTeam))
                return nullptr;
            if (ownTeam == 0)
            {
                // anchor may be a probe position with no team: accept any team 1..15 except none
                ownTeam = -1;
            }
            void* best = nullptr;
            float bestSq = 0.0f;
            for (size_t i = 0; i < n; ++i)
            {
                void* const other = g_ObjectScratch[i];
                if (!other || other == self)
                    continue;
                int team = 0;
                if (!ReadInt(reinterpret_cast<uintptr_t>(other) + kGameObjectActualTeamOffset, team) || team < 1)
                    continue;
                if (ownTeam > 0)
                {
                    if (team == ownTeam)
                        continue;
                    bool ally = true;
                    __try
                    {
                        ally = g_FnIsAlly(self, other) != 0;
                    }
                    __except (EXCEPTION_EXECUTE_HANDLER)
                    {
                        continue;
                    }
                    if (ally)
                        continue;
                }
                const uintptr_t vtable = reinterpret_cast<uintptr_t>(ReadPtr(reinterpret_cast<uintptr_t>(other)));
                if (!vtable)
                    continue;
                RttiNameBuffer otherName;
                const bool building = VtableDerivesFrom(vtable, ".?AVBuilding@@");
                const bool craft = VtableDerivesFrom(vtable, ".?AVCraft@@");
                if (!craft || building)
                    continue;
                if (!Policy::IsHuntTarget(false, true, RttiName(other, otherName)))
                    continue;
                float ox = 0.0f, oy = 0.0f, oz = 0.0f;
                if (!SafeReadObjectPosition(other, ox, oy, oz))
                    continue;
                const float dx = ox - ux, dy = oy - uy, dz = oz - uz;
                const float dSq = dx * dx + dy * dy + dz * dz;
                if (best == nullptr || dSq < bestSq)
                {
                    best = other;
                    bestSq = dSq;
                }
            }
            if (best != nullptr)
                outDist = bestSq > 0.0f ? static_cast<float>(std::sqrt(static_cast<double>(bestSq))) : 0.0f;
            return best;
        }

        // Adds (or refreshes) a unit on the team's surplus roster.
        void SurplusRosterNote(RichUnitTrack& tr, uint32_t handle, uint32_t targetHandle, ULONGLONG now)
        {
            if (handle == 0)
                return;
            for (int i = 0; i < tr.surplusCount; ++i)
            {
                if (tr.surplus[i].handle == handle)
                {
                    tr.surplus[i].targetHandle = targetHandle;
                    tr.surplus[i].lastOrderMs = now;
                    return;
                }
            }
            if (tr.surplusCount < kRichSurplusMax)
                tr.surplus[tr.surplusCount++] = RichSurplusUnit{ handle, targetHandle, now };
        }

        // 1.1.0.264 (user 2026-12-28: "APC are not out hunting. and can you
        // give walkers the same option to hunt"): the stock HUNT command
        // (what 20) is only implemented by the Wingman craft process -
        // WingmanProcess::ChangesState turns CMD_HUNT into its hunt state
        // (1.5: 0x4701C2). APCProcess and the Walker/Unit process hand
        // CMD_HUNT to UnitProcess::ChangesState, which has no hunt branch:
        // it answers accepted with nextState = WAIT, so the unit sits at base
        // on a Hunt record (live 1.1.0.263: 5 APCs and 3 walkers on what=20
        // never left the Recycler while the wingmen hunted, and the keeper
        // logged 64 'hunt re-sent (stuck)'). Hunt is therefore given only to
        // wingman-label craft (avtank/avltnk/avrckt/avfigh: classLabel
        // "wingman" for all factions); every other surplus unit "hunts" by
        // an explicit ATTACK on the nearest hostile target (PickSortieTarget:
        // structure first, craft when none), or with nothing hostile known a
        // long GoTo leg out of the base so it roams and meets the enemy.
        bool HuntOrderSupported(void* u)
        {
            char label[24] = {};
            if (TryGetCraftClassLabel(u, label, sizeof(label)) && label[0] != '\0')
                return std::strcmp(label, "wingman") == 0;
            return false;
        }

        // Orders one surplus unit out (see HuntOrderSupported above).
        // 1.1.0.276: forcedTarget (a wave's shared target) is attacked directly
        // by every non-wingman unit; nullptr keeps the per-unit nearest pick.
        bool SendSurplusUnitOut(void* u, RichUnitTrack& tr, ULONGLONG now, size_t n, int* outAttack,
                                void* forcedTarget = nullptr)
        {
            // 1.1.0.279 (user 2026-12-28: "turrets should not be moving from
            // positions once deployed"): never order a craft that is deploying
            // (1), deployed (2) or packing (3) - a move/attack order packs a
            // deployed turret tank up and sends it chasing.
            int32_t deployGuard = 0;
            if (ReadInt(reinterpret_cast<uintptr_t>(u) + kCraftDeployState, deployGuard) && deployGuard != 0)
                return false;
            bool ok = false;
            uint32_t targetHandle = 0;
            if (HuntOrderSupported(u))
                ok = SafeSetCommand(u, Policy::kWhatHunt);
            if (!ok)
            {
                float ux = 0.0f, uy = 0.0f, uz = 0.0f;
                const bool havePos = SafeReadObjectPosition(u, ux, uy, uz);
                void* target = forcedTarget;
                float dist = 0.0f;
                // 1.1.0.284: a seeker's nearest hostile is used only when the
                // engine path plan reaches it; otherwise the next reachable one.
                if (target == nullptr && havePos)
                {
                    target = PickReachableSortieTarget(u, ux, uy, uz, n, dist);
                    if (target == nullptr)
                        target = PickSortieTarget(u, ux, uy, uz, n, dist);
                }
                if (target != nullptr)
                {
                    ok = SafeSetCommandObj(u, Policy::kCmdAttack, target);
                    if (ok)
                    {
                        targetHandle = SafeGetHandle(target);
                        if (outAttack != nullptr)
                            ++*outAttack;
                    }
                }
                else if (havePos && EnsureSetCommandWhereBound())
                {
                    // 1.1.0.284: no hostile target - roam like a tank's hunt spot
                    // pick: a random scrap pile / object position the engine can
                    // actually plan a path to (was: a fixed 420 m golden-angle
                    // Go-To that ended against a wall or the map edge).
                    float rx = 0.0f, rz = 0.0f;
                    if (PickRoamSpot(u, ux, uz, n, rx, rz))
                    {
                        const float pt[3] = { rx, uy, rz };
                        ok = SafeSetCommandWhere(u, kCmdGoToPosition, pt, 1u);
                    }
                }
                else if (havePos)
                {
                    ok = SafeSetCommand(u, Policy::kWhatHunt);
                }
            }
            if (ok)
                SurplusRosterNote(tr, SafeGetHandle(u), targetHandle, now);
            return ok;
        }

        // 1.1.0.279 (user 2026-12-28: "turrets should not be moving from
        // positions once deployed"): a turret tank that has DEPLOYED keeps the
        // spot it deployed on as its post; whatever packs it up is undone: the
        // pin pass sends it back and redeploys it there. Live 1.1.0.278: 16 of
        // 17 svturr sat in a 1<->3 deploy loop and the fleet drove around
        // instead of holding the ring.
        struct TurretAnchor
        {
            uint32_t handle;
            float x;
            float z;
            ULONGLONG lastOrderMs;
        };
        constexpr int kMaxTurretAnchors = 48;
        TurretAnchor g_TurretAnchors[16][kMaxTurretAnchors] = {};
        int g_TurretAnchorCount[16] = {};

        TurretAnchor* FindTurretAnchor(int team, uint32_t handle)
        {
            if (team < 0 || team >= 16 || handle == 0)
                return nullptr;
            for (int i = 0; i < g_TurretAnchorCount[team]; ++i)
                if (g_TurretAnchors[team][i].handle == handle)
                    return &g_TurretAnchors[team][i];
            return nullptr;
        }

        void SetTurretAnchor(int team, uint32_t handle, float x, float z, ULONGLONG now)
        {
            if (team < 0 || team >= 16 || handle == 0)
                return;
            TurretAnchor* a = FindTurretAnchor(team, handle);
            if (a == nullptr)
            {
                if (g_TurretAnchorCount[team] >= kMaxTurretAnchors)
                    return;
                a = &g_TurretAnchors[team][g_TurretAnchorCount[team]++];
                a->handle = handle;
            }
            a->x = x;
            a->z = z;
            a->lastOrderMs = now;
        }

        bool ReadCurrentDest(void* obj, int& what, float& x, float& z);

        // Re-orders the roster's units that aiCore's role pass sent back to
        // DEFEND the Recycler (or left idle): runs on every 250 ms scan pass.
        void ReclaimSurplus(int team, RichUnitTrack& tr, ULONGLONG now, size_t n)
        {
            if (tr.surplusCount == 0)
                return;
            // 1.1.0.282 (live 2026-12-30, skirmish with First AI team = 1 = the
            // player's own team): with no hostile target in the world (an AI
            // allied to every other team) this pass kept overriding aiCore's
            // DEFEND orders every ~2 s (232 'surplus re-ordered' lines in 24 min,
            // units on targetless wingman hunts). aiCore's DEFEND is right there:
            // hold the line instead.
            if (!tr.hasHostileTarget)
                return;
            int reordered = 0;
            for (int s = tr.surplusCount - 1; s >= 0; --s)
            {
                RichSurplusUnit& e = tr.surplus[s];
                void* const u = SafeGetObj(e.handle);
                if (!u)
                {
                    tr.surplus[s] = tr.surplus[tr.surplusCount - 1];
                    --tr.surplusCount;
                    continue;
                }
                int unitTeam = 0;
                if (ReadInt(reinterpret_cast<uintptr_t>(u) + kGameObjectActualTeamOffset, unitTeam) &&
                    unitTeam != team)
                    continue;
                int32_t deployState = 0;
                if (ReadInt(reinterpret_cast<uintptr_t>(u) + kCraftDeployState, deployState) &&
                    deployState != 0)
                {
                    if (deployState == kDeployed)
                    {
                        // deployed since: static defense now, off the roster
                        tr.surplus[s] = tr.surplus[tr.surplusCount - 1];
                        --tr.surplusCount;
                    }
                    continue; // 1.1.0.279: deploying / packing: leave it alone
                }
                int what = 0;
                int who = 0;
                if (!ReadInt(reinterpret_cast<uintptr_t>(u) + kCurCmdWhatOffset, what) ||
                    !ReadInt(reinterpret_cast<uintptr_t>(u) + kCurCmdWhoOffset, who))
                    continue;
                if (what == Policy::kCmdAttack && e.targetHandle != 0 &&
                    static_cast<uint32_t>(who) == e.targetHandle)
                    continue; // still on the ATTACK we gave it
                if (what == Policy::kWhatHunt && e.targetHandle == 0)
                    continue; // still hunting (no hostile target existed)
                if (what != RtsPlacement::kCmdDefend && !Policy::IsIdleWhat(what))
                    continue; // engaged / moving / servicing: leave it
                if (now - e.lastOrderMs < kRichReclaimMs)
                    continue;
                if (SendSurplusUnitOut(u, tr, now, n, nullptr))
                    ++reordered;
            }
            if (reordered > 0 && InterlockedDecrement(&g_RichUnitLogBudget) >= 0)
                Log(L"[RTS] ai unit team %d: %d surplus re-ordered (aiCore DEFEND/idle; roster %d)\n", team,
                    reordered, tr.surplusCount);
        }

        // 1.1.0.284 (user: "apc's are just hitting a wall. can you make their
        // hunt behavior like the other offensive units for example tanks"): the
        // stock Hunt re-picks its spot every time the wingman arrives or gets
        // stuck; a non-wingman roamer (APC / walker, no Hunt state) never did.
        // Its roster entries with targetHandle == 0 (no hostile target: a roam
        // Go-To) now get a new hunt spot when the unit sits idle, reaches the
        // spot, or has not moved for kRoamStallMs.
        constexpr ULONGLONG kRoamReMs = 2500;
        constexpr ULONGLONG kRoamStallMs = 8000;
        void ReclaimRoam(int team, RichUnitTrack& tr, ULONGLONG now, size_t n)
        {
            if (!tr.hasHostileTarget || tr.surplusCount == 0)
                return;
            int retasked = 0;
            for (int s = 0; s < tr.surplusCount; ++s)
            {
                RichSurplusUnit& e = tr.surplus[s];
                if (e.targetHandle != 0)
                    continue; // attack / hunt entries are handled elsewhere
                void* const u = SafeGetObj(e.handle);
                if (!u)
                    continue;
                int32_t deployState = 0;
                if (ReadInt(reinterpret_cast<uintptr_t>(u) + kCraftDeployState, deployState) && deployState != 0)
                    continue;
                int what = 0;
                if (!ReadInt(reinterpret_cast<uintptr_t>(u) + kCurCmdWhatOffset, what))
                    continue;
                if (what == Policy::kCmdAttack || what == Policy::kWhatHunt)
                    continue; // engaged / hunting: leave it
                bool needSpot = false;
                if (Policy::IsIdleWhat(what) || what == RtsPlacement::kCmdDefend)
                {
                    needSpot = true; // arrived (Go-To record cleared) or recalled
                }
                else if (what == kCmdGoToPosition)
                {
                    float px = 0.0f, py = 0.0f, pz = 0.0f;
                    if (!SafeReadObjectPosition(u, px, py, pz))
                        continue;
                    int dwhat = 0;
                    float dx = 0.0f, dz = 0.0f;
                    const bool hasDest = ReadCurrentDest(u, dwhat, dx, dz);
                    const UnitTrack& tk = UnitTrackFor(e.handle);
                    const bool arrived = hasDest && dwhat == kCmdGoToPosition &&
                                         (dx - px) * (dx - px) + (dz - pz) * (dz - pz) <= 15.0f * 15.0f;
                    const bool stalled = tk.lastMoveMs != 0 && now >= tk.lastMoveMs + kRoamStallMs;
                    if (arrived || stalled)
                        needSpot = true;
                }
                if (!needSpot)
                    continue;
                if (now - e.lastOrderMs < kRoamReMs)
                    continue;
                int dummyAttack = 0;
                if (SendSurplusUnitOut(u, tr, now, n, &dummyAttack, nullptr))
                    ++retasked;
            }
            if (retasked > 0 && InterlockedDecrement(&g_RichUnitLogBudget) >= 0)
                Log(L"[RTS] ai unit team %d: %d roaming units given a new hunt spot (roster %d)\n", team, retasked,
                    tr.surplusCount);
        }

        void ScanAiRichUnits(size_t n, void* user, ULONGLONG now)
        {
            if (!g_RichUnitsOffRead)
            {
                g_RichUnitsOffRead = true;
                g_RichUnitsOff = GetEnvironmentVariableA("OPENSHIM_DISABLE_AI_RICH_UNITS", nullptr, 0) != 0;
                if (g_RichUnitsOff)
                    Log(L"[RTS] ai unit: disabled by OPENSHIM_DISABLE_AI_RICH_UNITS\n");
            }
            if (g_RichUnitsOff || !BindAiExpandOnce())
                return;
            if (now < g_RichUnitLogWindowMs || now - g_RichUnitLogWindowMs >= 60000)
            {
                g_RichUnitLogWindowMs = now;
                InterlockedExchange(&g_RichUnitLogBudget, 96);
            }
            typedef void* (__cdecl* FnFindClassByName)(const char*);
            FnFindClassByName findClass = reinterpret_cast<FnFindClassByName>(g_FnGameObjectClassFindByName);
            for (int team = 2; team < 16; ++team)
            {
                // 1.1.0.278: Dynamic (Units) teams get the helpers too (forces,
                // defences, defence priority, line defence, then wave attack).
                if (!Hooks::SkirmishTeamUsesAiHelpers(team))
                    continue;
                int scrap = 0, scrapMax = 0;
                if (!ReadExpandTeamScrap(team, scrap, scrapMax))
                    continue;
                // 1.1.0.206 (user 2026-12-26): "anything that can hunt should be
                // hunting, everything else should be deployed and spread out" -
                // production stays rich-gated, the sortie and the spread run for
                // every aiCore team regardless of scrap.
                const bool rich = scrapMax > 0 &&
                                  static_cast<long long>(scrap) * 100 >= static_cast<long long>(scrapMax) * 60;
                // 1.1.0.207 (user): "anything after 10 can be sent hunting and it
                // should be producing" - factory production runs from 40% of the
                // cap down (and never below 20 scrap) instead of only while rich.
                // 1.1.0.280 (user 2026-12-28: "ramp up production"): produce from
                // a quarter of the cap (was 40%) / 12 scrap (was 20).
                const bool canProduce =
                    (scrapMax > 0 && static_cast<long long>(scrap) * 100 >= static_cast<long long>(scrapMax) * 25) ||
                    scrap >= 4; // 1.1.0.299: was 12 - spend down to a light tank again (AI hoarded a 12-20 scrap buffer)
                RichUnitTrack& tr = g_RichUnitTrack[team];

                void* factories[kRichMaxFactories] = {};
                int factoryCount = 0;
                int armoryCount = 0;
                void* recycler = nullptr;
                void* residentProducers[16] = {};
                int residentProducerCount = 0;
                int residentFactoryCount = 0;
                int residentArmoryCount = 0;
                AiPlacementPolicy::Point geyserPts[64];
                uint32_t geyserHandles[64] = {};
                void* geyserObjs[64] = {};
                int geyserCount = 0;
                AiPlacementPolicy::Point allBlocks[192];
                int allBlockCount = 0;
                void* units[kRichMaxUnits] = {};
                int unitCount = 0;
                // 1.1.0.317: own scavengers (rebuild target + guard response).
                void* scavs[16] = {};
                int scavCount = 0;
                void* deployers[64] = {};
                int deployerCount = 0;
                // 1.1.0.279: every own turret craft (any order/state) + own deployed producers.
                void* turretsNow[64] = {};
                int turretNowCount = 0;
                struct OutpostPt { float x; float y; float z; };
                OutpostPt mufslfPts[16] = {};
                int mufslfCount = 0;
                float bx = 0.0f, by = 0.0f, bz = 0.0f;
                int bcount = 0;
                char prefix = 0;
                // 1.1.0.316 (user: "compare the units ... the AI should have
                // something similar. but dynamic should have double. and advanced
                // should have whatever it has but more"): the human player's own
                // army is the unit recipe. Count the player's units and this
                // team's own units by stem (the kRichUnitStems suffixes); the
                // factory picker below aims at 2 x the player's count per type:
                // Dynamic (units) stops at the double, Advanced (full) reaches
                // it first and then keeps its mixed rotation going.
                int ownStem[kRichUnitStemCount] = {};
                int playerStem[kRichUnitStemCount] = {};
                int stemCanon[kRichUnitStemCount];
                for (int s = 0; s < kRichUnitStemCount; ++s)
                {
                    stemCanon[s] = s;
                    for (int q = 0; q < s; ++q)
                        if (std::strcmp(kRichUnitStems[q], kRichUnitStems[s]) == 0)
                        {
                            stemCanon[s] = q;
                            break;
                        }
                }
                const auto StemIndexOf = [&stemCanon](const char* name) -> int {
                    for (int s = 0; s < kRichUnitStemCount; ++s)
                    {
                        if (stemCanon[s] != s)
                            continue;
                        if (std::strstr(name, kRichUnitStems[s]) != nullptr)
                            return s;
                    }
                    return -1;
                };
                int playerTeamId = -1;
                {
                    void* const playerObj = UserObject();
                    if (playerObj != nullptr)
                        ReadInt(reinterpret_cast<uintptr_t>(playerObj) + kGameObjectActualTeamOffset, playerTeamId);
                }
                for (size_t i = 0; i < n; ++i)
                {
                    void* const obj = g_ObjectScratch[i];
                    if (!obj)
                        continue;
                    char odf[24] = {};
                    if (!TryGetCraftOdfName(obj, odf, sizeof(odf)) || odf[0] == '\0')
                        continue;
                    char label[24] = {};
                    const bool labelled = TryGetCraftClassLabel(obj, label, sizeof(label)) && label[0] != '\0';
                    {
                        const int stemIdx = StemIndexOf(odf);
                        if (stemIdx >= 0)
                        {
                            int stemTeam = -1;
                            if (ReadInt(reinterpret_cast<uintptr_t>(obj) + kGameObjectActualTeamOffset, stemTeam))
                            {
                                if (stemTeam == team)
                                    ++ownStem[stemIdx];
                                else if (playerTeamId >= 0 && stemTeam == playerTeamId)
                                    ++playerStem[stemIdx];
                            }
                        }
                    }
                    // 1.1.0.255: geysers and standing structures of EVERY team -
                    // the Recycler's free-geyser gate and a geyser's occupancy.
                    if (labelled && std::strcmp(label, "geyser") == 0)
                    {
                        float gx = 0.0f, gy = 0.0f, gz = 0.0f;
                        if (geyserCount < 64 && SafeReadObjectPosition(obj, gx, gy, gz))
                        {
                            geyserPts[geyserCount] = AiPlacementPolicy::Point{ gx, gz };
                            geyserObjs[geyserCount] = obj;
                            geyserHandles[geyserCount] = SafeGetHandle(obj);
                            ++geyserCount;
                        }
                        continue;
                    }
                    if (labelled && ExpandIsBuildingLabel(label) && allBlockCount < 192)
                    {
                        // 1.1.0.256: only STANDING structures block a geyser - a
                        // factory/armory/recycler craft counts only while deployed
                        // (state 2). Live 1.1.0.255: undeployed craft were blocks
                        // too, so the free-geyser pick flipped between two
                        // geysers as the craft moved and factories hopped from
                        // geyser to geyser without deploying.
                        bool isBlock = true;
                        if (std::strcmp(label, "factory") == 0 || std::strcmp(label, "armory") == 0 ||
                            std::strcmp(label, "recycler") == 0)
                        {
                            int32_t labelState = 0;
                            isBlock = ReadInt(reinterpret_cast<uintptr_t>(obj) + kCraftDeployState, labelState) &&
                                      labelState == kDeployed;
                        }
                        float ox = 0.0f, oy = 0.0f, oz = 0.0f;
                        if (isBlock && SafeReadObjectPosition(obj, ox, oy, oz))
                            allBlocks[allBlockCount++] = AiPlacementPolicy::Point{ ox, oz };
                    }
                    int objTeam = 0;
                    if (!ReadInt(reinterpret_cast<uintptr_t>(obj) + kGameObjectActualTeamOffset, objTeam) ||
                        objTeam != team)
                        continue;
                    if (prefix == 0 && (odf[0] == 'a' || odf[0] == 's' || odf[0] == 'c' || odf[0] == 'b'))
                        prefix = odf[0];
                    int32_t objDeployState = 0;
                    const bool objDeployed =
                        ReadInt(reinterpret_cast<uintptr_t>(obj) + kCraftDeployState, objDeployState) &&
                        objDeployState == kDeployed;
                    if (std::strstr(odf, "recy") != nullptr)
                    {
                        if (objDeployed && recycler == nullptr)
                            recycler = obj;
                    }
                    else if (std::strstr(odf, "muf") != nullptr || std::strstr(odf, "slf") != nullptr)
                    {
                        // 1.1.0.255: a deployed Factory/Armory is a building; an
                        // undeployed one is the craft the Recycler just built
                        // (or one that packed up) - it must go onto a geyser.
                        if (objDeployed)
                        {
                            if (mufslfCount < 16)
                            {
                                float fx = 0.0f, fy = 0.0f, fz = 0.0f;
                                if (SafeReadObjectPosition(obj, fx, fy, fz))
                                    mufslfPts[mufslfCount++] = OutpostPt{ fx, fy, fz };
                            }
                            if (std::strstr(odf, "muf") != nullptr)
                            {
                                if (factoryCount < kRichMaxFactories)
                                    factories[factoryCount++] = obj;
                            }
                            else
                            {
                                ++armoryCount;
                            }
                        }
                        else if (residentProducerCount < 16)
                        {
                            residentProducers[residentProducerCount++] = obj;
                            if (std::strstr(odf, "muf") != nullptr)
                                ++residentFactoryCount;
                            else
                                ++residentArmoryCount;
                        }
                    }
                    if (AiCommander::ClassifyName(odf) == AiCommander::Role::Building)
                    {
                        float px = 0.0f, py = 0.0f, pz = 0.0f;
                        if (SafeReadObjectPosition(obj, px, py, pz))
                        {
                            bx += px;
                            by += py;
                            bz += pz;
                            ++bcount;
                        }
                        continue;
                    }
                    const AiCommander::Role role = AiCommander::ClassifyName(odf);
                    const bool howitzer = std::strstr(odf, "artl") != nullptr;
                    // 1.1.0.317: own scavengers (rebuild target + guard response).
                    if (role == AiCommander::Role::Scavenger && !howitzer)
                    {
                        if (scavCount < 16)
                            scavs[scavCount++] = obj;
                        continue;
                    }
                    if (role != AiCommander::Role::Army && role != AiCommander::Role::Turret && !howitzer)
                        continue;
                    // 1.1.0.279: track every own turret tank whatever its order / state.
                    if (role == AiCommander::Role::Turret && !howitzer && turretNowCount < 64)
                        turretsNow[turretNowCount++] = obj;
                    int curWhat = 0, pendWhat = 0;
                    if (!ReadInt(reinterpret_cast<uintptr_t>(obj) + RtsPlacement::kCurrentRecordOffset +
                                     RtsPlacement::kRecordWhatOffset,
                                 curWhat) ||
                        !ReadInt(reinterpret_cast<uintptr_t>(obj) + RtsPlacement::kPendingRecordOffset +
                                     RtsPlacement::kRecordWhatOffset,
                                 pendWhat))
                        continue;
                    // 1.1.0.208: a unit standing on Defend (15) at the base is
                    // part of the keep-10 reserve; beyond that it can be sent
                    // out like an idle one (live 1.1.0.207 old save: 17
                    // contacts held the whole army on non-idle orders and no
                    // sortie ever fired).
                    if (!Policy::IsIdle(curWhat, pendWhat) && curWhat != Policy::kCmdDefend)
                        continue; // busy: fighting, moving, servicing
                    const bool deployed = objDeployed;
                    if (role == AiCommander::Role::Turret || howitzer)
                    {
                        // Static-defense units: deployed and spread out (never hunt).
                        // 1.1.0.280: the shim places every team's turret tanks again -
                        // the Lua Deploy() repeat-call guard (turret_deploy_guard.cpp)
                        // makes CR's aiCore TurretManager Deploy toggles harmless, so
                        // there is no second owner fighting the shim's DEPLOY any more
                        // (1.1.0.279 had stepped out of the fight instead).
                        if (!deployed && deployerCount < 64)
                            deployers[deployerCount++] = obj;
                        continue;
                    }
                    if (deployed || unitCount >= kRichMaxUnits)
                        continue; // deployed turret-tanks are static defense
                    units[unitCount++] = obj;
                }
                // 1.1.0.255: free geysers - no standing structure within 16 m.
                int freeGeyserIdx[64];
                int freeGeyserCount = 0;
                for (int g = 0; g < geyserCount; ++g)
                {
                    bool occupied = false;
                    for (int b = 0; b < allBlockCount && !occupied; ++b)
                    {
                        const float dx = allBlocks[b].x - geyserPts[g].x;
                        const float dz = allBlocks[b].z - geyserPts[g].z;
                        if (dx * dx + dz * dz < 16.0f * 16.0f)
                            occupied = true;
                    }
                    if (!occupied && freeGeyserCount < 64)
                        freeGeyserIdx[freeGeyserCount++] = g;
                }

                // 1.1.0.279: outposts = own deployed factories / armories farther
                // than kOutpostMinDist from the Recycler.
                OutpostPt outposts[16];
                int outpostCount = 0;
                if (recycler != nullptr)
                {
                    float rx0 = 0.0f, ry0 = 0.0f, rz0 = 0.0f;
                    if (SafeReadObjectPosition(recycler, rx0, ry0, rz0))
                        for (int q = 0; q < mufslfCount && outpostCount < 16; ++q)
                        {
                            const float dx = mufslfPts[q].x - rx0, dz = mufslfPts[q].z - rz0;
                            if (dx * dx + dz * dz > kOutpostMinDist * kOutpostMinDist)
                                outposts[outpostCount++] = mufslfPts[q];
                        }
                }

                // ---- 1.1.0.279: deployed turrets stay where they deployed --------
                // (user 2026-12-28: "turrets should not be moving from positions
                // once deployed") A turret seen deployed (state 2) keeps an
                // anchor at that spot; if anything packs it (state 3 -> 0) the
                // pin sends it straight back and redeploys it there.
                if (turretNowCount > 0)
                {
                    for (int i = 0; i < g_TurretAnchorCount[team];)
                    {
                        if (SafeGetObj(g_TurretAnchors[team][i].handle) == nullptr)
                        {
                            g_TurretAnchors[team][i] = g_TurretAnchors[team][g_TurretAnchorCount[team] - 1];
                            --g_TurretAnchorCount[team];
                        }
                        else
                        {
                            ++i;
                        }
                    }
                    for (int t = 0; t < turretNowCount; ++t)
                    {
                        void* const u = turretsNow[t];
                        const uint32_t h = SafeGetHandle(u);
                        if (h == 0)
                            continue;
                        int32_t ds = 0;
                        if (!ReadInt(reinterpret_cast<uintptr_t>(u) + kCraftDeployState, ds))
                            continue;
                        float px = 0.0f, py = 0.0f, pz = 0.0f;
                        if (!SafeReadObjectPosition(u, px, py, pz))
                            continue;
                        TurretAnchor* a = FindTurretAnchor(team, h);
                        if (ds == kDeployed)
                        {
                            if (a == nullptr)
                                SetTurretAnchor(team, h, px, pz, now);
                            continue; // deployed: hands off
                        }
                        if (a == nullptr)
                            continue; // never deployed: the spread pass places it
                        if (ds != 0)
                            continue; // deploying (1) / packing (3): let it settle
                        if (now - a->lastOrderMs < kTurretPinOrderMs)
                            continue;
                        const float dx = px - a->x, dz = pz - a->z;
                        const float d2 = dx * dx + dz * dz;
                        if (d2 > kTurretPinRadius * kTurretPinRadius)
                        {
                            if (EnsureSetCommandWhereBound())
                            {
                                const float pt[3] = { a->x, py, a->z };
                                if (SafeSetCommandWhere(u, kCmdGoToPosition, pt, 1u))
                                {
                                    a->lastOrderMs = now;
                                    if (InterlockedDecrement(&g_RichUnitLogBudget) >= 0)
                                        Log(L"[RTS] ai unit team %d: turret 0x%08X packed up -> sent back to its post (%.0f m away)\n",
                                            team, h, static_cast<double>(std::sqrt(d2)));
                                }
                            }
                        }
                        else if (SafeSetCommand(u, 29))
                        {
                            a->lastOrderMs = now;
                            if (InterlockedDecrement(&g_RichUnitLogBudget) >= 0)
                                Log(L"[RTS] ai unit team %d: turret 0x%08X redeploy at its post\n", team, h);
                        }
                    }
                }

                // ---- production: up to kRichProduceBatch idle factories a pass -----
                // 1.1.0.280 (user 2026-12-28: "ramp up production"): 1 factory
                // every 6 s was the bottleneck (live 1.201: 400/400 scrap pinned,
                // one factory building ~1.6 units/min). Now every pass (2 s)
                // each idle factory up to the batch gets an order, cursor rotating.
                if (canProduce && factoryCount > 0 && bcount > 0 && prefix != 0 &&
                    (tr.lastOrderMs == 0 || now - tr.lastOrderMs >= kRichUnitOrderMs) &&
                    (tr.lastFailMs == 0 || now - tr.lastFailMs >= kRichUnitFailMs))
                {
                    void* issuedHere[kRichProduceBatch] = {};
                    int issuedHereCount = 0;
                    for (int batch = 0; batch < kRichProduceBatch; ++batch)
                    {
                        void* idleFactory = nullptr;
                        int idleFactoryIdx = -1;
                        // 1.1.0.272: start the idle scan at the rotating cursor
                        // so every idle factory gets its turn.
                        const int start = factoryCount > 0 ? (tr.nextFactoryPick % factoryCount) : 0;
                        for (int k = 0; k < factoryCount && idleFactory == nullptr; ++k)
                        {
                            const int f = (start + k) % factoryCount;
                            bool already = false;
                            for (int j = 0; j < issuedHereCount && !already; ++j)
                                if (issuedHere[j] == factories[f])
                                    already = true;
                            if (already)
                                continue;
                            int cw = 0, pw = 0;
                            if (RichFactoryIdle(factories[f], cw, pw))
                            {
                                idleFactory = factories[f];
                                idleFactoryIdx = f;
                            }
                        }
                        if (idleFactory == nullptr)
                            break;
                        // 1.1.0.316 (see the recipe note above the census):
                        // pass 0 = a stem still under its 2 x player target
                        // (canonical index - the list repeats some stems); only
                        // an Advanced (full) team falls through to the old mixed
                        // rotation (pass 1) once every target is met - Dynamic
                        // (units) stops at the double.
                        const bool advancedTeam = Hooks::SkirmishTeamUsesAiCore(team);
                        void* cls = nullptr;
                        char odf[16] = {};
                        for (int pass = 0; pass < 2 && cls == nullptr; ++pass)
                        {
                            if (pass == 1 && !advancedTeam)
                                break;
                            for (int k = 0; k < kRichUnitStemCount && cls == nullptr; ++k)
                            {
                                const int idx = (tr.nextPick + k) % kRichUnitStemCount;
                                const int canon = stemCanon[idx];
                                char cand[16] = {};
                                cand[0] = prefix;
                                strncpy_s(cand + 1, sizeof(cand) - 1, kRichUnitStems[idx], _TRUNCATE);
                                void* candCls = nullptr;
                                __try
                                {
                                    candCls = findClass(cand);
                                }
                                __except (EXCEPTION_EXECUTE_HANDLER)
                                {
                                    candCls = nullptr;
                                }
                                if (candCls == nullptr)
                                    continue;
                                const int wantCount = playerStem[canon] * 2;
                                const bool take = (pass == 0) ? (ownStem[canon] < wantCount) : true;
                                if (!take)
                                    continue;
                                cls = candCls;
                                strncpy_s(odf, sizeof(odf), cand, _TRUNCATE);
                                tr.nextPick = (idx + 1) % kRichUnitStemCount;
                            }
                        }
                        if (cls == nullptr || g_BzrFn_ProducerSetActiveMode == nullptr)
                            break;
                        bool ok = false;
                        __try
                        {
                            ok = g_BzrFn_ProducerSetActiveMode(idleFactory, static_cast<int>(
                                                                                    reinterpret_cast<uintptr_t>(cls)));
                        }
                        __except (EXCEPTION_EXECUTE_HANDLER)
                        {
                            ok = false;
                        }
                        tr.lastOrderMs = now;
                        if (!ok)
                        {
                            tr.lastFailMs = now;
                            break;
                        }
                        issuedHere[issuedHereCount++] = idleFactory;
                        if (idleFactoryIdx >= 0 && factoryCount > 0)
                            tr.nextFactoryPick = (idleFactoryIdx + 1) % factoryCount;
                        if (InterlockedDecrement(&g_RichUnitLogBudget) >= 0)
                            Log(L"[RTS] ai unit team %d: factory 0x%08X build %hs class=0x%08X ok=%d scrap %d/%d (rich)\n",
                                team, SafeGetHandle(idleFactory), odf,
                                static_cast<uint32_t>(reinterpret_cast<uintptr_t>(cls)), ok ? 1 : 0, scrap,
                                scrapMax);
                    }
                }

                // ---- 1.1.0.317: scavengers first --------------------------------
                // (user: "have the AI build more scavengers i dont want it to starve
                // for scrap. apply it to both modes") The Recycler builds the
                // scavenger (avrecy.odf buildItem1 = avscav, scrapCost 4) while
                // the team holds fewer than kAiScavengerTarget; Dynamic and
                // Advanced both come through here.
                bool scavOrdered = false;
                if (canProduce && recycler != nullptr && prefix != 0 && scavCount < kAiScavengerTarget &&
                    (tr.lastScavOrderMs == 0 || now - tr.lastScavOrderMs >= kRichScavOrderMs) &&
                    (tr.lastRecyFailMs == 0 || now - tr.lastRecyFailMs >= kRichUnitFailMs) &&
                    g_BzrFn_ProducerSetActiveMode != nullptr)
                {
                    int rcw = 0, rpw = 0;
                    if (RichFactoryIdle(recycler, rcw, rpw))
                    {
                        char odf[16] = {};
                        odf[0] = prefix;
                        strcpy_s(odf + 1, sizeof(odf) - 1, "vscav");
                        void* cls = nullptr;
                        __try
                        {
                            cls = findClass(odf);
                        }
                        __except (EXCEPTION_EXECUTE_HANDLER)
                        {
                            cls = nullptr;
                        }
                        if (cls != nullptr)
                        {
                            bool ok = false;
                            __try
                            {
                                ok = g_BzrFn_ProducerSetActiveMode(
                                    recycler, static_cast<int>(reinterpret_cast<uintptr_t>(cls)));
                            }
                            __except (EXCEPTION_EXECUTE_HANDLER)
                            {
                                ok = false;
                            }
                            tr.lastScavOrderMs = now;
                            if (!ok)
                                tr.lastRecyFailMs = now;
                            scavOrdered = ok;
                            if (InterlockedDecrement(&g_RichUnitLogBudget) >= 0)
                                Log(L"[RTS] ai unit team %d: recycler 0x%08X build %hs class=0x%08X ok=%d "
                                    L"(scav %d/%d) scrap %d/%d\n",
                                    team, SafeGetHandle(recycler), odf,
                                    static_cast<uint32_t>(reinterpret_cast<uintptr_t>(cls)), ok ? 1 : 0,
                                    scavCount, kAiScavengerTarget, scrap, scrapMax);
                        }
                    }
                }

                // ---- recycler expansion: Factory / Armory (1.1.0.255) -------------
                // User 2026-12-27: "those come from the recycler ... any factory
                // and armory should be going to a geyser if available". avrecy.odf
                // [ProducerClass] buildItem6 = avmuf, buildItem7 = avslf: the
                // deployed, idle Recycler gets the stock build pick
                // (Producer::SetActiveMode with the building class, the call the
                // build menu makes) while a free geyser exists - both buildings
                // deploy on one (avmuf.odf blockedGeyserMsg).
                if (canProduce && recycler != nullptr && prefix != 0 && !scavOrdered && freeGeyserCount > 0 &&
                    (tr.lastRecyOrderMs == 0 || now - tr.lastRecyOrderMs >= kRichRecyclerOrderMs) &&
                    (tr.lastRecyFailMs == 0 || now - tr.lastRecyFailMs >= kRichUnitFailMs))
                {
                    int rcw = 0, rpw = 0;
                    if (RichFactoryIdle(recycler, rcw, rpw))
                    {
                        // 1.1.0.256: the resident (un-deployed) craft count too -
                        // live 1.1.0.255 built 18 factories because only the
                        // deployed ones were counted.
                        // 1.1.0.257: bounded by what the map gives - one geyser
                        // per producer structure (Recycler included), plus the
                        // small caps above.
                        const int producerTotal =
                            factoryCount + residentFactoryCount + armoryCount + residentArmoryCount;
                        const bool geyserRoom =
                            geyserCount > 0 && freeGeyserCount > 0 && producerTotal + 1 < geyserCount;
                        const bool wantFactory =
                            geyserRoom && factoryCount + residentFactoryCount < kRichMaxFactories;
                        const bool wantArmory =
                            geyserRoom && !wantFactory && armoryCount + residentArmoryCount < kRichMaxArmories;
                        if (wantFactory || wantArmory)
                        {
                            const char* stems[2] = { wantFactory ? "vmuf" : "vslf", wantFactory ? "muf" : "slf" };
                            void* cls = nullptr;
                            char odf[16] = {};
                            for (int k = 0; k < 2 && cls == nullptr; ++k)
                            {
                                odf[0] = prefix;
                                strncpy_s(odf + 1, sizeof(odf) - 1, stems[k], _TRUNCATE);
                                __try
                                {
                                    cls = findClass(odf);
                                }
                                __except (EXCEPTION_EXECUTE_HANDLER)
                                {
                                    cls = nullptr;
                                }
                            }
                            if (cls != nullptr && g_BzrFn_ProducerSetActiveMode != nullptr)
                            {
                                bool ok = false;
                                __try
                                {
                                    ok = g_BzrFn_ProducerSetActiveMode(
                                        recycler, static_cast<int>(reinterpret_cast<uintptr_t>(cls)));
                                }
                                __except (EXCEPTION_EXECUTE_HANDLER)
                                {
                                    ok = false;
                                }
                                tr.lastRecyOrderMs = now;
                                if (!ok)
                                    tr.lastRecyFailMs = now;
                                if (InterlockedDecrement(&g_RichUnitLogBudget) >= 0)
                                    Log(L"[RTS] ai unit team %d: recycler 0x%08X build %hs class=0x%08X ok=%d "
                                        L"(fac %d arm %d geys %d free %d) scrap %d/%d\n",
                                        team, SafeGetHandle(recycler), odf,
                                        static_cast<uint32_t>(reinterpret_cast<uintptr_t>(cls)), ok ? 1 : 0,
                                        factoryCount, armoryCount, geyserCount, freeGeyserCount, scrap, scrapMax);
                            }
                        }
                    }
                }

                // ---- resident (un-deployed) Factory/Armory craft -> geyser --------
                // The Recycler-built building is a craft: GO_TO_GEYSER (16) with
                // the free geyser as target; with none free, DEPLOY (29) where
                // it stands. Commands 16/29/30/3/15 mean aiCore (or this step)
                // already moves/deploys it - left alone.
                if (residentProducerCount > 0 &&
                    (tr.lastProdDeployMs == 0 || now - tr.lastProdDeployMs >= kRichProcDeployMs))
                {
                    const auto movingOrDeploying = [](int w) {
                        return w == 16 || w == 29 || w == 30 || w == 3 || w == RtsPlacement::kCmdDefend;
                    };
                    // 1.1.0.256: a GO_TO_GEYSER (16) whose target geyser is not
                    // free any more (another structure took it) is re-targeted;
                    // otherwise a craft would drive at an occupied geyser forever.
                    const auto freeGeyserIndexOf = [&](int who) -> int {
                        if (who == 0)
                            return -1;
                        for (int f = 0; f < freeGeyserCount; ++f)
                        {
                            if (static_cast<uint32_t>(who) == geyserHandles[freeGeyserIdx[f]])
                                return f;
                        }
                        return -1;
                    };
                    const auto isFreeGeyserHandle = [&](int who) { return freeGeyserIndexOf(who) >= 0; };
                    // 1.1.0.265: live 1.1.0.264 (game start) the Recycler built
                    // three factories and an armory in 35 s and the producer
                    // step sent TWO factories to the same geyser (0xFFD00003)
                    // and then the armory to the same one as the third
                    // (0xFFC00004): occupancy only counts DEPLOYED structures,
                    // so a geyser someone is already driving at still looked
                    // free. A geyser claimed by a producer already on its way
                    // (GO_TO_GEYSER record) or ordered this pass is now skipped
                    // for the others.
                    bool geyserClaimed[64] = {};
                    // 1.1.0.267: live 1.1.0.266 two undeployed factories both
                    // held GO_TO_GEYSER 0xFF40000C - the claims of producers
                    // later in the array were not registered before an earlier
                    // producer picked its nearest free geyser. First pass: every
                    // GO_TO_GEYSER record present now claims its geyser.
                    for (int r = 0; r < residentProducerCount; ++r)
                    {
                        void* const claimedProd = residentProducers[r];
                        // 1.1.0.274: a producer that has ARRIVED at its geyser
                        // (record cleared, deploy about to start) still claims it -
                        // live 1.273 two svslf drove at 0xFFE00002 together: the
                        // first arrived, its GO record vanished, the free list
                        // showed the geyser free again and the second was sent in.
                        {
                            float qx = 0.0f, qy = 0.0f, qz = 0.0f;
                            if (SafeReadObjectPosition(claimedProd, qx, qy, qz))
                                for (int f = 0; f < freeGeyserCount; ++f)
                                {
                                    const int gq = freeGeyserIdx[f];
                                    const float gdx = geyserPts[gq].x - qx, gdz = geyserPts[gq].z - qz;
                                    if (gdx * gdx + gdz * gdz <= 28.0f * 28.0f)
                                        geyserClaimed[f] = true;
                                }
                        }
                        int claimWhat[2] = { 0, 0 };
                        if (!ReadInt(reinterpret_cast<uintptr_t>(claimedProd) + RtsPlacement::kCurrentRecordOffset +
                                         RtsPlacement::kRecordWhatOffset,
                                     claimWhat[0]) ||
                            !ReadInt(reinterpret_cast<uintptr_t>(claimedProd) + RtsPlacement::kPendingRecordOffset +
                                         RtsPlacement::kRecordWhatOffset,
                                     claimWhat[1]))
                            continue;
                        for (int k = 0; k < 2; ++k)
                        {
                            if (claimWhat[k] != 16)
                                continue;
                            int who = 0;
                            const uintptr_t rec = reinterpret_cast<uintptr_t>(claimedProd) +
                                                  (k == 0 ? RtsPlacement::kCurrentRecordOffset
                                                          : RtsPlacement::kPendingRecordOffset) +
                                                  RtsPlacement::kRecordWhoOffset;
                            ReadInt(rec, who);
                            const int gi = freeGeyserIndexOf(who);
                            if (gi >= 0)
                                geyserClaimed[gi] = true;
                        }
                    }
                    int ordered = 0;
                    for (int r = 0; r < residentProducerCount; ++r)
                    {
                        void* const prod = residentProducers[r];
                        int32_t prodDeploy = 0;
                        if (ReadInt(reinterpret_cast<uintptr_t>(prod) + kCraftDeployState, prodDeploy) &&
                            (prodDeploy == 1 || prodDeploy == 3))
                            continue; // deploying (1) / packing up (3): let it settle
                        int curWhat = 0, pendWhat = 0;
                        if (!ReadInt(reinterpret_cast<uintptr_t>(prod) + RtsPlacement::kCurrentRecordOffset +
                                         RtsPlacement::kRecordWhatOffset,
                                     curWhat) ||
                            !ReadInt(reinterpret_cast<uintptr_t>(prod) + RtsPlacement::kPendingRecordOffset +
                                         RtsPlacement::kRecordWhatOffset,
                                     pendWhat))
                            continue;
                        if (movingOrDeploying(curWhat) || movingOrDeploying(pendWhat))
                        {
                            int curWho = 0, pendWho = 0;
                            ReadInt(reinterpret_cast<uintptr_t>(prod) + RtsPlacement::kCurrentRecordOffset +
                                        RtsPlacement::kRecordWhoOffset,
                                    curWho);
                            ReadInt(reinterpret_cast<uintptr_t>(prod) + RtsPlacement::kPendingRecordOffset +
                                        RtsPlacement::kRecordWhoOffset,
                                    pendWho);
                            const int curGeysIdx = curWhat == 16 ? freeGeyserIndexOf(curWho) : -1;
                            const int pendGeysIdx = pendWhat == 16 ? freeGeyserIndexOf(pendWho) : -1;
                            if (curGeysIdx >= 0)
                                geyserClaimed[curGeysIdx] = true;
                            if (pendGeysIdx >= 0)
                                geyserClaimed[pendGeysIdx] = true;
                            const bool goStale = (curWhat == 16 && curGeysIdx < 0) || (pendWhat == 16 && pendGeysIdx < 0);
                            const bool otherMove = (curWhat != 16 && movingOrDeploying(curWhat)) ||
                                                   (pendWhat != 16 && movingOrDeploying(pendWhat));
                            if (!goStale || otherMove)
                                continue;
                        }
                        float px = 0.0f, py = 0.0f, pz = 0.0f;
                        if (!SafeReadObjectPosition(prod, px, py, pz))
                            continue;
                        // 1.1.0.274: an idle undeployed producer standing on a free
                        // geyser has arrived - DEPLOY it there instead of ordering
                        // another trip to the same spot.
                        {
                            int onF = -1;
                            for (int f = 0; f < freeGeyserCount; ++f)
                            {
                                const int gf = freeGeyserIdx[f];
                                const float gdx = geyserPts[gf].x - px, gdz = geyserPts[gf].z - pz;
                                if (gdx * gdx + gdz * gdz <= 28.0f * 28.0f)
                                {
                                    onF = f;
                                    break;
                                }
                            }
                            if (onF >= 0)
                            {
                                if (SafeSetCommand(prod, 29))
                                {
                                    geyserClaimed[onF] = true;
                                    ++ordered;
                                    if (InterlockedDecrement(&g_RichUnitLogBudget) >= 0)
                                    {
                                        char donOdf[24] = {};
                                        TryGetCraftOdfName(prod, donOdf, sizeof(donOdf));
                                        Log(L"[RTS] ai unit team %d: producer 0x%08X %hs stands on geyser 0x%08X -> DEPLOY\n",
                                            team, SafeGetHandle(prod), donOdf, geyserHandles[freeGeyserIdx[onF]]);
                                    }
                                }
                                continue;
                            }
                        }
                        int best = -1;
                        int bestF = -1;
                        float bestSq = 0.0f;
                        for (int f = 0; f < freeGeyserCount; ++f)
                        {
                            if (geyserClaimed[f])
                                continue; // another producer is already driving at it
                            const int g = freeGeyserIdx[f];
                            const float dx = geyserPts[g].x - px, dz = geyserPts[g].z - pz;
                            const float dSq = dx * dx + dz * dz;
                            if (bestF < 0 || dSq < bestSq)
                            {
                                best = g;
                                bestF = f;
                                bestSq = dSq;
                            }
                        }
                        if (bestF < 0 && freeGeyserCount > 0)
                            continue; // every free geyser is claimed by another producer on its way: wait
                        bool ok = false;
                        if (best >= 0)
                            ok = SafeSetCommandObj(prod, 16, geyserObjs[best]);
                        else
                            ok = SafeSetCommand(prod, 29);
                        if (!ok)
                            continue;
                        if (bestF >= 0)
                            geyserClaimed[bestF] = true;
                        ++ordered;
                        if (InterlockedDecrement(&g_RichUnitLogBudget) >= 0)
                        {
                            char podf[24] = {};
                            TryGetCraftOdfName(prod, podf, sizeof(podf));
                            if (best >= 0)
                                Log(L"[RTS] ai unit team %d: producer 0x%08X %hs -> GO_TO_GEYSER 0x%08X\n", team,
                                    SafeGetHandle(prod), podf, geyserHandles[best]);
                            else
                                Log(L"[RTS] ai unit team %d: producer 0x%08X %hs -> DEPLOY in place (no free geyser)\n",
                                    team, SafeGetHandle(prod), podf);
                        }
                    }
                    if (ordered > 0)
                        tr.lastProdDeployMs = now;
                }

                // ---- sortie: send the surplus idle combat units out ---------------
                // Also reactive (1.1.0.205): fresh enemy CRAFT in this team's
                // memory ledger = the enemy has units out; answer within 10 s
                // instead of waiting for the next 30 s beat.
                bool enemyOut = false;
                bool enemiesPresent = false; // 1.1.0.318: any fresh enemy contact for this team
                float nearestThreatSq = 1.0e30f;
                float nearestOutpostThreatSq = 1.0e30f;
                {
                    const unsigned long long memNow = static_cast<unsigned long long>(static_cast<DWORD>(now));
                    AiMemoryPolicy::Entry ents[AiMemoryPolicy::kMaxEntries];
                    const int memCount =
                        AiMemory::Snapshot(team, ents, AiMemoryPolicy::kMaxEntries, memNow, 60000ull);
                    const float tcx = bcount > 0 ? bx / static_cast<float>(bcount) : 0.0f;
                    const float tcz = bcount > 0 ? bz / static_cast<float>(bcount) : 0.0f;
                    enemiesPresent = memCount > 0; // 1.1.0.318: fresh contacts (60 s) -> deployables hold
                    for (int e = 0; e < memCount; ++e)
                    {
                        if (!ents[e].isStructure)
                            enemyOut = true;
                        const float tdx = ents[e].x - tcx, tdz = ents[e].z - tcz;
                        const float td2 = tdx * tdx + tdz * tdz;
                        if (td2 < nearestThreatSq)
                            nearestThreatSq = td2;
                        // 1.1.0.279: a contact at an outlying factory / armory.
                        for (int q = 0; q < outpostCount; ++q)
                        {
                            const float odx = ents[e].x - outposts[q].x, odz = ents[e].z - outposts[q].z;
                            const float od2 = odx * odx + odz * odz;
                            if (od2 < nearestOutpostThreatSq)
                                nearestOutpostThreatSq = od2;
                        }
                    }
                }
                // 1.1.0.276: wave attack - wait until kWaveMinUnits idle combat
                // units are gathered, then send them together at ONE target
                // (nearest hostile structure to the base, else the nearest
                // hostile craft). An enemy at the door (fresh contact within
                // kWaveHomeThreatRadius) sends whatever is ready at once.
                const bool homeThreat =
                    nearestThreatSq <= kWaveHomeThreatRadius * kWaveHomeThreatRadius;
                // 1.1.0.279: the same at an outpost (within kDefLineRadius).
                const bool outpostThreat =
                    nearestOutpostThreatSq <= kDefLineRadius * kDefLineRadius;
                // 1.1.0.282: does this team have ANY hostile building/craft left in
                // the world? PickSortieTarget walks the snapshot and skips same-team
                // and allied objects, so this is false exactly when the AI has no
                // enemy to fight (allied-only skirmish): the wave and the reclaim
                // pass stand down and aiCore's own DEFEND posture is left alone.
                tr.hasHostileTarget = false;
                if (unitCount > 0)
                {
                    float hostileDist = 0.0f;
                    tr.hasHostileTarget = PickSortieTarget(units[0], 0.0f, 0.0f, 0.0f, n, hostileDist) != nullptr;
                }
                const bool waveReady =
                    unitCount >= kWaveMinUnits || ((homeThreat || outpostThreat) && unitCount > 0);
                const ULONGLONG sinceSortie = tr.lastSortieMs == 0 ? ~0ull : now - tr.lastSortieMs;
                if (unitCount > 0 && bcount > 0 && waveReady &&
                    (sinceSortie >= kRichSortieMs || (enemyOut && sinceSortie >= kRichSortieReactiveMs)))
                {
                    const float cx = bx / static_cast<float>(bcount);
                    const float cz = bz / static_cast<float>(bcount);
                    float d2[kRichMaxUnits];
                    int order[kRichMaxUnits];
                    for (int u = 0; u < unitCount; ++u)
                    {
                        order[u] = u;
                        float px = 0.0f, py = 0.0f, pz = 0.0f;
                        if (SafeReadObjectPosition(units[u], px, py, pz))
                        {
                            const float dx = px - cx, dz = pz - cz;
                            d2[u] = dx * dx + dz * dz;
                        }
                        else
                        {
                            d2[u] = 1.0e30f;
                        }
                    }
                    // nearest first: insertion sort (unitCount is small)
                    for (int i = 1; i < unitCount; ++i)
                    {
                        const int key = order[i];
                        int j = i - 1;
                        while (j >= 0 && d2[order[j]] > d2[key])
                        {
                            order[j + 1] = order[j];
                            --j;
                        }
                        order[j + 1] = key;
                    }
                    (void)rich;
                    // 1.1.0.263 (user 2026-12-27: "units need to spread out more
                    // and stop defending the recycler and look for enemies with
                    // hunt. there are too many offensive units close to the
                    // recycler it should only be turrets and other defensive
                    // units"): NO offensive reserve any more - every idle
                    // combat unit is sent out to hunt; the base keeps only the
                    // defensive units (deployers spread on the ring below) and
                    // the deployed turrets/howitzers/gun towers.
                    // 1.1.0.318 (user: "offensive extra offensive units should
                    // defend scavengers"): the kScavGuardReserve nearest-base idle
                    // units stay behind as the scavenger guard pool (the guard
                    // pass below sends them at threats around the scavengers);
                    // the rest forms the wave.
                    const int reserve = unitCount > kScavGuardReserve ? kScavGuardReserve : 0;
                    // 1.1.0.276: one shared target for the whole wave - the
                    // nearest hostile structure to the base (craft when none).
                    void* waveTarget = nullptr;
                    float waveDist = 0.0f;
                    bool waveIntruder = false;
                    {
                        const float wcx = bx / static_cast<float>(bcount);
                        const float wcy = by / static_cast<float>(bcount);
                        const float wcz = bz / static_cast<float>(bcount);
                        // 1.1.0.277 (stage 3, defend the defensive line): a
                        // hostile craft inside kDefLineRadius of the base is the
                        // wave's target - the defenders answer the intruder
                        // instead of marching at some distant building.
                        float intrDist = 0.0f;
                        void* const intruder = PickNearestHostileCraft(units[0], wcx, wcy, wcz, n, intrDist);
                        if (intruder != nullptr && intrDist <= kDefLineRadius)
                        {
                            waveTarget = intruder;
                            waveDist = intrDist;
                            waveIntruder = true;
                        }
                        else
                        {
                            // 1.1.0.279: intruder at an outlying factory / armory.
                            for (int q = 0; q < outpostCount && !waveIntruder; ++q)
                            {
                                float od = 0.0f;
                                void* const oc = PickNearestHostileCraft(units[0], outposts[q].x, outposts[q].y,
                                                                         outposts[q].z, n, od);
                                if (oc != nullptr && od <= kDefLineRadius)
                                {
                                    waveTarget = oc;
                                    waveDist = od;
                                    waveIntruder = true;
                                }
                            }
                        }
                        if (!waveIntruder)
                        {
                            // 1.1.0.284: the wave marches only at a target the
                            // engine path plan reaches (a building behind a cliff
                            // used to soak the whole wave).
                            waveTarget = PickReachableSortieTarget(units[0], wcx, wcy, wcz, n, waveDist);
                            if (waveTarget == nullptr)
                                waveTarget = PickSortieTarget(units[0], wcx, wcy, wcz, n, waveDist);
                        }
                    }
                    // 1.1.0.282: no hostile target (allied-only skirmish) - do not
                    // send the wave on a targetless hunt: hold the line. Live
                    // 2026-12-30: 14 waves went out as "at target 0x00000000 ...
                    // wingman hunt" because PickSortieTarget found no enemy.
                    if (waveTarget == nullptr)
                    {
                        if (now - tr.lastNoTargetLogMs >= 30000)
                        {
                            tr.lastNoTargetLogMs = now;
                            if (InterlockedDecrement(&g_RichUnitLogBudget) >= 0)
                                Log(L"[RTS] ai unit team %d: wave held - no hostile target in the world (%d idle "
                                    L"combat units stay on the line)\n",
                                    team, unitCount);
                        }
                        goto waveDone;
                    }
                    {
                    const uint32_t waveHandle = waveTarget != nullptr ? SafeGetHandle(waveTarget) : 0u;
                    int sent = 0;
                    int sentAttack = 0;
                    for (int k = reserve; k < unitCount; ++k)
                    {
                        void* const u = units[order[k]];
                        if (SendSurplusUnitOut(u, tr, now, n, &sentAttack, waveTarget))
                            ++sent;
                    }
                    if (sent > 0 || unitCount == 0)
                        tr.lastSortieMs = now;
                    if (sent > 0 && InterlockedDecrement(&g_RichUnitLogBudget) >= 0)
                        Log(L"[RTS] ai unit team %d: wave sent %d of %d idle combat units at %hs 0x%08X (%.0f m from base, %d attack, wingman hunt, home threat %d, dist %.0f m) scrap %d/%d\n",
                            team, sent, unitCount, waveIntruder ? "intruder" : "target", waveHandle,
                            static_cast<double>(waveDist), sentAttack, homeThreat ? 1 : 0,
                            static_cast<double>(std::sqrt(nearestThreatSq)), scrap, scrapMax);
                    }
                waveDone:;
                }

                // ---- 1.1.0.317: the defenses keep the scavengers safe -------------
                // (user: "the defenses should keep the scavengers safe") A hostile
                // craft within kScavDefendRadius of an own scavenger is attacked
                // by the nearest idle combat units (up to 2, 6 s cooldown); the
                // deployed turrets and gun towers answer on their own range.
                if (scavCount > 0 && unitCount > 0 &&
                    (tr.lastScavDefendMs == 0 || now - tr.lastScavDefendMs >= kScavDefendCooldownMs))
                {
                    void* threat = nullptr;
                    float threatDist = 0.0f;
                    uint32_t scavH = 0;
                    for (int s = 0; s < scavCount && threat == nullptr; ++s)
                    {
                        float sx = 0.0f, sy = 0.0f, sz = 0.0f;
                        if (!SafeReadObjectPosition(scavs[s], sx, sy, sz))
                            continue;
                        float d = 0.0f;
                        void* const e = PickNearestHostileCraft(scavs[s], sx, sy, sz, n, d);
                        if (e != nullptr && d <= kScavDefendRadius)
                        {
                            threat = e;
                            threatDist = d;
                            scavH = SafeGetHandle(scavs[s]);
                        }
                    }
                    if (threat != nullptr)
                    {
                        float tx = 0.0f, ty = 0.0f, tz = 0.0f;
                        const bool haveThreatPos = SafeReadObjectPosition(threat, tx, ty, tz);
                        int best[2] = { -1, -1 };
                        float bestD2[2] = { 1.0e30f, 1.0e30f };
                        // 1.1.0.318 (user: "offensive extra offensive units should
                        // defend scavengers"): the guard pool is the reserve the
                        // wave skips - the kScavGuardReserve idle combat units
                        // nearest the base centroid (every idle unit when the
                        // army is that small).
                        int pool[kRichMaxUnits];
                        int poolCount = 0;
                        if (unitCount > kScavGuardReserve)
                        {
                            float pbestD[kScavGuardReserve];
                            int pbest[kScavGuardReserve];
                            for (int k = 0; k < kScavGuardReserve; ++k)
                            {
                                pbestD[k] = 1.0e30f;
                                pbest[k] = -1;
                            }
                            const float ccx = bcount > 0 ? bx / static_cast<float>(bcount) : 0.0f;
                            const float ccz = bcount > 0 ? bz / static_cast<float>(bcount) : 0.0f;
                            for (int u = 0; u < unitCount; ++u)
                            {
                                float ux = 0.0f, uy = 0.0f, uz = 0.0f;
                                float d2 = 1.0e30f;
                                if (SafeReadObjectPosition(units[u], ux, uy, uz))
                                {
                                    const float dx = ux - ccx, dz = uz - ccz;
                                    d2 = dx * dx + dz * dz;
                                }
                                int slot = kScavGuardReserve;
                                for (int k = 0; k < kScavGuardReserve; ++k)
                                    if (d2 < pbestD[k])
                                    {
                                        slot = k;
                                        break;
                                    }
                                if (slot < kScavGuardReserve)
                                {
                                    for (int k = kScavGuardReserve - 1; k > slot; --k)
                                    {
                                        pbestD[k] = pbestD[k - 1];
                                        pbest[k] = pbest[k - 1];
                                    }
                                    pbestD[slot] = d2;
                                    pbest[slot] = u;
                                }
                            }
                            for (int k = 0; k < kScavGuardReserve; ++k)
                                if (pbest[k] >= 0)
                                    pool[poolCount++] = pbest[k];
                        }
                        else
                        {
                            for (int u = 0; u < unitCount; ++u)
                                pool[poolCount++] = u;
                        }
                        for (int pi = 0; pi < poolCount; ++pi)
                        {
                            const int u = pool[pi];
                            int32_t ds = 0;
                            if (ReadInt(reinterpret_cast<uintptr_t>(units[u]) + kCraftDeployState, ds) && ds != 0)
                                continue;
                            float d2 = 0.0f;
                            float ux = 0.0f, uy = 0.0f, uz = 0.0f;
                            if (haveThreatPos && SafeReadObjectPosition(units[u], ux, uy, uz))
                            {
                                const float dx = ux - tx, dz = uz - tz;
                                d2 = dx * dx + dz * dz;
                            }
                            if (d2 < bestD2[0])
                            {
                                bestD2[1] = bestD2[0];
                                best[1] = best[0];
                                bestD2[0] = d2;
                                best[0] = u;
                            }
                            else if (d2 < bestD2[1])
                            {
                                bestD2[1] = d2;
                                best[1] = u;
                            }
                        }
                        int sent = 0;
                        for (int k = 0; k < 2; ++k)
                        {
                            if (best[k] >= 0 && SafeSetCommandObj(units[best[k]], Policy::kCmdAttack, threat))
                                ++sent;
                        }
                        if (sent > 0)
                        {
                            tr.lastScavDefendMs = now;
                            if (InterlockedDecrement(&g_RichUnitLogBudget) >= 0)
                                Log(L"[RTS] scav defend team %d: %d unit(s) -> 0x%08X %.0f m from scavenger 0x%08X\n",
                                    team, sent, SafeGetHandle(threat), static_cast<double>(threatDist), scavH);
                        }
                    }
                }

                // ---- reclaim: aiCore's 5 s role pass re-DEFENDs the sortie units --
                // Runs every scan pass (250 ms), so the recall aiCore writes on
                // its beat is replaced by the ATTACK again almost at once and
                // the surplus units keep marching out instead of piling up on
                // the Recycler.
                ReclaimSurplus(team, tr, now, n);
                ReclaimRoam(team, tr, now, n);

                // ---- spread: undeployed turrets / howitzers move to a ring -------
                // Golden-angle ring around the base so they spread instead of
                // stacking on the Recycler (user 2026-12-26: "everything else
                // should be deployed and spread out"). One order per unit every
                // time it is seen idle and undeployed.
                if (deployerCount > 0 && bcount > 0 && EnsureSetCommandWhereBound())
                {
                    // 1.1.0.263: the defensive ring is anchored on the Recycler
                    // (the building centroid is dragged far out by distant
                    // factories) and sits wider: 85 / 107 / 129 m.
                    float cx = bx / static_cast<float>(bcount);
                    float cz = bz / static_cast<float>(bcount);
                    if (recycler != nullptr)
                    {
                        float rx = 0.0f, ry = 0.0f, rz = 0.0f;
                        if (SafeReadObjectPosition(recycler, rx, ry, rz))
                        {
                            cx = rx;
                            cz = rz;
                        }
                    }
                    // 1.1.0.280: own turrets already standing near each outpost
                    // (deployed factory / armory farther than kOutpostMinDist).
                    int outTurrets[16] = {};
                    for (int q = 0; q < outpostCount; ++q)
                    {
                        for (int t = 0; t < turretNowCount; ++t)
                        {
                            float ox = 0.0f, oy = 0.0f, oz = 0.0f;
                            if (!SafeReadObjectPosition(turretsNow[t], ox, oy, oz))
                                continue;
                            const float qdx = ox - outposts[q].x, qdz = oz - outposts[q].z;
                            if (qdx * qdx + qdz * qdz <= kOutpostGarrisonRadius * kOutpostGarrisonRadius)
                                ++outTurrets[q];
                        }
                    }
                    int moved = 0;
                    int dugIn = 0;
                    for (int d = 0; d < deployerCount; ++d)
                    {
                        void* const u = deployers[d];
                        // 1.1.0.279: a pinned turret belongs to the pin pass.
                        if (FindTurretAnchor(team, SafeGetHandle(u)) != nullptr)
                            continue;
                        // 1.1.0.274: deploying (1) / packing (3) in progress -> let it settle.
                        int32_t unitDeploy = 0;
                        if (ReadInt(reinterpret_cast<uintptr_t>(u) + kCraftDeployState, unitDeploy) && unitDeploy != 0)
                            continue;
                        float px = 0.0f, py = 0.0f, pz = 0.0f;
                        if (!SafeReadObjectPosition(u, px, py, pz))
                            continue;
                        // 1.1.0.277 (stage 3): howitzers stand INSIDE the line
                        // (76-86 m), the turret tanks ON it (105-133 m).
                        char uodf[24] = {};
                        const bool howUnit =
                            TryGetCraftOdfName(u, uodf, sizeof(uodf)) && std::strstr(uodf, "artl") != nullptr;
                        // 1.1.0.280 (user 2026-12-28: "add turrets and gun towers next
                        // to factories"): a turret tank garrisons the outpost that
                        // still wants one (fewest own turrets within
                        // kOutpostGarrisonRadius; tie -> nearest to the unit) on a
                        // kOutpostTurretRing ring around it; howitzers and spare
                        // turrets keep the base ring.
                        float tcx0 = cx, tcz0 = cz;
                        bool atOutpost = false;
                        if (!howUnit && outpostCount > 0)
                        {
                            int bestQ = -1;
                            float bestD2 = 0.0f;
                            for (int q = 0; q < outpostCount; ++q)
                            {
                                if (outTurrets[q] >= kOutpostTurretsMax)
                                    continue;
                                const float qdx = outposts[q].x - px, qdz = outposts[q].z - pz;
                                const float qd2 = qdx * qdx + qdz * qdz;
                                if (bestQ < 0 || outTurrets[q] < outTurrets[bestQ] ||
                                    (outTurrets[q] == outTurrets[bestQ] && qd2 < bestD2))
                                {
                                    bestQ = q;
                                    bestD2 = qd2;
                                }
                            }
                            if (bestQ >= 0)
                            {
                                tcx0 = outposts[bestQ].x;
                                tcz0 = outposts[bestQ].z;
                                atOutpost = true;
                                ++outTurrets[bestQ];
                            }
                        }
                        const float dx = px - tcx0, dz = pz - tcz0;
                        const float dist = std::sqrt(dx * dx + dz * dz);
                        const float want =
                            atOutpost ? kOutpostTurretRing
                                      : (howUnit ? 76.0f + static_cast<float>(d % 2) * 10.0f
                                                 : 105.0f + static_cast<float>(d % 3) * 14.0f);
                        if (dist >= want - 10.0f)
                        {
                            // 1.1.0.279: two deployers within 10 m of each other keep
                            // aborting each other's unfold (live 1.278: three svturr
                            // 5-8 m apart looped 1->3->0) - step further round the ring
                            // instead of digging in on top of a neighbour.
                            bool crowded = false;
                            for (int t = 0; t < turretNowCount && !crowded; ++t)
                            {
                                void* const o = turretsNow[t];
                                if (o == u)
                                    continue;
                                float ox = 0.0f, oy = 0.0f, oz = 0.0f;
                                if (!SafeReadObjectPosition(o, ox, oy, oz))
                                    continue;
                                const float ex = ox - px, ez = oz - pz;
                                if (ex * ex + ez * ez < 10.0f * 10.0f)
                                    crowded = true;
                            }
                            for (int t = 0; t < deployerCount && !crowded; ++t)
                            {
                                void* const o = deployers[t];
                                if (o == u)
                                    continue;
                                float ox = 0.0f, oy = 0.0f, oz = 0.0f;
                                if (!SafeReadObjectPosition(o, ox, oy, oz))
                                    continue;
                                const float ex = ox - px, ez = oz - pz;
                                if (ex * ex + ez * ez < 10.0f * 10.0f)
                                    crowded = true;
                            }
                            if (crowded)
                            {
                                // 1.1.0.318: no repositioning while enemies are around.
                                if (enemiesPresent)
                                    continue;
                                const float angC = 2.39996323f * static_cast<float>(d + team * 7) + 0.7f;
                                const float tcx2 = tcx0 + std::cos(angC) * (want + 14.0f);
                                const float tcz2 = tcz0 + std::sin(angC) * (want + 14.0f);
                                const float tgtC[3] = { tcx2, py, tcz2 };
                                if (SafeSetCommandWhere(u, kCmdGoToPosition, tgtC, 1u))
                                    ++moved;
                                continue;
                            }
                            // 1.1.0.274 (user 2026-12-26: "everything else should be
                            // deployed and spread out"): out on the ring the turret /
                            // howitzer DEPLOYs there - before this it only sat there
                            // undeployed (live 1.273: 10 svturr parked undeployed, the
                            // base had no working turrets at all).
                            if (SafeSetCommand(u, 29))
                                ++dugIn;
                            continue;
                        }
                        // 1.1.0.318 (user: "anything that deploys like howitzers and
                        // turrets need to stay in place and only move when there are no
                        // enemies"): an undeployed deployable only drives to its ring
                        // post on a quiet field; with contacts it holds where it stands
                        // (the on-ring DEPLOY branch above is not a move).
                        if (enemiesPresent)
                            continue;
                        const float ang = 2.39996323f * static_cast<float>(d + team * 7);
                        const float tx = tcx0 + std::cos(ang) * want;
                        const float tz = tcz0 + std::sin(ang) * want;
                        const float target[3] = { tx, py, tz };
                        if (SafeSetCommandWhere(u, kCmdGoToPosition, target, 1u))
                            ++moved;
                    }
                    if ((moved > 0 || dugIn > 0) && InterlockedDecrement(&g_RichUnitLogBudget) >= 0)
                        Log(L"[RTS] ai unit team %d: spread moved %d of %d undeployed defensive units (%d deployed on the ring, %d outposts)\n",
                            team, moved, deployerCount, dugIn, outpostCount);
                }
            }
        }

        // Hunt keeper: remember units seen on Hunt; when one idles again
        // (its engagement ended, its service trip is done) put it back on
        // Hunt. Non-deployed craft only; the deploy state is a deliberate
        // stance. Log: [RTS] hunt resumed.
        struct HuntMark
        {
            uint32_t handle;
            bool hunting;
            // The unit went through a service trip (what 10/11) while marked:
            // the first Stop after it is the engine's service end, not the
            // player parking the unit, so the hunt resumes instead of
            // clearing (user, 2026-12-17: APCs must return to hunt after
            // ammo/repair).
            bool serviceSeen;
            ULONGLONG serviceMs;
        };
        HuntMark g_HuntMarks[Policy::kIdleTrackCapacity] = {};
        int g_HuntMarkCount = 0;
        volatile long g_HuntResumeLogBudget = 64;

        bool HuntMarkFor(uint32_t handle, bool* out)
        {
            for (int i = 0; i < g_HuntMarkCount; ++i)
                if (g_HuntMarks[i].handle == handle)
                {
                    if (out)
                        *out = g_HuntMarks[i].hunting;
                    return true;
                }
            return false;
        }

        HuntMark* HuntMarkEntry(uint32_t handle)
        {
            for (int i = 0; i < g_HuntMarkCount; ++i)
                if (g_HuntMarks[i].handle == handle)
                    return &g_HuntMarks[i];
            return nullptr;
        }

        // First service-record sighting starts the clock; repeat sightings
        // keep it (a repair and then a reload in one trip share one stamp).
        void HuntMarkNoteService(uint32_t handle, ULONGLONG now)
        {
            HuntMark* const mark = HuntMarkEntry(handle);
            if (!mark || !mark->hunting)
                return;
            if (!mark->serviceSeen)
            {
                mark->serviceSeen = true;
                mark->serviceMs = now;
            }
        }

        void HuntMarkSet(uint32_t handle, bool hunting)
        {
            for (int i = 0; i < g_HuntMarkCount; ++i)
                if (g_HuntMarks[i].handle == handle)
                {
                    g_HuntMarks[i].hunting = hunting;
                    return;
                }
            if (g_HuntMarkCount >= Policy::kIdleTrackCapacity)
            {
                std::memmove(&g_HuntMarks[1], &g_HuntMarks[0], sizeof(HuntMark) * static_cast<size_t>(g_HuntMarkCount - 1));
                --g_HuntMarkCount;
            }
            g_HuntMarks[g_HuntMarkCount++] = { handle, hunting };
        }

        bool HuntHoverAttackDisabled()
        {
            static int s_state = 0; // 0 unknown, 1 disabled, 2 enabled
            if (s_state == 0)
                s_state = GetEnvironmentVariableA("OPENSHIM_DISABLE_HUNT_HOVER_ATTACK", nullptr, 0) != 0 ? 1 : 2;
            return s_state == 1;
        }

        // 1.1.0.199 (user 2026-12-26: "my units are not attacking hangars, a
        // group just floating around one"): the stock Hunt order (what 20)
        // drives the unit to enemy positions and relies on auto-engage, which
        // only fires at hostile CRAFT - with just buildings left the hunters
        // hover around the hangar. Nearest hostile structure within range.
        void* NearestEnemyHoverBuilding(void* self, float sx, float sz, size_t n)
        {
            if (g_FnIsAlly == nullptr)
                return nullptr;
            int ownTeam = 0;
            if (!ReadInt(reinterpret_cast<uintptr_t>(self) + kGameObjectActualTeamOffset, ownTeam))
                return nullptr;
            const float rangeSq = kHuntHoverBuildingRange * kHuntHoverBuildingRange;
            void* best = nullptr;
            float bestSq = rangeSq;
            for (size_t i = 0; i < n; ++i)
            {
                void* const other = g_ObjectScratch[i];
                if (!other || other == self)
                    continue;
                int team = 0;
                if (!ReadInt(reinterpret_cast<uintptr_t>(other) + kGameObjectActualTeamOffset, team) || team < 1 ||
                    team == ownTeam)
                    continue;
                bool ally = true;
                __try
                {
                    ally = g_FnIsAlly(self, other) != 0;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    continue;
                }
                if (ally)
                    continue;
                // 1.1.0.201: ProximityMine derives from Building, so the RTTI
                // Building test let hunters attack mines as if they were
                // structures (live 1.1.0.200: hover attacks sent at mine
                // 0xEDA0096B). Use the class-label whitelist instead.
                char otherLabel[24] = {};
                if (!TryGetCraftClassLabel(other, otherLabel, sizeof(otherLabel)) ||
                    !ExpandIsBuildingLabel(otherLabel))
                    continue;
                float ox = 0.0f, oy = 0.0f, oz = 0.0f;
                if (!SafeReadObjectPosition(other, ox, oy, oz))
                    continue;
                const float dx = ox - sx, dz = oz - sz;
                const float d2 = dx * dx + dz * dz;
                if (best != nullptr && d2 >= bestSq)
                    continue;
                best = other;
                bestSq = d2;
            }
            return best;
        }

        void ScanHuntKeeper(size_t n, void* user, ULONGLONG now)
        {
            // Scrap field for the scrap-pile release rule (user 2026-12-25):
            // a mobile combat craft that stands motionless and unfiring in a
            // scrap heap for 30 s goes back to hunting.
            struct ScrapSpot { float x, z; };
            static ScrapSpot scrapSpots[1024];
            int scrapCount = 0;
            for (size_t i = 0; i < n && scrapCount < 1024; ++i)
            {
                void* const other = g_ObjectScratch[i];
                if (!other)
                    continue;
                char scrapLabel[16] = {};
                if (!WorldLabel(other, scrapLabel, sizeof(scrapLabel)) || std::strcmp(scrapLabel, "scrap") != 0)
                    continue;
                float sx = 0.0f, sy = 0.0f, sz = 0.0f;
                if (SafeReadObjectPosition(other, sx, sy, sz))
                    scrapSpots[scrapCount++] = ScrapSpot{ sx, sz };
            }
            // 1.1.0.210 (user 2026-12-26: "units that are hunting getting
            // together and hovering around mines"): the stock Hunt picks the
            // nearest enemy object position, mines included, and the hunters
            // then cluster on the mine field without firing. Enemy mines are
            // collected here so a hovering hunter can be nudged off the field.
            struct MineSpot { void* obj; float x, z; };
            static MineSpot mineSpots[256];
            int mineCount = 0;
            for (size_t i = 0; i < n && mineCount < 256; ++i)
            {
                void* const other = g_ObjectScratch[i];
                if (!other)
                    continue;
                char mineLabel[24] = {};
                if (!WorldLabel(other, mineLabel, sizeof(mineLabel)))
                    continue;
                if (std::strstr(mineLabel, "mine") == nullptr && std::strstr(mineLabel, "proximity") == nullptr)
                    continue;
                int mineTeam = 0;
                if (!ReadInt(reinterpret_cast<uintptr_t>(other) + kGameObjectActualTeamOffset, mineTeam) || mineTeam < 1)
                    continue;
                float mx = 0.0f, my = 0.0f, mz = 0.0f;
                if (SafeReadObjectPosition(other, mx, my, mz))
                    mineSpots[mineCount++] = MineSpot{ other, mx, mz };
            }
            const bool scrapReleaseOn = g_AutoResupplyActive.load(std::memory_order_acquire);
            for (size_t i = 0; i < n; ++i)
            {
                void* const obj = g_ObjectScratch[i];
                uint32_t handle = 0;
                Policy::Family family = Policy::Family::None;
                if (!EvaluateAnyTeamUnit(obj, user, handle, family))
                    continue;
                if (!Policy::AmmoTracksFamily(family))
                    continue;
                int32_t deployState = 0;
                if (ReadInt(reinterpret_cast<uintptr_t>(obj) + kCraftDeployState, deployState) &&
                    deployState == kDeployed)
                {
                    HuntMarkSet(handle, false); // a deployed craft holds its ground
                    continue;
                }
                int currentWhat = 0;
                if (!ReadInt(reinterpret_cast<uintptr_t>(obj) + RtsPlacement::kCurrentRecordOffset +
                                 RtsPlacement::kRecordWhatOffset,
                             currentWhat))
                    continue;
                // Scrap-pile release (user 2026-12-25: "if they find a scrap
                // pile they should return to hunt any enemy units after 30
                // seconds"): idle ones get the Hunt order; one already on a
                // blocked Hunt record is first moved out of the pile, and the
                // keeper resumes the hunt from open ground once the move ends.
                // Rides the resupply pass' UnitTrack (move/fire stamps), so it
                // only runs while Auto Resupply is on.
                // 1.1.0.286 (user 2026-12-30: "my units are fighting each other
                // what is causing this? its happening with scouts"): the
                // scrap-pile release was converting the PLAYER's own idle craft
                // (a ride in a scrap heap = 30 s) to HUNT on its own - live
                // 1.1.0.285: 'scrap-pile unit sent to hunt handle=0xDEC0048E'
                // (team 1 bvraz) and 0xEB00021B (team 1 bvltnk), then the idle
                // hunter hover attack sent them at an enemy armory. The
                // player's units take orders from the player only: the release
                // stays AI-team only. A hunt the player ordered still gets the
                // hover attack / re-send below.
                if (scrapReleaseOn && scrapCount > 0 && !IsPlayerTeam(obj) &&
                    (currentWhat == Policy::kWhatHunt || Policy::HuntKeepResumes(currentWhat) ||
                     currentWhat == RtsPlacement::kCmdStop))
                {
                    float ux = 0.0f, uy = 0.0f, uz = 0.0f;
                    if (SafeReadObjectPosition(obj, ux, uy, uz))
                    {
                        int best = -1;
                        float bestD2 = 0.0f;
                        for (int s = 0; s < scrapCount; ++s)
                        {
                            const float dx = scrapSpots[s].x - ux;
                            const float dz = scrapSpots[s].z - uz;
                            const float d2 = dx * dx + dz * dz;
                            if (best < 0 || d2 < bestD2)
                            {
                                best = s;
                                bestD2 = d2;
                            }
                        }
                        const UnitTrack& scrapTrack = UnitTrackFor(handle);
                        if (best >= 0 && bestD2 <= Policy::kScrapNearRadiusSq &&
                            Policy::ScrapStuckEligible(scrapTrack.lastMoveMs, scrapTrack.lastFireMs, now) &&
                            g_ScrapReleaseCooldown.Ready(handle, now, kScrapReleaseCooldownMs))
                        {
                            if (currentWhat == Policy::kWhatHunt)
                            {
                                float dx = ux - scrapSpots[best].x;
                                float dz = uz - scrapSpots[best].z;
                                float len = std::sqrt(dx * dx + dz * dz);
                                if (!(len > 1.0f))
                                {
                                    dx = 0.0f;
                                    dz = 1.0f;
                                    len = 1.0f;
                                }
                                PathObstacles set;
                                BuildPathObstacles(obj, nullptr, set);
                                float awayX = ux + dx / len * 60.0f;
                                float awayZ = uz + dz / len * 60.0f;
                                bool adjusted = false;
                                ChooseOrderTarget(obj, ux, uz, awayX, awayZ, 6.0f, set, awayX, awayZ, adjusted);
                                const float target[3] = { awayX, uy, awayZ };
                                if (EnsureSetCommandWhereBound() &&
                                    SafeSetCommandWhere(obj, kCmdGoToPosition, target, 1u))
                                {
                                    g_ScrapReleaseCooldown.Note(handle, now);
                                    UnitTrackFor(handle).lastMoveMs = now; // window restarts on the move
                                    if (InterlockedDecrement(&g_HuntResumeLogBudget) >= 0)
                                        Log(L"[RTS] scrap-pile hunter nudged out handle=0x%08X (stuck 30s in scrap)\n",
                                            handle);
                                    continue;
                                }
                            }
                            else if (SafeSetCommand(obj, Policy::kWhatHunt))
                            {
                                HuntMarkSet(handle, true);
                                g_ScrapReleaseCooldown.Note(handle, now);
                                UnitTrackFor(handle).lastMoveMs = now;
                                if (InterlockedDecrement(&g_HuntResumeLogBudget) >= 0)
                                    Log(L"[RTS] scrap-pile unit sent to hunt handle=0x%08X what=%d\n", handle,
                                        currentWhat);
                                continue;
                            }
                        }
                    }
                }
                if (currentWhat == Policy::kWhatHunt)
                {
                    if (!HuntMarkFor(handle, nullptr))
                        HuntMarkSet(handle, true);
                    else if (HuntMark* const mark = HuntMarkEntry(handle))
                    {
                        mark->serviceSeen = false; // hunting again: trip over
                        mark->serviceMs = 0;
                        // Unproductive-hunter watch (user 2026-12-21: a
                        // blocked hunter gives up in place and sits on the
                        // Hunt record; the player re-issues by hand - do it
                        // automatically). Motion/firing come from the shared
                        // UnitTrack, refreshed each scan.
                        const UnitTrack& track = UnitTrackFor(handle);
                        if (track.lastMoveMs != 0 &&
                            Policy::HuntStuckEligible(track.lastMoveMs, track.lastFireMs, now) &&
                            g_HuntResumeCooldown.Ready(handle, now, kHuntResumeCooldownMs))
                        {
                            // 1.1.0.199: a hostile structure next to the stuck
                            // hunter gets an explicit attack order first; the
                            // plain Hunt re-send stays the fallback.
                            void* hoverTarget = nullptr;
                            float hx = 0.0f, hy = 0.0f, hz = 0.0f;
                            // 1.1.0.213: a stuck hunter ON an enemy mine field
                            // gets nudged off before anything else (user: the
                            // ally's units hover at mines).
                            if (mineCount > 0 && g_FnIsAlly != nullptr && SafeReadObjectPosition(obj, hx, hy, hz))
                            {
                                int mBest = -1;
                                float mBestD2 = 0.0f;
                                for (int q = 0; q < mineCount; ++q)
                                {
                                    bool ally = true;
                                    __try
                                    {
                                        ally = g_FnIsAlly(obj, mineSpots[q].obj) != 0;
                                    }
                                    __except (EXCEPTION_EXECUTE_HANDLER)
                                    {
                                        ally = true;
                                    }
                                    if (ally)
                                        continue;
                                    const float dx = mineSpots[q].x - hx, dz = mineSpots[q].z - hz;
                                    const float d2 = dx * dx + dz * dz;
                                    if (d2 > 45.0f * 45.0f)
                                        continue;
                                    if (mBest < 0 || d2 < mBestD2)
                                    {
                                        mBest = q;
                                        mBestD2 = d2;
                                    }
                                }
                                if (mBest >= 0 && g_ScrapReleaseCooldown.Ready(handle, now, kScrapReleaseCooldownMs))
                                {
                                    float dx = hx - mineSpots[mBest].x;
                                    float dz = hz - mineSpots[mBest].z;
                                    float len = std::sqrt(dx * dx + dz * dz);
                                    if (!(len > 1.0f))
                                    {
                                        dx = 0.0f;
                                        dz = 1.0f;
                                        len = 1.0f;
                                    }
                                    PathObstacles set;
                                    BuildPathObstacles(obj, nullptr, set);
                                    float awayX = hx + dx / len * 60.0f;
                                    float awayZ = hz + dz / len * 60.0f;
                                    bool adjusted = false;
                                    ChooseOrderTarget(obj, hx, hz, awayX, awayZ, 6.0f, set, awayX, awayZ, adjusted);
                                    const float target[3] = { awayX, hy, awayZ };
                                    if (EnsureSetCommandWhereBound() &&
                                        SafeSetCommandWhere(obj, kCmdGoToPosition, target, 1u))
                                    {
                                        g_ScrapReleaseCooldown.Note(handle, now);
                                        g_HuntResumeCooldown.Note(handle, now);
                                        UnitTrackFor(handle).lastMoveMs = now;
                                        if (InterlockedDecrement(&g_HuntResumeLogBudget) >= 0)
                                            Log(L"[RTS] hunt mine hover nudged out (hunt) handle=0x%08X\n", handle);
                                        continue;
                                    }
                                }
                            }
                            if (!HuntHoverAttackDisabled() && SafeReadObjectPosition(obj, hx, hy, hz))
                                hoverTarget = NearestEnemyHoverBuilding(obj, hx, hz, n);
                            if (hoverTarget != nullptr && SafeSetCommandObj(obj, Policy::kCmdAttack, hoverTarget))
                            {
                                g_HuntResumeCooldown.Note(handle, now);
                                UnitTrackFor(handle).lastMoveMs = now; // next window starts here
                                if (InterlockedDecrement(&g_HuntResumeLogBudget) >= 0)
                                    Log(L"[RTS] hunt hover attack handle=0x%08X -> building 0x%08X\n", handle,
                                        SafeGetHandle(hoverTarget));
                            }
                            else if (SafeSetCommand(obj, Policy::kWhatHunt))
                            {
                                g_HuntResumeCooldown.Note(handle, now);
                                UnitTrackFor(handle).lastMoveMs = now; // next window starts here
                                if (InterlockedDecrement(&g_HuntResumeLogBudget) >= 0)
                                    Log(L"[RTS] hunt re-sent (stuck) handle=0x%08X\n", handle);
                            }
                        }
                    }
                    continue;
                }
                if (Policy::ServiceTailWhat(currentWhat))
                {
                    HuntMarkNoteService(handle, now);
                    bool hunting = false;
                    if (!HuntMarkFor(handle, &hunting) || !hunting)
                        continue;
                    const HuntMark* const mark = HuntMarkEntry(handle);
                    if (!mark || !Policy::HuntKeepResumeEligible(currentWhat, mark->serviceSeen,
                                                                 mark->serviceMs, now))
                        continue; // still being serviced or the trip just started
                }
                else if (Policy::HuntKeepClears(currentWhat))
                {
                    // A Stop after a service trip, or a Stop the player did
                    // not order (the engine ending a blocked hunt), is not
                    // the player parking the unit: resume the hunt. Follow /
                    // formation / patrol always clear - the engine never
                    // writes those on its own.
                    bool hunting = false;
                    bool serviceSeen = false;
                    if (HuntMarkFor(handle, &hunting) && hunting)
                        if (const HuntMark* const mark = HuntMarkEntry(handle))
                            serviceSeen = mark->serviceSeen;
                    if (currentWhat == RtsPlacement::kCmdStop)
                    {
                        const bool playerPark = Policy::HuntStopIsPlayerPark(g_PlayerCmdMs, now);
                        if (!(serviceSeen || !playerPark))
                        {
                            HuntMarkSet(handle, false);
                            continue;
                        }
                    }
                    else
                    {
                        HuntMarkSet(handle, false);
                        continue;
                    }
                }
                else
                {
                    bool hunting = false;
                    if (!HuntMarkFor(handle, &hunting) || !hunting)
                        continue;
                    if (!Policy::HuntKeepResumes(currentWhat))
                        continue; // mid-engagement or on the move: leave it
                }
                if (!g_HuntResumeCooldown.Ready(handle, now, kHuntResumeCooldownMs))
                    continue;
                int pending = 0;
                ReadInt(reinterpret_cast<uintptr_t>(obj) + RtsPlacement::kPendingRecordOffset +
                            RtsPlacement::kRecordWhatOffset,
                        pending);
                if (!Policy::HuntKeepResumes(pending))
                    continue; // a queued order is about to run: not idle yet
                // 1.1.0.203 (user 2026-12-26: "units that hunt stay too long in
                // scrap piles and do not keep hunting" / "units are not
                // attacking buildings"): an idle hunter does not get a plain
                // Hunt re-send when it is stuck in a scrap pile (the engine
                // would block it there again) or when it sits next to a hostile
                // structure (Hunt never targets buildings): nudge it out of the
                // pile, or attack the building, and only then fall through to
                // the Hunt re-send.
                if (scrapReleaseOn || !HuntHoverAttackDisabled())
                {
                    float ux = 0.0f, uy = 0.0f, uz = 0.0f;
                    if (SafeReadObjectPosition(obj, ux, uy, uz))
                    {
                        if (scrapReleaseOn && scrapCount > 0)
                        {
                            int best = -1;
                            float bestD2 = 0.0f;
                            for (int q = 0; q < scrapCount; ++q)
                            {
                                const float dx = scrapSpots[q].x - ux;
                                const float dz = scrapSpots[q].z - uz;
                                const float d2 = dx * dx + dz * dz;
                                if (best < 0 || d2 < bestD2)
                                {
                                    best = q;
                                    bestD2 = d2;
                                }
                            }
                            const UnitTrack& nt = UnitTrackFor(handle);
                            if (best >= 0 && bestD2 <= Policy::kScrapNearRadiusSq &&
                                Policy::ScrapStuckEligible(nt.lastMoveMs, nt.lastFireMs, now) &&
                                g_ScrapReleaseCooldown.Ready(handle, now, kScrapReleaseCooldownMs))
                            {
                                float dx = ux - scrapSpots[best].x;
                                float dz = uz - scrapSpots[best].z;
                                float len = std::sqrt(dx * dx + dz * dz);
                                if (!(len > 1.0f))
                                {
                                    dx = 0.0f;
                                    dz = 1.0f;
                                    len = 1.0f;
                                }
                                PathObstacles set;
                                BuildPathObstacles(obj, nullptr, set);
                                float awayX = ux + dx / len * 60.0f;
                                float awayZ = uz + dz / len * 60.0f;
                                bool adjusted = false;
                                ChooseOrderTarget(obj, ux, uz, awayX, awayZ, 6.0f, set, awayX, awayZ, adjusted);
                                const float target[3] = { awayX, uy, awayZ };
                                if (EnsureSetCommandWhereBound() &&
                                    SafeSetCommandWhere(obj, kCmdGoToPosition, target, 1u))
                                {
                                    g_ScrapReleaseCooldown.Note(handle, now);
                                    g_HuntResumeCooldown.Note(handle, now);
                                    UnitTrackFor(handle).lastMoveMs = now;
                                    if (InterlockedDecrement(&g_HuntResumeLogBudget) >= 0)
                                        Log(L"[RTS] scrap-pile hunter nudged out (idle) handle=0x%08X\n", handle);
                                    continue;
                                }
                            }
                        }
                        // 1.1.0.210: hovering on an enemy mine field? nudge 60 m
                        // off it instead of re-hunting onto the mines.
                        if (mineCount > 0 && g_FnIsAlly != nullptr)
                        {
                            int mBest = -1;
                            float mBestD2 = 0.0f;
                            for (int q = 0; q < mineCount; ++q)
                            {
                                bool ally = true;
                                __try
                                {
                                    ally = g_FnIsAlly(obj, mineSpots[q].obj) != 0;
                                }
                                __except (EXCEPTION_EXECUTE_HANDLER)
                                {
                                    ally = true;
                                }
                                if (ally)
                                    continue;
                                const float dx = mineSpots[q].x - ux;
                                const float dz = mineSpots[q].z - uz;
                                const float d2 = dx * dx + dz * dz;
                                if (d2 > 45.0f * 45.0f)
                                    continue;
                                if (mBest < 0 || d2 < mBestD2)
                                {
                                    mBest = q;
                                    mBestD2 = d2;
                                }
                            }
                            if (mBest >= 0 && g_ScrapReleaseCooldown.Ready(handle, now, kScrapReleaseCooldownMs))
                            {
                                float dx = ux - mineSpots[mBest].x;
                                float dz = uz - mineSpots[mBest].z;
                                float len = std::sqrt(dx * dx + dz * dz);
                                if (!(len > 1.0f))
                                {
                                    dx = 0.0f;
                                    dz = 1.0f;
                                    len = 1.0f;
                                }
                                PathObstacles set;
                                BuildPathObstacles(obj, nullptr, set);
                                float awayX = ux + dx / len * 60.0f;
                                float awayZ = uz + dz / len * 60.0f;
                                bool adjusted = false;
                                ChooseOrderTarget(obj, ux, uz, awayX, awayZ, 6.0f, set, awayX, awayZ, adjusted);
                                const float target[3] = { awayX, uy, awayZ };
                                if (EnsureSetCommandWhereBound() &&
                                    SafeSetCommandWhere(obj, kCmdGoToPosition, target, 1u))
                                {
                                    g_ScrapReleaseCooldown.Note(handle, now);
                                    g_HuntResumeCooldown.Note(handle, now);
                                    UnitTrackFor(handle).lastMoveMs = now;
                                    if (InterlockedDecrement(&g_HuntResumeLogBudget) >= 0)
                                        Log(L"[RTS] hunt mine hover nudged out handle=0x%08X\n", handle);
                                    continue;
                                }
                            }
                        }
                        if (!HuntHoverAttackDisabled())
                        {
                            void* const hoverTarget = NearestEnemyHoverBuilding(obj, ux, uz, n);
                            if (hoverTarget != nullptr && SafeSetCommandObj(obj, Policy::kCmdAttack, hoverTarget))
                            {
                                g_HuntResumeCooldown.Note(handle, now);
                                UnitTrackFor(handle).lastMoveMs = now;
                                if (InterlockedDecrement(&g_HuntResumeLogBudget) >= 0)
                                    Log(L"[RTS] hunt hover attack (idle) handle=0x%08X -> building 0x%08X\n", handle,
                                        SafeGetHandle(hoverTarget));
                                continue;
                            }
                        }
                    }
                }
                if (!SafeSetCommand(obj, Policy::kWhatHunt))
                    continue;
                g_HuntResumeCooldown.Note(handle, now);
                if (HuntMark* const mark = HuntMarkEntry(handle))
                {
                    mark->serviceSeen = false;
                    mark->serviceMs = 0;
                }
                if (InterlockedDecrement(&g_HuntResumeLogBudget) >= 0)
                    Log(L"[RTS] hunt resumed handle=0x%08X after what=%d (service=%d)\n", handle, currentWhat,
                        Policy::ServiceTailWhat(currentWhat) || currentWhat == RtsPlacement::kCmdStop ? 1 : 0);
            }
        }

        // ---- Hunt (the APC attack order, menu option 7) ---------------------
        constexpr ULONGLONG kBuildRaidCooldownMs = 4000;
        struct BuildRaidMarkEntry
        {
            uint32_t handle;
            bool serviceSeen;
            ULONGLONG serviceMs;
            // 1.1.0.221: when the marked APC was first seen idle again (0 = not
            // idle) and the last "idle wait" diagnostic (user 2026-12-26: "I sent
            // some units to hunt and after they destroyed the enemy unit they
            // stopped").
            ULONGLONG idleSinceMs;
            ULONGLONG idleLogMs;
        };
        BuildRaidMarkEntry g_BuildRaidMarks[64] = {};
        int g_BuildRaidCount = 0;
        volatile long g_BuildRaidLogBudget = 64;

        bool BuildRaidMarked(uint32_t handle)
        {
            for (int i = 0; i < g_BuildRaidCount; ++i)
                if (g_BuildRaidMarks[i].handle == handle)
                    return true;
            return false;
        }

        BuildRaidMarkEntry* BuildRaidMarkEntryFor(uint32_t handle)
        {
            for (int i = 0; i < g_BuildRaidCount; ++i)
                if (g_BuildRaidMarks[i].handle == handle)
                    return &g_BuildRaidMarks[i];
            return nullptr;
        }

        void BuildRaidMark(uint32_t handle, bool on)
        {
            for (int i = 0; i < g_BuildRaidCount; ++i)
            {
                if (g_BuildRaidMarks[i].handle != handle)
                    continue;
                if (!on)
                {
                    std::memmove(&g_BuildRaidMarks[i], &g_BuildRaidMarks[i + 1],
                                 sizeof(BuildRaidMarkEntry) * static_cast<size_t>(g_BuildRaidCount - i - 1));
                    --g_BuildRaidCount;
                }
                return;
            }
            if (!on)
                return;
            if (g_BuildRaidCount >= static_cast<int>(sizeof(g_BuildRaidMarks) / sizeof(g_BuildRaidMarks[0])))
            {
                std::memmove(&g_BuildRaidMarks[1], &g_BuildRaidMarks[0],
                             sizeof(BuildRaidMarkEntry) * static_cast<size_t>(g_BuildRaidCount - 1));
                --g_BuildRaidCount;
            }
            g_BuildRaidMarks[g_BuildRaidCount++] = BuildRaidMarkEntry{ handle, false, 0, 0, 0 };
        }

        void RaidMarkLogCleared(uint32_t handle, const wchar_t* why)
        {
            if (InterlockedDecrement(&g_BuildRaidLogBudget) >= 0)
                Log(L"[RTS] hunt mark cleared handle=0x%08X: %s\n", handle, why);
        }

        // Every marked APC that is idle looks for the nearest ENEMY target
        // ANYWHERE on the map - base structures and units (crafts) - and
        // takes an attack order on it; when the target dies the next pass
        // sends it to the next one. A repair/reload trip pauses the hunt and
        // the resume rule below sends it back out. Explicit stances
        // (Stop/Follow/Formation/Patrol) and deployment clear the mark,
        // matching the hunt keeper. Real teams only, player and AI alike.
        void ScanHuntBuildings(size_t n, void* user, ULONGLONG now)
        {
            for (int m = g_BuildRaidCount - 1; m >= 0; --m)
            {
                const uint32_t handle = g_BuildRaidMarks[m].handle;
                void* const obj = SafeGetObj(handle);
                if (!obj)
                {
                    RaidMarkLogCleared(handle, L"object gone");
                    BuildRaidMark(handle, false);
                    continue;
                }
                RttiNameBuffer name;
                if (!Policy::IsHuntBuildingsUnit(RttiName(obj, name)))
                {
                    RaidMarkLogCleared(handle, L"not an APC");
                    BuildRaidMark(handle, false);
                    continue;
                }
                // 1.1.0.221 (user: "after they destroyed the enemy unit they
                // stopped"): a TRANSIENT state no longer drops the hunt mark.
                // CanCommand answers false and the +0x228 word reads deployed
                // while the APC is unloading its squad / busy; the old code
                // cleared the mark on the first scan that saw either, so a
                // marked APC that was mid-unload when its target died stayed
                // idle for good. Both states just hold this pass now.
                if (!SafeCanCommand(obj))
                {
                    if (BuildRaidMarkEntry* const hold = BuildRaidMarkEntryFor(handle))
                        if (hold->idleLogMs == 0 || now - hold->idleLogMs >= 15000)
                        {
                            hold->idleLogMs = now;
                            if (InterlockedDecrement(&g_BuildRaidLogBudget) >= 0)
                                Log(L"[RTS] hunt hold handle=0x%08X: CanCommand false\n", handle);
                        }
                    continue;
                }
                int32_t deployState = 0;
                if (ReadInt(reinterpret_cast<uintptr_t>(obj) + kCraftDeployState, deployState) &&
                    deployState == kDeployed)
                {
                    if (BuildRaidMarkEntry* const hold = BuildRaidMarkEntryFor(handle))
                        if (hold->idleLogMs == 0 || now - hold->idleLogMs >= 15000)
                        {
                            hold->idleLogMs = now;
                            if (InterlockedDecrement(&g_BuildRaidLogBudget) >= 0)
                                Log(L"[RTS] hunt hold handle=0x%08X: deployed word %d\n", handle, deployState);
                        }
                    continue; // deployed/unloading: hold this pass
                }
                int currentWhat = 0;
                if (!ReadInt(reinterpret_cast<uintptr_t>(obj) + RtsPlacement::kCurrentRecordOffset +
                                 RtsPlacement::kRecordWhatOffset,
                             currentWhat))
                    continue;
                // 1.1.0.221 watchdog: a marked APC that sits idle gets a
                // diagnostic every 15 s so a stuck resume names itself.
                if (BuildRaidMarkEntry* const idleEntry = BuildRaidMarkEntryFor(handle))
                {
                    if (Policy::HuntKeepResumes(currentWhat))
                    {
                        if (idleEntry->idleSinceMs == 0)
                            idleEntry->idleSinceMs = now;
                        if (now - idleEntry->idleSinceMs >= 5000 &&
                            (idleEntry->idleLogMs == 0 || now - idleEntry->idleLogMs >= 15000))
                        {
                            int pendDbg = 0;
                            ReadInt(reinterpret_cast<uintptr_t>(obj) + RtsPlacement::kPendingRecordOffset +
                                        RtsPlacement::kRecordWhatOffset,
                                    pendDbg);
                            idleEntry->idleLogMs = now;
                            if (InterlockedDecrement(&g_BuildRaidLogBudget) >= 0)
                                Log(L"[RTS] hunt idle wait handle=0x%08X what=%d pend=%d since %.0f s\n", handle,
                                    currentWhat, pendDbg,
                                    static_cast<double>(now - idleEntry->idleSinceMs) / 1000.0);
                        }
                    }
                    else
                        idleEntry->idleSinceMs = 0;
                }
                if (Policy::ServiceTailWhat(currentWhat))
                {
                    // A resupply trip pauses the raid; it resumes when the
                    // trip ends (see the hunt keeper's rule).
                    if (BuildRaidMarkEntry* const mark = BuildRaidMarkEntryFor(handle))
                    {
                        if (!mark->serviceSeen)
                        {
                            mark->serviceSeen = true;
                            mark->serviceMs = now;
                        }
                        if (!Policy::HuntKeepResumeEligible(currentWhat, mark->serviceSeen, mark->serviceMs,
                                                            now))
                            continue;
                    }
                }
                else if (Policy::HuntKeepClears(currentWhat))
                {
                    const BuildRaidMarkEntry* const mark = BuildRaidMarkEntryFor(handle);
                    const bool serviceSeen = mark != nullptr && mark->serviceSeen;
                    if (currentWhat == RtsPlacement::kCmdStop)
                    {
                        // An engine-ended block is not the player parking it
                        // (same rule as the hunt keeper, 2026-12-21).
                        const bool playerPark = Policy::HuntStopIsPlayerPark(g_PlayerCmdMs, now);
                        if (!(serviceSeen || !playerPark))
                        {
                            RaidMarkLogCleared(handle, L"player Stop");
                            BuildRaidMark(handle, false);
                            continue;
                        }
                    }
                    else
                    {
                        RaidMarkLogCleared(handle, L"follow/formation/patrol order");
                        BuildRaidMark(handle, false);
                        continue;
                    }
                }
                else if (!Policy::HuntKeepResumes(currentWhat))
                {
                    // Engaged (or on the move): leave it - unless the APC has
                    // been stuck on a blocked target (no motion, no shots for
                    // the window): then fall through and re-send the attack
                    // so it re-paths (user 2026-12-21).
                    const UnitTrack& track = UnitTrackFor(handle);
                    const bool stuck = track.lastMoveMs != 0 &&
                                       Policy::HuntStuckEligible(track.lastMoveMs, track.lastFireMs, now);
                    if (currentWhat != Policy::kCmdAttack || !stuck)
                        continue;
                }
                int pending = 0;
                ReadInt(reinterpret_cast<uintptr_t>(obj) + RtsPlacement::kPendingRecordOffset +
                            RtsPlacement::kRecordWhatOffset,
                        pending);
                if (!Policy::HuntKeepResumes(pending))
                    continue; // a queued order is about to run
                if (!g_BuildRaidCooldown.Ready(handle, now, kBuildRaidCooldownMs))
                    continue;
                float ux = 0.0f, uy = 0.0f, uz = 0.0f;
                if (!SafeReadObjectPosition(obj, ux, uy, uz))
                    continue;
                int ownTeam = 0;
                if (!ReadInt(reinterpret_cast<uintptr_t>(obj) + kGameObjectActualTeamOffset, ownTeam))
                    continue;
                void* best = nullptr;
                float bestSq = 0.0f;
                float bestDist = 0.0f;
                for (size_t i = 0; i < n; ++i)
                {
                    void* const other = g_ObjectScratch[i];
                    if (!other || other == obj)
                        continue;
                    int team = 0;
                    if (!ReadInt(reinterpret_cast<uintptr_t>(other) + kGameObjectActualTeamOffset, team) ||
                        team < 1 || team == ownTeam)
                        continue;
                    // Team numbers are not sides: an allied team (same-team-bitmask
                    // allies in a 2v2, or Team::dwAllies) must not be raided.
                    if (g_FnIsAlly == nullptr)
                        continue;
                    bool raidAlly = true;
                    __try
                    {
                        raidAlly = g_FnIsAlly(obj, other) != 0;
                    }
                    __except (EXCEPTION_EXECUTE_HANDLER)
                    {
                        continue;
                    }
                    if (raidAlly)
                        continue;
                    const uintptr_t vtable =
                        reinterpret_cast<uintptr_t>(ReadPtr(reinterpret_cast<uintptr_t>(other)));
                    RttiNameBuffer otherName;
                    if (!vtable ||
                        !Policy::IsHuntTarget(VtableDerivesFrom(vtable, ".?AVBuilding@@"),
                                              VtableDerivesFrom(vtable, ".?AVCraft@@"),
                                              RttiName(other, otherName)))
                        continue;
                    float ox = 0.0f, oy = 0.0f, oz = 0.0f;
                    if (!SafeReadObjectPosition(other, ox, oy, oz))
                        continue;
                    const float dx = ox - ux, dy = oy - uy, dz = oz - uz;
                    const float dSq = dx * dx + dy * dy + dz * dz;
                    if (best && dSq >= bestSq)
                        continue;
                    best = other;
                    bestSq = dSq;
                    bestDist = dSq > 0.0f ? static_cast<float>(std::sqrt(static_cast<double>(dSq))) : 0.0f;
                }
                if (!best)
                    continue; // no enemy structures left on the map: keep looking
                if (!SafeSetCommandObj(obj, Policy::kCmdAttack, best))
                    continue;
                g_BuildRaidCooldown.Note(handle, now);
                if (BuildRaidMarkEntry* const mark = BuildRaidMarkEntryFor(handle))
                {
                    mark->serviceSeen = false;
                    mark->serviceMs = 0;
                    mark->idleSinceMs = 0;
                }
                if (InterlockedDecrement(&g_BuildRaidLogBudget) >= 0)
                    Log(L"[RTS] hunt handle=0x%08X -> enemy 0x%08X dist=%.0f\n", handle,
                        SafeGetHandle(best), bestDist);
            }
        }

        // Reads the current command record's destination (last AiPath point).
        // `what` is filled whenever the record's what is readable.
        bool ReadCurrentDest(void* obj, int& what, float& x, float& z)
        {
            what = 0;
            const auto reader = [](uintptr_t address, void* out, size_t size) -> bool
            {
                return ReadBytes(address, out, size);
            };
            return RtsPlacement::CommandDestination(reader, reinterpret_cast<uintptr_t>(obj),
                                                    RtsPlacement::kCurrentRecordOffset, what, x, z);
        }

        // 1.1.0.295 (user 2026-12-30: "units still want to go uphill and ignore
        // paths. they are hitting a wall"): the engine's path planner does not
        // treat steep terrain as blocked, so a stalled unit's re-plan hands back
        // the same through-cliff route. Probe the terrain on the straight line to
        // the destination (Terrain::FloorQuery every 4 m): a step that climbs or
        // drops more than kTerrainStepMaxRise is a wall. The rescue is a sideways
        // waypoint along the wall whose own line is clean; the normal detour
        // resume then brings the unit back toward its destination.
        constexpr float kTerrainStepMeters = 4.0f;
        constexpr float kTerrainStepMaxRise = 2.2f; // ~29 degrees over one 4 m step = wall
        constexpr float kTerrainProbeMaxMeters = 160.0f;
        constexpr ULONGLONG kTerrainDetourCooldownMs = 4000;

        bool TerrainFloorYSample(float x, float z, float referenceY, float& outY)
        {
            if (g_FnFloorQuery == nullptr)
                return false;
            float fy = 0.0f;
            FloorNormal normal{};
            void* floorObject = nullptr;
            bool ok = false;
            __try
            {
                g_FnFloorQuery(0, static_cast<double>(x), static_cast<double>(referenceY),
                               static_cast<double>(z), &fy, &normal, &floorObject);
                ok = true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                ok = false;
            }
            outY = fy;
            return ok;
        }

        // true when the terrain along the line has no wall step; outWallDist gets
        // the distance of the first one (0 when clear). An unreadable sample counts
        // as blocked so nothing is sent blind.
        bool TerrainLineClear(float ux, float uz, float uy, float tx, float tz, float& outWallDist)
        {
            outWallDist = 0.0f;
            const float vx = tx - ux, vz = tz - uz;
            const float len = std::sqrt(vx * vx + vz * vz);
            if (!(len > 1.0f))
                return true;
            float prevY = 0.0f;
            if (!TerrainFloorYSample(ux, uz, uy + 30.0f, prevY))
                return false;
            const float maxD = len < kTerrainProbeMaxMeters ? len : kTerrainProbeMaxMeters;
            for (float d = kTerrainStepMeters; d <= maxD + 0.01f; d += kTerrainStepMeters)
            {
                const float t = d < len ? d / len : 1.0f;
                float y = 0.0f;
                if (!TerrainFloorYSample(ux + vx * t, uz + vz * t, prevY + 30.0f, y))
                    return false;
                if (std::fabs(y - prevY) > kTerrainStepMaxRise)
                {
                    outWallDist = d;
                    return false;
                }
                prevY = y;
            }
            return true;
        }

        bool TerrainWallWaypoint(void* craft, float ux, float uy, float uz, float destX, float destZ,
                                 int& sideState, float& outX, float& outZ, float& wallDistOut)
        {
            const float vx = destX - ux, vz = destZ - uz;
            const float len = std::sqrt(vx * vx + vz * vz);
            if (!(len > 24.0f))
                return false;
            float wallDist = 0.0f;
            if (TerrainLineClear(ux, uz, uy, destX, destZ, wallDist) || wallDist <= 0.0f)
                return false; // no terrain wall on the line: the re-plan below handles it
            const float dirX = vx / len, dirZ = vz / len;
            float L = wallDist + 26.0f;
            if (L < 40.0f) L = 40.0f;
            if (L > 120.0f) L = 120.0f;
            const int first = sideState <= 0 ? -1 : 1;
            static const float kOffs[] = { 90.0f, 65.0f, 115.0f, 45.0f, 135.0f, 30.0f };
            for (int k = 0; k < 6; ++k)
            {
                for (int s2 = 0; s2 < 2; ++s2)
                {
                    const int side = s2 == 0 ? first : -first;
                    const float a = kOffs[k] * 0.017453292f;
                    const float ca = std::cos(a), sa = std::sin(a);
                    // rotate the direction by +-kOffs degrees away from the wall
                    const float rx = dirX * ca + (-dirZ * side) * sa;
                    const float rz = dirZ * ca + (dirX * side) * sa;
                    const float wx = ux + rx * L, wz = uz + rz * L;
                    float wd = 0.0f;
                    if (!TerrainLineClear(ux, uz, uy, wx, wz, wd))
                        continue;
                    float planLen = 0.0f;
                    if (!ProbeCraftPlan(craft, wx, wz, planLen))
                        continue;
                    sideState = side;
                    outX = wx;
                    outZ = wz;
                    wallDistOut = wallDist;
                    return true;
                }
            }
            return false;
        }

        // Layer 2 + 3: resume stored detours, watch Go To orders for stalls,
        // sidestep around the blocker, move an idle friendly blocker aside.
        // Runs on the alerts scan while Auto Resupply is on (its pass keeps the
        // per-handle move stamps fresh); every team, every AI mode.
        void ScanPathAwareness(size_t n, void* user, ULONGLONG now)
        {
            if (GetEnvironmentVariableA(kPathAwareKillSwitch, nullptr, 0) != 0)
                return;
            // 1) Resume stored detour trips.
            for (int i = g_PathResumeCount - 1; i >= 0; --i)
            {
                const PathResumeEntry e = g_PathResume[i];
                void* const obj = SafeGetObj(e.handle);
                if (!obj)
                {
                    PathResumeDrop(i);
                    continue;
                }
                int what = 0;
                float cx = 0.0f, cz = 0.0f;
                const bool hasDest = ReadCurrentDest(obj, what, cx, cz);
                const bool idleNow = what <= RtsPlacement::kCmdStop;
                if (!idleNow && !PPath::DetourWaitExpired(e.untilMs, now))
                    continue; // still on the waypoint (or a queued order will run)
                if (!idleNow && hasDest && what == kCmdGoToPosition &&
                    PPath::DistSq(cx, cz, e.x, e.z) <= 9.0f)
                {
                    PathResumeDrop(i); // already heading to the original spot again
                    continue;
                }
                bool issued = false;
                if (idleNow || PPath::DetourWaitExpired(e.untilMs, now))
                {
                    float px = 0.0f, py = 0.0f, pz = 0.0f;
                    if (SafeReadObjectPosition(obj, px, py, pz) && EnsureSetCommandWhereBound())
                    {
                        // 1.1.0.296 (user 2026-12-31: "units are not getting
                        // placed where i order them. they only go half way"):
                        // the player's own team keeps the exact destination it
                        // was given. ChooseOrderTarget's clear-slot rule (a
                        // 24 m ring: kCraftClearance 12 + kMinClearance 6 +
                        // radius 6) moved a spot tucked beside gun towers and
                        // turrets 24 m away, so the resumed Go To ended where
                        // the player had not ordered it.
                        int resTeam = 0, resHuman = 0;
                        const bool resHumanTeam =
                            user &&
                            ReadInt(reinterpret_cast<uintptr_t>(user) + kObjectTeamOffset, resHuman) &&
                            resHuman != 0 &&
                            ReadInt(reinterpret_cast<uintptr_t>(obj) + kObjectTeamOffset, resTeam) &&
                            resTeam == resHuman;
                        float rx = e.x, rz = e.z;
                        bool adjusted = false;
                        if (!resHumanTeam)
                        {
                            PathObstacles set;
                            BuildPathObstacles(obj, nullptr, set);
                            ChooseOrderTarget(obj, px, pz, e.x, e.z, 6.0f, set, rx, rz, adjusted);
                        }
                        const float target[3] = { rx, py, rz };
                        issued = SafeSetCommandWhere(obj, kCmdGoToPosition, target, 1u);
                    }
                }
                if (issued && InterlockedDecrement(&g_PathAwareLogBudget) >= 0)
                    Log(L"[RTS] path detour done handle=0x%08X -> resume dest(%.0f, %.0f)\n", e.handle,
                        static_cast<double>(e.x), static_cast<double>(e.z));
                PathResumeDrop(i);
            }
            // 2) Stall watch on Go To orders across all teams.
            for (size_t i = 0; i < n; ++i)
            {
                void* const obj = g_ObjectScratch[i];
                uint32_t handle = 0;
                Policy::Family family = Policy::Family::None;
                if (!EvaluateAnyTeamUnit(obj, user, handle, family))
                    continue;
                // 1.1.0.187: AI construction rigs travel to their site on a GO
                // order (aiCore TrySetCommand(GO) and the native AIP alike). A
                // stalled rig makes its AI drop the build job
                // ("constructor_stuck"), so rigs join the stall watch ("add
                // more to it": the constructor assist). The player's team keeps
                // the 1.1.0.186 rule below - manual orders are never re-routed.
                const bool isRig = family == Policy::Family::ConstructionRig;
                if (!Policy::AmmoTracksFamily(family) && !isRig)
                    continue;
                int32_t deployState = 0;
                if (ReadInt(reinterpret_cast<uintptr_t>(obj) + kCraftDeployState, deployState))
                {
                    // Craft: +0x228 is the deploy state (2 = deployed). Rig:
                    // the same word is the busy flag (building / working).
                    if (isRig)
                    {
                        if (deployState != 0)
                            continue;
                    }
                    else if (deployState == kDeployed)
                        continue;
                }
                int what = 0;
                float dx = 0.0f, dz = 0.0f;
                if (!ReadCurrentDest(obj, what, dx, dz) || what != kCmdGoToPosition)
                    continue;
                UnitTrack& track = UnitTrackFor(handle);
                float px = 0.0f, py = 0.0f, pz = 0.0f;
                const bool havePos = SafeReadObjectPosition(obj, px, py, pz);
                if (isRig && havePos)
                {
                    // Rigs carry no ammo, so the resupply pass never stamps
                    // them: keep their own move stamp here.
                    if (track.lastMoveMs == 0 ||
                        PPath::DistSq(px, pz, track.lastX, track.lastZ) > Policy::kResupplyMoveEpsilonSq)
                    {
                        track.lastX = px;
                        track.lastZ = pz;
                        track.lastMoveMs = now;
                    }
                }
                // 1.1.0.186: on the player's own team the orders the shim issued
                // (service walks) are re-routed at the AI's 6 s stall; the player's
                // manual move orders stay stock - no detour, no sidestep, so units
                // placed next to each other stay. 1.1.0.294: a manual order that has
                // not moved for kManualOrderStallMs (15 s) and is still 30 m+ from its
                // destination is rescued once (detour / re-plan), because the engine
                // does not model cliffs as blocked terrain and a group sent across a
                // ridge would push the wall forever.
                int moverTeam = 0, humanTeam = 0;
                bool manualOrder = false;
                bool humanTeamUnit = false;
                if (user && ReadInt(reinterpret_cast<uintptr_t>(user) + kObjectTeamOffset, humanTeam) &&
                    humanTeam != 0 &&
                    ReadInt(reinterpret_cast<uintptr_t>(obj) + kObjectTeamOffset, moverTeam) &&
                    moverTeam == humanTeam)
                {
                    const bool shimOrder = track.shimGoToMs != 0 &&
                                           (now - track.shimGoToMs) <= kShimGoToFreshMs &&
                                           PPath::DistSq(dx, dz, track.shimGoToX, track.shimGoToZ) <= 25.0f;
                    // 1.1.0.297: a destination the player gave stays "manual"
                    // even after our own detour resume re-issued it (the resume
                    // marks it as a shim Go To), so the terrain-only rule below
                    // holds for the whole trip.
                    const bool playerDest = track.playerDestMs != 0 &&
                                            PPath::DistSq(dx, dz, track.playerDestX, track.playerDestZ) <= 25.0f;
                    manualOrder = !shimOrder || playerDest;
                    if (manualOrder)
                    {
                        track.playerDestX = dx;
                        track.playerDestZ = dz;
                        track.playerDestMs = now;
                    }
                    humanTeamUnit = true;
                }
                if (manualOrder && havePos && PPath::DistSq(px, pz, dx, dz) <= 30.0f * 30.0f)
                    continue; // close to its spot: not a wall-stuck mover
                const unsigned long long stallMs = isRig ? static_cast<unsigned long long>(PPath::kRigStallMs)
                                                         : (manualOrder ? kManualOrderStallMs
                                                                        : static_cast<unsigned long long>(PPath::kPathStallMs));
                if (!PPath::PathStalled(track.lastMoveMs, now, stallMs))
                    continue;
                if (PathResumeFor(handle) != nullptr)
                    continue; // already detouring; the resume pass owns it
                if (!havePos)
                    continue;
                if (PPath::DistSq(px, pz, dx, dz) <= PPath::kArriveRadius * PPath::kArriveRadius)
                    continue; // practically on the spot
                if (!EnsureSetCommandWhereBound())
                    continue;
                if (manualOrder)
                {
                    // 1.1.0.297 (user 2026-12-31: "units are stopping and going
                    // when i send them out. when they stop they stay there"):
                    // the 1.1.0.294 AI-style rescue turned the player's move
                    // orders into a waypoint-hop dance - each hop ends the Go To,
                    // the unit stops, the resume re-issues it, it stalls again -
                    // and the last hop could leave it parked where the engine
                    // path ended. Manual orders go back to the engine's own
                    // steering; only a terrain wall on the straight line (the
                    // 1.1.0.295 probe) still gets a sideways waypoint.
                    if (g_FnFloorQuery != nullptr && havePos &&
                        g_PathTerrainCooldown.Ready(handle, now, kTerrainDetourCooldownMs))
                    {
                        float wx = 0.0f, wz = 0.0f, wallDist = 0.0f;
                        if (TerrainWallWaypoint(obj, px, py, pz, dx, dz, track.detourSide, wx, wz, wallDist))
                        {
                            const float target[3] = { wx, py, wz };
                            if (SafeSetCommandWhere(obj, kCmdGoToPosition, target, 1u))
                            {
                                g_PathTerrainCooldown.Note(handle, now);
                                PathResumeSet(handle, dx, dz, now + PPath::kDetourResumeMs);
                                if (InterlockedDecrement(&g_PathAwareLogBudget) >= 0)
                                    Log(L"[RTS] terrain detour handle=0x%08X side=%d -> (%.0f, %.0f) (wall at %.0f m) then dest(%.0f, %.0f)\n",
                                        handle, track.detourSide, static_cast<double>(wx), static_cast<double>(wz),
                                        static_cast<double>(wallDist), static_cast<double>(dx), static_cast<double>(dz));
                            }
                        }
                    }
                    continue;
                }
                PathObstacles set;
                BuildPathObstacles(obj, nullptr, set);
                // The blocker: the nearest obstacle touching the unit.
                int blocker = -1;
                float bestGap = 0.0f;
                for (int k = 0; k < set.count; ++k)
                {
                    const float gap = std::sqrt(PPath::DistSq(px, pz, set.items[k].x, set.items[k].z)) -
                                      (set.items[k].r + PPath::kCraftClearance);
                    if (gap > 6.0f)
                        continue;
                    if (blocker < 0 || gap < bestGap)
                    {
                        blocker = k;
                        bestGap = gap;
                    }
                }
                if (blocker < 0)
                {
                    // 1.1.0.187 rig lane: a friendly idle mobile unit standing on
                    // the rig -> site line is in the way long before the rig
                    // touches it; move it aside first.
                    if (isRig)
                    {
                        bool laneYielded = false;
                        for (int k = 0; k < set.count && !laneYielded; ++k)
                        {
                            const PPath::Obstacle& o = set.items[k];
                            if (!PPath::InLane(px, pz, dx, dz, o.x, o.z, o.r + PPath::kCraftClearance,
                                               PPath::kRigLaneAheadMax))
                                continue;
                            laneYielded = TryYieldBlocker(obj, user, px, pz, dx, dz, set, k, now);
                        }
                        if (laneYielded)
                        {
                            if (InterlockedDecrement(&g_PathAwareLogBudget) >= 0)
                                Log(L"[RTS] rig lane yield handle=0x%08X -> dest(%.0f, %.0f)\n", handle,
                                    static_cast<double>(dx), static_cast<double>(dz));
                            continue;
                        }
                    }
                    // 1.1.0.295: a terrain wall on the line to the destination ->
                    // sideways waypoint along it (then the detour resume brings the
                    // unit back; the engine's planner cannot go around a cliff).
                    if (g_FnFloorQuery != nullptr && havePos &&
                        g_PathTerrainCooldown.Ready(handle, now, kTerrainDetourCooldownMs))
                    {
                        float wx = 0.0f, wz = 0.0f, wallDist = 0.0f;
                        if (TerrainWallWaypoint(obj, px, py, pz, dx, dz, track.detourSide, wx, wz, wallDist))
                        {
                            const float target[3] = { wx, py, wz };
                            if (SafeSetCommandWhere(obj, kCmdGoToPosition, target, 1u))
                            {
                                g_PathTerrainCooldown.Note(handle, now);
                                PathResumeSet(handle, dx, dz, now + PPath::kDetourResumeMs);
                                if (InterlockedDecrement(&g_PathAwareLogBudget) >= 0)
                                    Log(L"[RTS] terrain detour handle=0x%08X side=%d -> (%.0f, %.0f) (wall at %.0f m) then dest(%.0f, %.0f)\n",
                                        handle, track.detourSide, static_cast<double>(wx), static_cast<double>(wz),
                                        static_cast<double>(wallDist), static_cast<double>(dx), static_cast<double>(dz));
                                continue;
                            }
                        }
                    }
                    // No obstacle at hand: the path itself is stale - re-issue
                    // the same destination so the engine re-plans it.
                    if (g_PathReplanCooldown.Ready(handle, now, kPathReplanCooldownMs))
                    {
                        // 1.1.0.296: the player's own team re-plans to the exact
                        // destination it was given (no clear-slot shift).
                        float rx = dx, rz = dz;
                        bool adjusted = false;
                        if (!humanTeamUnit)
                            ChooseOrderTarget(obj, px, pz, dx, dz, 6.0f, set, rx, rz, adjusted);
                        const float target[3] = { rx, py, rz };
                        if (SafeSetCommandWhere(obj, kCmdGoToPosition, target, 1u))
                        {
                            g_PathReplanCooldown.Note(handle, now);
                            if (InterlockedDecrement(&g_PathAwareLogBudget) >= 0)
                            {
                                if (isRig)
                                    Log(L"[RTS] rig re-plan handle=0x%08X (stalled, no blocker)\n", handle);
                                else
                                    Log(L"[RTS] path re-plan handle=0x%08X (stalled, no blocker)\n", handle);
                            }
                        }
                    }
                    continue;
                }
                if (!g_PathDetourCooldown.Ready(handle, now, kPathDetourCooldownMs))
                    continue;
                PPath::Candidate detour{};
                int usedSide = 0;
                const int firstSide = PPath::NextSide(track.detourSide);
                if (!PPath::ChooseDetour(px, pz, dx, dz, firstSide, set.items, set.count, detour, usedSide))
                    continue;
                const bool yielded = TryYieldBlocker(obj, user, px, pz, dx, dz, set, blocker, now);
                const float target[3] = { detour.x, py, detour.z };
                if (!SafeSetCommandWhere(obj, kCmdGoToPosition, target, 1u))
                    continue;
                track.detourSide = usedSide;
                g_PathDetourCooldown.Note(handle, now);
                PathResumeSet(handle, dx, dz, now + PPath::kDetourResumeMs);
                if (InterlockedDecrement(&g_PathAwareLogBudget) >= 0)
                {
                    if (isRig)
                        Log(L"[RTS] rig detour handle=0x%08X side=%d -> (%.0f, %.0f) then dest(%.0f, %.0f)%s\n",
                            handle, usedSide, static_cast<double>(detour.x), static_cast<double>(detour.z),
                            static_cast<double>(dx), static_cast<double>(dz),
                            yielded ? L" (blocker yielded)" : L"");
                    else
                        Log(L"[RTS] path detour handle=0x%08X side=%d -> (%.0f, %.0f) then dest(%.0f, %.0f)%s\n",
                            handle, usedSide, static_cast<double>(detour.x), static_cast<double>(detour.z),
                            static_cast<double>(dx), static_cast<double>(dz),
                            yielded ? L" (blocker yielded)" : L"");
                }
            }
        }

        void ScanIdleAlerts()
        {
            const bool idleOn = g_IdleAlertActive.load(std::memory_order_acquire);
            const bool ammoOn = g_AmmoAlertActive.load(std::memory_order_acquire);
            const bool scrapOn = g_ScrapAlertActive.load(std::memory_order_acquire);
            const bool resupplyOn = g_AutoResupplyActive.load(std::memory_order_acquire);
            const bool airborneOn = g_AirborneEngageActive.load(std::memory_order_acquire);
            const bool howitzerOn = g_HowitzerAutoFireActive.load(std::memory_order_acquire);
            const bool huntOn = g_HuntKeeperActive.load(std::memory_order_acquire);
            const bool buildRaidOn = g_HuntBuildingsActive.load(std::memory_order_acquire);
            const bool pilotOn = g_PilotOrdersActive.load(std::memory_order_acquire);
            const bool aiExpandOn = g_AiExpandActive.load(std::memory_order_acquire);
            if (!idleOn && !ammoOn && !scrapOn && !resupplyOn && !airborneOn && !howitzerOn && !huntOn &&
                !buildRaidOn && !aiExpandOn)
                return;
            const ULONGLONG now = GetTickCount64();
            if (now - g_IdleLastScanMs < kIdleScanIntervalMs)
                return;
            g_IdleLastScanMs = now;
            if (!WorldInteractive() || EditorActive())
                return;
            void* const user = UserObject();
            if (scrapOn)
                ScanScrapAlert(user, now);
            if (!idleOn && !ammoOn && !resupplyOn && !airborneOn && !howitzerOn && !huntOn && !buildRaidOn &&
                !pilotOn && !aiExpandOn)
                return;
            const size_t n = SnapshotObjects(g_ObjectScratch, kMaxObjects);
            if (n == 0)
                return;
            if (idleOn)
                g_IdleTracker.BeginPass();
            if (ammoOn)
                g_AmmoTracker.BeginPass();
            for (size_t i = 0; i < n; ++i)
            {
                void* const obj = g_ObjectScratch[i];
                uint32_t handle = 0;
                Policy::Family family = Policy::Family::None;
                if (!EvaluateOwnUnit(obj, user, handle, family))
                    continue;
                bool idle = false;
                int current = 0;
                int pending = 0;
                if (idleOn && Policy::IdleAlertTracksFamily(family) &&
                    ReadIdleState(obj, handle, family, idle, current, pending))
                {
                    const Policy::IdleObservation o = g_IdleTracker.Observe(handle, idle, now);
                    if ((o.first || o.changed) && InterlockedDecrement(&g_IdleStateLogBudget) >= 0)
                        Log(L"[RTS] idle state handle=0x%08X idle=%d what=%d/%d family=%hs\n", handle,
                            idle ? 1 : 0, current, pending, Policy::FamilyName(family));
                    if (o.alert)
                    {
                        SafePlaySound(kIdleAlertSound);
                        Log(L"[RTS] idle alert handle=0x%08X what=%d/%d\n", handle, current, pending);
                    }
                }
                int ammo = 0;
                int maxAmmo = 0;
                if (ammoOn && Policy::AmmoTracksFamily(family) && SafeGetValue(g_FnGetAmmo, obj, ammo) &&
                    SafeGetValue(g_FnMaxAmmo, obj, maxAmmo))
                {
                    const Policy::AmmoObservation o = g_AmmoTracker.Observe(handle, ammo, maxAmmo, now);
                    if (o.alert)
                    {
                        SafePlaySound(Policy::AmmoAlertSound(PlayerNation(user)));
                        if (InterlockedDecrement(&g_AlertLogBudget) >= 0)
                            Log(L"[RTS] ammo alert handle=0x%08X ammo=%d/%d\n", handle, ammo, maxAmmo);
                    }
                }
            }
            if (idleOn)
                g_IdleTracker.EndPass();
            if (ammoOn)
                g_AmmoTracker.EndPass();
            if (resupplyOn)
                ScanAutoResupply(n, user, now);
            if (airborneOn)
                ScanAirborneEngage(n, user, now);
            if (howitzerOn)
            {
                ScanDeployedHowitzers(n, user, now);
                ScanAiSiege(n, user, now);
            }
            if (huntOn)
                ScanHuntKeeper(n, user, now);
            if (buildRaidOn)
                ScanHuntBuildings(n, user, now);
            if (pilotOn)
                ScanPilotBehavior(n, user, now);
            if (resupplyOn)
                ScanPathAwareness(n, user, now); // layers 1-4 ride the resupply move stamps
            if (aiExpandOn)
            {
                ScanAiRichBuild(n, user, now);
                ScanAiRichUnits(n, user, now);
            }
        }

        // The console's own number-key consumer, entered in place of
        // `call 0x00595250` at 0x00594E6E (PathDisplay::Render). DrawMenuBar's
        // ladder reads mode_select[0..5] (HudFadeCommandInputs + 8) and, while
        // its menuMode (PathDisplay +0x6C) is 0, sets menuMode to the submenu
        // (keys 1/2/3/4/5/6 -> 1/2/4/3/5/6) and clears the byte; with a
        // submenu OPEN the ladder does not touch the bytes at all - which is
        // where the old tick-side mirror raced: pressing the build key with a
        // factory list open still found the byte set and ran SelectType for
        // the menu row ("building and pressing 1 in the factory menu selects
        // the turrets immediately", user 2026-12-16 p.m.). Run the mirror HERE
        // instead, deterministically before the ladder, and only on the ROOT
        // console (menuMode == 0) with the root panel and nothing selected:
        // the exact state where stock's ladder merely opens the submenu list
        // and selects nothing. The stock body then runs unchanged. The mirror
        // listens on all nine items (mode_select[0..8]): crafts 0..2 and the
        // producers 4..7 (recycler/factory/armory/constructor - user 2026-12-17:
        // the producer keys must reach the off-page copies too); items 3 and 8
        // fall through and no-op inside SelectCategoryFromSatellite.
        void __fastcall DrawMenuBarHook(void* self, void* /*edx*/)
        {
            if (self != nullptr && g_ControlPanelAddr != 0 &&
                IsSatelliteOverviewActive() && WorldInteractive() && !EditorActive())
            {
                int menuMode = -1;
                if (ReadInt(reinterpret_cast<uintptr_t>(self) + kMenuModeOffset, menuMode) && menuMode == 0)
                {
                    int currentItem = -2;
                    int selectNum = -1;
                    uint8_t keys[9] = {};
                    if (ReadInt(g_ControlPanelAddr + kCurrentItemOffset, currentItem) && currentItem == -1 &&
                        ReadInt(g_ControlPanelAddr + kSelectNumOffset, selectNum) && selectNum == 0 &&
                        g_CmdInputsBaseAddr != 0 &&
                        ReadBytes(g_CmdInputsBaseAddr + kModeSelectOffset, keys, sizeof(keys)))
                    {
                        static uint8_t s_prev[9] = {};
                        for (int i = 0; i < 9; ++i)
                        {
                            if (keys[i] != 0 && s_prev[i] == 0 && SelectCategoryFromSatellite(i))
                            {
                                if (InterlockedDecrement(&g_AlertLogBudget) >= 0)
                                    Log(L"[RTS] satellite category select %d\n", i);
                            }
                            s_prev[i] = keys[i];
                        }
                    }
                }
            }
            if (g_FnDrawMenuBar != nullptr)
                g_FnDrawMenuBar(self);
        }

        void DoHoldKey()
        {
            if (!HoldAvailableNow())
                return;
            const int held = HoldSelection();
            LogBudgeted(L"[RTS] Hold key: %d unit(s) holding\n", held);
        }

        // ---- keys ----------------------------------------------------------------

        bool EditorActive()
        {
            int flag = 1;
            if (!ReadInt(g_EditModeFlagAddr, flag))
                return true;
            return flag == 1;
        }

        bool WorldInteractive()
        {
            if (!SatelliteWorldIsLive() || !UserObject())
                return false;
            if (IsPauseMenuOpen())
                return false;
            const ShellUiState ui = ReadShellUiState();
            if (!ui.readable)
                return false;
            return !(ui.wrapperActive && ui.screenPresent && IsNonGameplayScreenType(ui.screenType));
        }

        bool SelectionHasOwnUnit()
        {
            uint32_t handles[Policy::kSelectCapacity];
            const int n = ReadSelection(handles);
            for (int i = 0; i < n; ++i)
            {
                if (IsPlayerTeam(SafeGetObj(handles[i])))
                    return true;
            }
            return false;
        }

        bool KeyActionActive(Policy::KeyId id)
        {
            switch (id)
            {
            case Policy::KeyId::RemoteTarget:
            case Policy::KeyId::BuildingCycle:
                return g_TargetActive.load(std::memory_order_acquire);
            case Policy::KeyId::AreaSelect:
                return g_AreaActive.load(std::memory_order_acquire);
            case Policy::KeyId::Hold:
                return g_HoldKeyActive.load(std::memory_order_acquire) && HoldAvailableNow();
            case Policy::KeyId::QuickFollowMe:
            case Policy::KeyId::QuickDefendMe:
            case Policy::KeyId::QuickAttackTarget:
            case Policy::KeyId::QuickStop:
                return g_QuickKeyActive.load(std::memory_order_acquire) && QuickAvailableNow();
            case Policy::KeyId::IdleUnit:
                return g_IdleKeyActive.load(std::memory_order_acquire);
            case Policy::KeyId::FollowCamera:
                return g_FollowActive.load(std::memory_order_acquire) && IsSatelliteOverviewActive();
            default:
                return false;
            }
        }

        // The rally key wins a shared key (it can be rebound after ours).
        bool IsRallyKey(const Policy::Key& key)
        {
            QuickSaveKeyPolicy::Chord rally;
            return QuickSaveKeyPolicy::ParseChord(RallyKeyText(), rally) && rally.vk == key.vk &&
                   rally.extended == key.extended;
        }

        // True when the message must be dropped.
        bool FilterKeyMessage(UINT msg, WPARAM wParam, LPARAM lParam)
        {
            if (msg != WM_KEYDOWN && msg != WM_KEYUP)
                return false;
            const unsigned vk = static_cast<unsigned>(wParam);
            bool anyMatch = false;
            for (const Policy::Key& key : g_Keys)
                anyMatch = anyMatch || key.vk == vk;
            if (!anyMatch)
                return false;

            Policy::KeyEvent event;
            event.msg = msg;
            event.vk = vk;
            event.lParam = static_cast<unsigned long long>(static_cast<unsigned long>(lParam));
            event.extended = (static_cast<unsigned long>(lParam) & (1UL << 24)) != 0;
            event.shift = GetKeyState(VK_SHIFT) < 0;
            event.ctrl = GetKeyState(VK_CONTROL) < 0;
            event.alt = GetKeyState(VK_MENU) < 0;
            const bool fresh = GetTickCount64() - g_LastTickMs.load(std::memory_order_relaxed) <= kTickFreshMs;

            bool swallow = false;
            for (int i = 0; i < Policy::kKeyCount; ++i)
            {
                const Policy::KeyId id = static_cast<Policy::KeyId>(i);
                if (g_Keys[i].vk != vk)
                    continue;
                bool gate = false;
                // Only a fresh keydown needs the (engine-reading) gate.
                if (msg == WM_KEYDOWN && (static_cast<unsigned long>(lParam) & (1UL << 30)) == 0)
                {
                    // A focused chat line or ally prompt owns the keyboard
                    // (HudVisibility::TextEditorFocused; unknown = focused).
                    gate = fresh && KeyActionActive(id) && !IsRallyKey(g_Keys[i]) && WorldInteractive() &&
                           !EditorActive() && !HudVisibility::TextEditorFocused();
                    if (gate && id == Policy::KeyId::RemoteTarget)
                        gate = SelectionHasOwnUnit();
                }
                const Policy::KeyDecision d = Policy::ClassifyKey(event, id, g_Keys[i], gate, g_Latch[i]);
                swallow = swallow || d.swallow;
                if (!d.act)
                    continue;
                switch (id)
                {
                case Policy::KeyId::RemoteTarget: g_PendingRemoteTarget.store(true); break;
                case Policy::KeyId::BuildingCycle: g_PendingBuilding.store(true); break;
                case Policy::KeyId::AreaSelect: g_PendingArea.store(d.shift ? 2 : 1); break;
                case Policy::KeyId::Hold: g_PendingHold.store(true); break;
                case Policy::KeyId::QuickFollowMe:
                case Policy::KeyId::QuickDefendMe:
                case Policy::KeyId::QuickAttackTarget:
                case Policy::KeyId::QuickStop:
                    g_PendingQuick.fetch_or(1u << i);
                    break;
                case Policy::KeyId::IdleUnit: g_PendingIdle.store(d.shift ? 2 : 1); break;
                case Policy::KeyId::FollowCamera: g_PendingFollow.store(true); break;
                default: break;
                }
            }
            return swallow;
        }

        LRESULT CALLBACK RtsWndProc(HWND h, UINT msg, WPARAM w, LPARAM l)
        {
            if (FilterKeyMessage(msg, w, l))
                return 0;
            return g_PrevWndProc ? CallWindowProcA(g_PrevWndProc, h, msg, w, l) : DefWindowProcA(h, msg, w, l);
        }

        BOOL WINAPI RtsPeekMessageA(LPMSG msg, HWND hwnd, UINT minFilter, UINT maxFilter, UINT remove)
        {
            for (;;)
            {
                const BOOL got =
                    g_RealPeekMessageA ? g_RealPeekMessageA(msg, hwnd, minFilter, maxFilter, remove) : FALSE;
                // Only a removed message can be dropped.
                if (!got || !msg || (remove & PM_REMOVE) == 0 ||
                    !FilterKeyMessage(msg->message, msg->wParam, msg->lParam))
                    return got;
            }
        }

        struct FindCtx
        {
            HWND found = nullptr;
        };

        BOOL CALLBACK FindGameWindowCb(HWND h, LPARAM context)
        {
            char title[256] = {};
            GetWindowTextA(h, title, sizeof(title));
            if (std::strstr(title, "Battlezone 98 Redux"))
            {
                reinterpret_cast<FindCtx*>(context)->found = h;
                return FALSE;
            }
            return TRUE;
        }

        // Both filters, as quicksave.cpp: the keyboard is drained by
        // PeekMessageA(PM_REMOVE) in FUN_00619be0 and also reaches the window
        // procedure; a key hidden from only one of them can still act.
        void EnsureKeyFilters()
        {
            if (!g_PeekAttempted)
            {
                g_PeekAttempted = true;
                const IatPatch::Result result =
                    IatPatch::PatchImportFromAnyDll(GetModuleHandleW(nullptr), "PeekMessageA",
                                                    reinterpret_cast<void*>(&RtsPeekMessageA),
                                                    reinterpret_cast<void**>(&g_RealPeekMessageA));
                if (result != IatPatch::Result::Patched)
                    Log(L"[RTS] PeekMessageA import not patched; a key queued behind another can reach the game\n");
            }
            if (g_Window || g_SubclassAttempted)
                return;
            FindCtx ctx;
            EnumThreadWindows(GetCurrentThreadId(), FindGameWindowCb, reinterpret_cast<LPARAM>(&ctx));
            if (!ctx.found)
                return;
            g_SubclassAttempted = true;
            SetLastError(ERROR_SUCCESS);
            const auto prev = reinterpret_cast<WNDPROC>(
                SetWindowLongPtrA(ctx.found, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&RtsWndProc)));
            if (!prev && GetLastError() != ERROR_SUCCESS)
            {
                Log(L"[RTS] could not subclass the game window (error=%lu)\n", GetLastError());
                return;
            }
            g_PrevWndProc = prev;
            g_Window = ctx.found;
            auto keyText = [](Policy::KeyId id) { return g_KeyText[static_cast<int>(id)].c_str(); };
            Log(L"[RTS] key filters on (target %hs, building %hs, area %hs, hold %hs, idle %hs, follow Shift+%hs)\n",
                keyText(Policy::KeyId::RemoteTarget), keyText(Policy::KeyId::BuildingCycle),
                keyText(Policy::KeyId::AreaSelect), keyText(Policy::KeyId::Hold), keyText(Policy::KeyId::IdleUnit),
                keyText(Policy::KeyId::FollowCamera));
        }

        // The QuickSave chords and rally key in force, for the clash checks.
        const char* CheckKey(Policy::KeyId id, const char* text, Policy::Key& out)
        {
            namespace QK = QuickSaveKeyPolicy;
            QK::Chords quick;
            QK::Chord parsed;
            if (QK::ParseChord(QuickSave::ChordText(true), parsed))
                quick.save = parsed;
            if (QK::ParseChord(QuickSave::ChordText(false), parsed))
                quick.load = parsed;
            Policy::Key rally{ 0x56, false };
            if (QK::ParseChord(RallyKeyText(), parsed))
                rally = { parsed.vk, parsed.extended };
            return Policy::CheckKeyText(id, text, g_Keys, rally, quick.save, quick.load, out);
        }

        void ResolveKeysFromConfig()
        {
            for (int i = 0; i < Policy::kKeyCount; ++i)
                g_Keys[i] = {};
            for (int i = 0; i < Policy::kKeyCount; ++i)
            {
                const Policy::KeyId id = static_cast<Policy::KeyId>(i);
                const Policy::KeyDef& def = Policy::GetKeyDef(id);
                std::string text;
                if (!TryGetUserConfigString("Gameplay", def.iniKey, text) || text.empty())
                    text = def.defaultText;
                Policy::Key key;
                if (const char* reason = CheckKey(id, text.c_str(), key))
                {
                    Log(L"[RTS] [Gameplay] %hs=\"%hs\" ignored (%hs); using %hs\n", def.iniKey, text.c_str(), reason,
                        def.defaultText);
                    text = def.defaultText;
                    if (CheckKey(id, text.c_str(), key) != nullptr)
                    {
                        Log(L"[RTS] default %hs for %hs is taken too; that action has no key\n", def.defaultText,
                            def.iniKey);
                        key = {};
                        text.clear();
                    }
                }
                g_Keys[i] = key;
                g_KeyText[i] = text;
                g_Latch[i] = {};
            }
        }

        // ---- install -------------------------------------------------------------

        // Redirects the E8 call at `site` to `target` when it still calls
        // `expectedCallee`. Returns the original callee on success, 0 else.
        // Install-time lines only; retries can hit the same refusal up to
        // kMaxInstallAttempts times, so they share a small budget of their own.
        volatile long g_InstallLogBudget = 12;

        // The target of the E8 call at `site`, 0 when there is none.
        uint32_t CallTarget(uint32_t site)
        {
            uint8_t call[5] = {};
            int32_t rel = 0;
            if (!ReadBytes(site, call, sizeof(call)) || call[0] != 0xE8)
                return 0;
            std::memcpy(&rel, call + 1, sizeof(rel));
            return site + 5 + static_cast<uint32_t>(rel);
        }

        // Writes `hook` into the vtable entry at `slotAddr` when it still holds
        // `stock` (the row's guard bytes pinned that value at bind). True once
        // the entry holds the hook.
        bool InstallVtableSlot(uintptr_t slotAddr, void* stock, void* hook, const wchar_t* label)
        {
            void* const current = ReadPtr(slotAddr);
            if (current == hook)
                return true;
            if (current != stock)
            {
                if (InterlockedDecrement(&g_InstallLogBudget) >= 0)
                    Log(L"[RTS] %ls slot 0x%08X holds 0x%08X, not 0x%08X; left stock\n", label,
                        static_cast<uint32_t>(slotAddr), static_cast<uint32_t>(reinterpret_cast<uintptr_t>(current)),
                        static_cast<uint32_t>(reinterpret_cast<uintptr_t>(stock)));
                return false;
            }
            const bool ok = WritePointerValue(slotAddr, hook);
            Log(L"[RTS] %ls slot 0x%08X %hs (was 0x%08X)\n", label, static_cast<uint32_t>(slotAddr),
                ok ? "hooked" : "write refused", static_cast<uint32_t>(reinterpret_cast<uintptr_t>(stock)));
            return ok;
        }

        uint32_t RedirectCall(uint32_t site, const void* target, uint32_t expectedCallee, const char* name)
        {
            uint8_t original[5] = {};
            if (!ReadBytes(site, original, sizeof(original)) || original[0] != 0xE8)
            {
                if (InterlockedDecrement(&g_InstallLogBudget) >= 0)
                    Log(L"[RTS] %hs: no call at 0x%08X; left stock\n", name, site);
                return 0;
            }
            int32_t rel = 0;
            std::memcpy(&rel, original + 1, sizeof(rel));
            const uint32_t callee = site + 5 + static_cast<uint32_t>(rel);
            if (callee != expectedCallee)
            {
                if (InterlockedDecrement(&g_InstallLogBudget) >= 0)
                    Log(L"[RTS] %hs: call at 0x%08X goes to 0x%08X, not 0x%08X; left stock\n", name, site, callee,
                        expectedCallee);
                return 0;
            }
            HookEngine::PatchDef patch;
            patch.address = site;
            patch.type = HookEngine::PatchType::REL32;
            patch.name = name;
            patch.verified = true;
            patch.expected_original.assign(original, original + sizeof(original));
            const int32_t newRel =
                static_cast<int32_t>(reinterpret_cast<uintptr_t>(target)) - static_cast<int32_t>(site + 5);
            patch.payload.assign(5, 0);
            patch.payload[0] = 0xE8;
            std::memcpy(patch.payload.data() + 1, &newRel, sizeof(newRel));
            if (!HookEngine::ApplyPatch(patch))
            {
                if (InterlockedDecrement(&g_InstallLogBudget) >= 0)
                    Log(L"[RTS] %hs: patch refused\n", name);
                return 0;
            }
            return callee;
        }

        bool InstallShared()
        {
            if (g_SharedReady)
                return true;
            if (reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr)) != 0x00400000)
                return false;
            const HookEngine::EngineRow rows[] = {
                { "ControlPanelGlobal", &g_ControlPanelAddr },
                { "ControlPanelVtable", &g_ControlPanelVtableAddr },
                { "GameObjectHandleGetObj", &g_GetObjAddr },
                // Guard: GameObject::GetModeList is `this + 0x1A4`.
                { "GameObjectGetModeList", &g_GetModeListAddr },
                { "InputEditModeFlag", &g_EditModeFlagAddr },
                { "HudFadeCommandInputs", &g_CmdInputsBaseAddr },
                { "HealthPowerupGivePower", &g_HealthGivePowerAddr },
                { "AmmoPowerupGivePower", &g_AmmoGivePowerAddr },
            };
            if (!HookEngine::BindEngineRows("RTS commands", rows))
                return false;
            g_ObjectListGlobal = HookEngine::ResolveNamedAddress("GameObject::objectList");
            if (g_GameObjectGetHandleAddr == 0 || !ControlPanelIdentityOk())
            {
                LogBudgeted(L"[RTS] GetHandle unresolved or ControlPanel identity failed; not installed\n");
                return false;
            }
            g_FnGetObj = reinterpret_cast<FnGetObj>(g_GetObjAddr);
            g_FnHealthGivePower = reinterpret_cast<FnGivePower>(g_HealthGivePowerAddr);
            g_FnAmmoGivePower = reinterpret_cast<FnGivePower>(g_AmmoGivePowerAddr);
            g_SharedReady = true;
            return true;
        }

        // Each part binds its rows once and remembers it: a redirected call
        // site no longer matches its row bytes, so a retry must not re-bind
        // it (offense_overflow.cpp InstallExtended). A retry only re-tries
        // the redirects that have not gone in yet.
        void InstallParts()
        {
#if defined(_M_IX86)
            static bool s_mergeBound = false;
            static bool s_pickBound = false;
            static bool s_dispatchBound = false;
            static bool s_broadcastBound = false;
            static bool s_holdMenuBound = false;
            static bool s_buildNavBound = false;
            static bool s_personBound = false;
            static bool s_selectBound = false;
            static bool s_towerBound = false;
            if (!s_mergeBound)
            {
                const HookEngine::EngineRow rows[] = {
                    { "ModeListIntersect", &g_IntersectAddr },
                    { "ControlPanelMergeModeListCall", &g_MergeRowAddr },
                };
                if (HookEngine::BindEngineRows("RTS smart menu merge", rows))
                {
                    s_mergeBound = true;
                    g_FnIntersect = reinterpret_cast<FnIntersect>(g_IntersectAddr);
                }
            }
            if (s_mergeBound && !g_MergeReady)
                g_MergeReady = RedirectCall(g_MergeRowAddr + kMergeCallOffset,
                                            reinterpret_cast<const void*>(&MergeHook), g_IntersectAddr,
                                            "ControlPanel::Render/ModeList merge (rts)") != 0;
            // The Hunt stamp needs one more site: MergeHook only
            // runs for the 2nd..nth selected unit, so a single selected APC
            // never got the entry. The pick computation both merge branches
            // fall into (Carrier::GetSelected of the merged list) runs for
            // every selection size, before the display rows are copied from
            // the list - stamp there. Bound separately on purpose: an older
            // patches.json without this row must not disable the merge rows
            // above (BindEngineRows is all or nothing).
            if (!s_pickBound)
            {
                const HookEngine::EngineRow rows[] = {
                    { "ControlPanelUnitMenuPickCall", &g_MergePickRowAddr },
                    { "CarrierGetSelected", &g_GetSelectedAddr },
                };
                if (HookEngine::BindEngineRows("RTS hunt buildings pick", rows))
                {
                    s_pickBound = true;
                    g_FnGetSelected = reinterpret_cast<FnGetSelected>(g_GetSelectedAddr);
                }
            }
            if (s_pickBound && !g_MergePickReady)
                g_MergePickReady = RedirectCall(g_MergePickRowAddr + kMergePickCallOffset,
                                                reinterpret_cast<const void*>(&MergePickHook), g_GetSelectedAddr,
                                                "ControlPanel::Render/pick selected (rts)") != 0;
            if (!s_dispatchBound)
            {
                const HookEngine::EngineRow rows[] = {
                    { "ControlPanelDispatchMode", &g_DispatchAddr },
                    { "ControlPanelDispatchModeCall", &g_DispatchRowAddr },
                };
                if (HookEngine::BindEngineRows("RTS smart menu dispatch", rows))
                {
                    s_dispatchBound = true;
                    g_FnDispatch = reinterpret_cast<FnDispatchMode>(g_DispatchAddr);
                }
            }
            if (s_dispatchBound && !g_DispatchReady)
                g_DispatchReady = RedirectCall(g_DispatchRowAddr + kDispatchCallOffset,
                                               reinterpret_cast<const void*>(&DispatchHook), g_DispatchAddr,
                                               "ControlPanel::Render/DispatchMode (rts)") != 0;
            if (!s_broadcastBound)
            {
                const HookEngine::EngineRow rows[] = {
                    { "ControlPanelBroadcastCommandObj", &g_BroadcastObjAddr },
                    { "ControlPanelDefendTargetBroadcastCall", &g_BroadcastRowAddr },
                    { "GameObjectSetCommandObj", &g_SetCommandObjAddr },
                };
                if (HookEngine::BindEngineRows("RTS smart menu Defend target", rows))
                {
                    s_broadcastBound = true;
                    g_FnBroadcastObj = reinterpret_cast<FnBroadcastObj>(g_BroadcastObjAddr);
                    g_FnSetCommandObj = reinterpret_cast<FnSetCommandObj>(g_SetCommandObjAddr);
                }
            }
            if (s_broadcastBound && !g_BroadcastReady)
                g_BroadcastReady = RedirectCall(g_BroadcastRowAddr + kBroadcastCallOffset,
                                                reinterpret_cast<const void*>(&BroadcastHook), g_BroadcastObjAddr,
                                                "ControlPanel::Render/Defend target (rts)") != 0;
            if (!g_TargetReady)
            {
                const HookEngine::EngineRow rows[] = {
                    { "GameObjectSetTarget", &g_SetTargetAddr },
                };
                if (HookEngine::BindEngineRows("RTS remote target", rows))
                {
                    g_FnSetTarget = reinterpret_cast<FnSetTarget>(g_SetTargetAddr);
                    g_TargetReady = g_ObjectListGlobal != 0;
                }
            }
            if (!g_AreaReady)
            {
                const HookEngine::EngineRow rows[] = {
                    { "ControlPanelSelectAdd", &g_SelectAddAddr },
                    { "ReticleGlobal", &g_ReticleAddr },
                };
                if (HookEngine::BindEngineRows("RTS area select", rows))
                {
                    g_FnSelectAdd = reinterpret_cast<FnSelectAdd>(g_SelectAddAddr);
                    g_AreaReady = g_ObjectListGlobal != 0;
                }
            }
            if (!g_HoldKeyReady)
            {
                const HookEngine::EngineRow rows[] = {
                    { "GameObjectSetCommand", &g_SetCommandAddr },
                };
                if (HookEngine::BindEngineRows("RTS hold", rows))
                {
                    g_FnSetCommand = reinterpret_cast<FnSetCommand>(g_SetCommandAddr);
                    g_HoldKeyReady = true;
                }
            }
            if (!g_FnEnemyP)
            {
                const HookEngine::EngineRow rows[] = {
                    { "GameObjectEnemyP", &g_EnemyPAddr },
                };
                if (HookEngine::BindEngineRows("RTS quick attack", rows))
                    g_FnEnemyP = reinterpret_cast<FnEnemyP>(g_EnemyPAddr);
            }
            if (g_HoldKeyReady && !s_holdMenuBound)
            {
                const HookEngine::EngineRow rows[] = {
                    { "ControlPanelDefendClickSoundCall", &g_DefendClickRowAddr },
                    { "ControlPanelModeLabelLocalizeCall", &g_LabelRowAddr },
                    { "UiLocalize", &g_LocalizeAddr },
                    { "ControlPanelSelectNone", &g_SelectNoneAddr },
                };
                const uint32_t sound = HookEngine::ResolveNamedAddress("PlayGlobalSound");
                if (sound != 0 && HookEngine::BindEngineRows("RTS Shift+Defend hold", rows))
                {
                    s_holdMenuBound = true;
                    g_PlaySoundAddr = sound;
                    g_FnPlaySound = reinterpret_cast<FnPlaySound>(sound);
                    g_FnLocalize = reinterpret_cast<FnLocalize>(g_LocalizeAddr);
                    g_FnSelectNone = reinterpret_cast<FnSelectNone>(g_SelectNoneAddr);
                    g_DefendClickResumeAddr = g_DefendClickRowAddr + kDefendClickResumeOffset;
                }
            }
            if (s_holdMenuBound)
            {
                // The label first: a click that holds without its label
                // would surprise; a label without the click is never set.
                if (!g_LabelReady)
                    g_LabelReady = RedirectCall(g_LabelRowAddr + kLabelCallOffset,
                                                reinterpret_cast<const void*>(&ModeLabelThunk), g_LocalizeAddr,
                                                "ControlPanel::Render/mode label (rts)") != 0;
                if (g_LabelReady && !g_HoldClickReady)
                    g_HoldClickReady = RedirectCall(g_DefendClickRowAddr + kDefendClickCallOffset,
                                                    reinterpret_cast<const void*>(&DefendClickThunk),
                                                    g_PlaySoundAddr, "ControlPanel::Render/Defend click (rts)") != 0;
            }
            if (!s_buildNavBound)
            {
                const HookEngine::EngineRow rows[] = {
                    { "ControlPanelNavPickBroadcastCall", &g_NavPickRowAddr },
                    { "ControlPanelBroadcastCommandObj", &g_NavBroadcastObjAddr },
                    { "GameObjectSetCommandObj", &g_NavSetCommandObjAddr },
                    { "GameObjectSetCommandWhere", &g_NavSetCommandWhereAddr },
                    { "ControlPanelSelectNone", &g_NavSelectNoneAddr },
                    { "ConstructionRigVtable", &g_RigVtableAddr },
                    { "ConstructionRigGetCommandPos", &g_RigGetCommandAddr },
                };
                if (HookEngine::BindEngineRows("RTS Build at Nav", rows))
                {
                    if (VtableTypeNameMatches(g_RigVtableAddr, ".?AVConstructionRig@@"))
                    {
                        s_buildNavBound = true;
                        g_FnNavBroadcastObj = reinterpret_cast<FnBroadcastObj>(g_NavBroadcastObjAddr);
                        g_FnNavSetCommandObj = reinterpret_cast<FnSetCommandObj>(g_NavSetCommandObjAddr);
                        g_FnNavSetCommandWhere = reinterpret_cast<FnSetCommandWhere>(g_NavSetCommandWhereAddr);
                        g_FnNavSelectNone = reinterpret_cast<FnSelectNone>(g_NavSelectNoneAddr);
                        g_FnRigGetCommand = reinterpret_cast<FnRigGetCommand>(g_RigGetCommandAddr);
                    }
                    else
                    {
                        g_RigVtableAddr = 0;
                        LogBudgeted(L"[RTS] ConstructionRigVtable RTTI mismatch; Build at Nav not installed\n");
                    }
                }
            }
            // The label (above) is the visible half; without it the click
            // would build under a "Go To Nav" entry. SelectNone goes in
            // before the pick so a refused pick can always keep the selection.
            if (s_buildNavBound && g_LabelReady)
            {
                if (!g_NavSelectNoneReady)
                    g_NavSelectNoneReady =
                        RedirectCall(g_NavPickRowAddr + kNavPickSelectNoneOffset,
                                     reinterpret_cast<const void*>(&NavPickSelectNoneHook), g_NavSelectNoneAddr,
                                     "ControlPanel::Render/nav pick SelectNone (rts)") != 0;
                if (g_NavSelectNoneReady && !g_NavPickReady)
                    g_NavPickReady = RedirectCall(g_NavPickRowAddr + kNavPickCallOffset,
                                                  reinterpret_cast<const void*>(&NavPickHook), g_NavBroadcastObjAddr,
                                                  "ControlPanel::Render/nav pick (rts)") != 0;
            }
            if (!g_FollowReady)
            {
                // OverView_SetObject(handle) is `GetObj(handle); mov ecx,
                // <overView>; call OverView::SetObject`. Its bytes pin both
                // the global OverView (imm32 at +0x11) and the callee (E8 at
                // +0x15), which must be the separately guarded SetObject row.
                const HookEngine::EngineRow rows[] = {
                    { "OverViewSetObjectByHandle", &g_OverViewSetObjectRowAddr },
                    { "OverViewSetObject", &g_OverViewSetObjectAddr },
                };
                if (HookEngine::BindEngineRows("RTS follow camera", rows))
                {
                    uint8_t site[0x1A] = {};
                    if (ReadBytes(g_OverViewSetObjectRowAddr, site, sizeof(site)) && site[0x10] == 0xB9 &&
                        site[0x15] == 0xE8)
                    {
                        uint32_t overview = 0;
                        int32_t rel = 0;
                        std::memcpy(&overview, site + 0x11, sizeof(overview));
                        std::memcpy(&rel, site + 0x16, sizeof(rel));
                        const uint32_t callee = g_OverViewSetObjectRowAddr + 0x1A + static_cast<uint32_t>(rel);
                        if (callee == g_OverViewSetObjectAddr && overview != 0)
                        {
                            g_OverViewAddr = overview;
                            g_FnOverViewSetObject = reinterpret_cast<FnOverViewSetObject>(g_OverViewSetObjectAddr);
                            g_FollowReady = true;
                        }
                        else if (InterlockedDecrement(&g_InstallLogBudget) >= 0)
                        {
                            Log(L"[RTS] follow camera: wrapper calls 0x%08X, not 0x%08X; left stock\n", callee,
                                g_OverViewSetObjectAddr);
                        }
                    }
                }
            }
            // The two object-click GetCommand calls (reticle and satellite),
            // shared by person and gun tower orders.
            // The satellite row binds on its own: it is an optional extra, so a
            // mismatch there never takes the reticle (and person orders) down.
            static bool s_overViewBound = false;
            if (!s_selectBound)
            {
                const HookEngine::EngineRow rows[] = {
                    { "PersonOrdersReticleGetCommandCall", &g_PersonReticleRowAddr },
                };
                s_selectBound = HookEngine::BindEngineRows("RTS reticle select call", rows);
            }
            if (s_selectBound && !s_overViewBound)
            {
                const HookEngine::EngineRow rows[] = {
                    { "PersonOrdersOverViewGetCommandCall", &g_OverViewSelectRowAddr },
                };
                s_overViewBound = HookEngine::BindEngineRows("RTS satellite select call", rows);
            }
            if (s_selectBound)
            {
                // The callees come from the call bytes the rows just guarded.
                if (!g_PersonReticleReady)
                {
                    const uint32_t site = g_PersonReticleRowAddr + kPersonReticleCallOffset;
                    const uint32_t callee = CallTarget(site);
                    if (callee != 0)
                    {
                        g_FnObjectAimGetCommand = reinterpret_cast<FnObjectAimGetCommand>(callee);
                        g_PersonReticleReady =
                            RedirectCall(site, reinterpret_cast<const void*>(&SelectGetCommandHook), callee,
                                         "Reticle::Simulate/GetCommand (rts select)") != 0;
                    }
                }
                // Same callee as the reticle call, so one original serves both.
                if (g_PersonReticleReady && s_overViewBound && !g_OverViewSelectReady)
                {
                    const uint32_t site = g_OverViewSelectRowAddr + kOverViewSelectCallOffset;
                    const uint32_t callee = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(g_FnObjectAimGetCommand));
                    g_OverViewSelectReady =
                        RedirectCall(site, reinterpret_cast<const void*>(&SelectGetCommandHook), callee,
                                     "OverView click/GetCommand (rts select)") != 0;
                }
            }
            // Satellite drag-box slot gate (ControlPanel::SelectArea): same
            // shape as the click redirect above, on its own row.
            static bool s_boxSlotBound = false;
            if (!s_boxSlotBound)
            {
                const HookEngine::EngineRow rows[] = {
                    { "ControlPanelSelectAreaSlotCall", &g_BoxSlotRowAddr },
                };
                s_boxSlotBound = HookEngine::BindEngineRows("RTS area select box slot call", rows);
            }
            if (s_boxSlotBound && !g_BoxSlotReady)
            {
                const uint32_t site = g_BoxSlotRowAddr + kBoxSlotCallOffset;
                const uint32_t callee = CallTarget(site);
                if (callee != 0)
                {
                    g_FnBoxSlotGetter = reinterpret_cast<FnGetValue>(callee);
                    g_BoxSlotReady =
                        RedirectCall(site, reinterpret_cast<const void*>(&BoxAreaSlotHook), callee,
                                     "ControlPanel::SelectArea slot gate (rts area select)") != 0;
                }
            }
            // Console menu keys (PathDisplay::DrawMenuBar): the satellite
            // category mirror runs inside the console's own consumer.
            static bool s_menuBarBound = false;
            if (!s_menuBarBound)
            {
                const HookEngine::EngineRow rows[] = {
                    { "PathDisplayDrawMenuBarCall", &g_DrawMenuBarRowAddr },
                };
                s_menuBarBound = HookEngine::BindEngineRows("RTS console menu keys", rows);
            }
            if (s_menuBarBound && !g_DrawMenuBarReady)
            {
                const uint32_t site = g_DrawMenuBarRowAddr + kDrawMenuBarCallOffset;
                const uint32_t callee = CallTarget(site);
                if (callee != 0)
                {
                    g_FnDrawMenuBar = reinterpret_cast<FnThisVoid>(callee);
                    g_DrawMenuBarReady =
                        RedirectCall(site, reinterpret_cast<const void*>(&DrawMenuBarHook), callee,
                                     "PathDisplay::DrawMenuBar (rts console keys)") != 0;
                }
            }
            if (!s_personBound)
            {
                const HookEngine::EngineRow rows[] = {
                    { "PersonVtable", &g_PersonVtableAddr },
                    { "GameObjectDeselect", &g_PersonEmptyFnAddr },
                    { "PersonOrdersDoWaitGetEmptyVehicleCall", &g_PersonDoWaitRowAddr },
                };
                if (HookEngine::BindEngineRows("RTS person orders", rows))
                {
                    if (VtableTypeNameMatches(g_PersonVtableAddr, ".?AVPerson@@"))
                    {
                        s_personBound = true;
                    }
                    else
                    {
                        g_PersonVtableAddr = 0;
                        LogBudgeted(L"[RTS] PersonVtable RTTI mismatch; person orders not installed\n");
                    }
                }
            }
            if (s_personBound)
            {
                if (!g_PersonDoWaitReady)
                {
                    const uint32_t site = g_PersonDoWaitRowAddr + kPersonDoWaitCallOffset;
                    const uint32_t callee = CallTarget(site);
                    if (callee != 0)
                    {
                        g_FnGetEmptyVehicle = reinterpret_cast<FnGetEmptyVehicle>(callee);
                        g_PersonDoWaitReady =
                            RedirectCall(site, reinterpret_cast<const void*>(&PersonDoWaitGetEmptyVehicleHook), callee,
                                         "PersonProcess::DoWait/GetEmptyVehicle (rts person orders)") != 0;
                    }
                }
                if (!g_PersonMenuReady)
                {
                    const uintptr_t slotAddr = g_PersonVtableAddr + kUpdateModeListSlot * sizeof(void*);
                    void* const current = ReadPtr(slotAddr);
                    void* const hook = reinterpret_cast<void*>(&PersonUpdateModeListHook);
                    if (current == reinterpret_cast<void*>(static_cast<uintptr_t>(g_PersonEmptyFnAddr)))
                    {
                        g_FnPersonUpdateModeList = reinterpret_cast<FnThisVoid>(g_PersonEmptyFnAddr);
                        g_PersonMenuReady = WritePointerValue(slotAddr, hook);
                        Log(L"[RTS] person orders: Person UpdateModeList slot 0x%08X %hs (was 0x%08X)\n",
                            static_cast<uint32_t>(slotAddr), g_PersonMenuReady ? "hooked" : "write refused",
                            g_PersonEmptyFnAddr);
                    }
                    else if (current != hook && InterlockedDecrement(&g_InstallLogBudget) >= 0)
                    {
                        Log(L"[RTS] person orders: Person slot 0x%08X holds 0x%08X, not 0x%08X; left stock\n",
                            static_cast<uint32_t>(slotAddr),
                            static_cast<uint32_t>(reinterpret_cast<uintptr_t>(current)), g_PersonEmptyFnAddr);
                    }
                }
            }
            if (!s_towerBound)
            {
                const HookEngine::EngineRow rows[] = {
                    { "TurretCraftVtable", &g_TowerVtableAddr },
                    { "TurretCraftGetCommandSlot", &g_TowerGetCommandSlotAddr },
                    { "TurretCraftCanCommandSlot", &g_TowerCanCommandSlotAddr },
                    { "CraftGetCommand", &g_TowerCraftGetCommandAddr },
                    { "TurretCraftSimulatePowerTest", &g_TowerPowerTestAddr },
                };
                if (HookEngine::BindEngineRows("RTS gun tower orders", rows))
                {
                    // The slot rows must be the vtable's slots 13 and 14.
                    const bool slotsMatch =
                        g_TowerGetCommandSlotAddr == g_TowerVtableAddr + kObjectGetCommandSlot * sizeof(void*) &&
                        g_TowerCanCommandSlotAddr == g_TowerVtableAddr + kCanCommandSlot * sizeof(void*);
                    if (slotsMatch && VtableTypeNameMatches(g_TowerVtableAddr, ".?AVTurretCraft@@"))
                    {
                        s_towerBound = true;
                        g_FnCraftGetCommand = reinterpret_cast<FnObjectAimGetCommand>(g_TowerCraftGetCommandAddr);
                        // The guard bytes pinned the stock entries; keep them as the originals.
                        g_FnTowerGetCommand =
                            reinterpret_cast<FnObjectAimGetCommand>(ReadPtr(g_TowerGetCommandSlotAddr));
                        g_FnTowerCanCommand = reinterpret_cast<FnCanCommand>(ReadPtr(g_TowerCanCommandSlotAddr));
                        if (!g_FnTowerGetCommand || !g_FnTowerCanCommand)
                            s_towerBound = false;
                    }
                    else
                    {
                        g_TowerVtableAddr = 0;
                        LogBudgeted(L"[RTS] TurretCraftVtable RTTI or slot mismatch; gun tower orders not installed\n");
                    }
                }
            }
            if (s_towerBound)
            {
                if (!g_TowerCanCommandReady)
                    g_TowerCanCommandReady =
                        InstallVtableSlot(g_TowerCanCommandSlotAddr, reinterpret_cast<void*>(g_FnTowerCanCommand),
                                          reinterpret_cast<void*>(&TowerCanCommandHook),
                                          L"gun tower orders: TurretCraft CanCommand");
                if (!g_TowerGetCommandReady)
                    g_TowerGetCommandReady =
                        InstallVtableSlot(g_TowerGetCommandSlotAddr, reinterpret_cast<void*>(g_FnTowerGetCommand),
                                          reinterpret_cast<void*>(&TowerGetCommandHook),
                                          L"gun tower orders: TurretCraft GetCommand");
            }
            if (!g_IdleReady)
            {
                const HookEngine::EngineRow rows[] = {
                    { "ControlPanelSelectAdd", &g_IdleSelectAddAddr },
                    { "ControlPanelSelectNone", &g_IdleSelectNoneAddr },
                };
                const uint32_t sound = HookEngine::ResolveNamedAddress("PlayGlobalSound");
                if (sound != 0 && HookEngine::BindEngineRows("RTS idle units", rows))
                {
                    // The same engine functions the other parts bind.
                    g_FnSelectAdd = reinterpret_cast<FnSelectAdd>(g_IdleSelectAddAddr);
                    g_FnSelectNone = reinterpret_cast<FnSelectNone>(g_IdleSelectNoneAddr);
                    g_FnPlaySound = reinterpret_cast<FnPlaySound>(sound);
                    g_IdleReady = g_ObjectListGlobal != 0;
                }
            }
            // One bind attempt once the sound row and object list are known:
            // a getter row that fails its guard bytes fails every retry, and
            // each retry would cost the resolver's wait and an [ADDR] log line.
            static bool s_alertsFailLogged = false;
            if (!g_AlertsReady && !s_alertsFailLogged &&
                HookEngine::ResolveNamedAddress("PlayGlobalSound") != 0 && g_ObjectListGlobal != 0)
            {
                // Signatures as contextual_hud.cpp calls them: HudFadeGetTeam
                // cdecl, the rest thiscall with no stack arguments.
                const HookEngine::EngineRow rows[] = {
                    { "HudFadeGetAmmo", &g_AlertGetAmmoAddr },
                    { "HudFadeMaxAmmo", &g_AlertMaxAmmoAddr },
                    { "HudFadeGetTeam", &g_AlertGetTeamAddr },
                    { "HudFadeGetScrap", &g_AlertGetScrapAddr },
                    { "HudFadeGetMaxScrap", &g_AlertGetMaxScrapAddr },
                    { "HudFadeHealth", &g_AlertGetHealthAddr },
                    { "HudFadeMaxHealth", &g_AlertMaxHealthAddr },
                };
                const uint32_t sound = HookEngine::ResolveNamedAddress("PlayGlobalSound");
                if (sound != 0 && g_ObjectListGlobal != 0 &&
                    HookEngine::BindEngineRows("RTS ammo/scrap alerts", rows))
                {
                    g_FnGetAmmo = reinterpret_cast<FnGetValue>(g_AlertGetAmmoAddr);
                    g_FnMaxAmmo = reinterpret_cast<FnGetValue>(g_AlertMaxAmmoAddr);
                    g_FnGetTeam = reinterpret_cast<FnGetLocalTeam>(g_AlertGetTeamAddr);
                    g_FnGetScrap = reinterpret_cast<FnGetValue>(g_AlertGetScrapAddr);
                    g_FnGetMaxScrap = reinterpret_cast<FnGetValue>(g_AlertGetMaxScrapAddr);
                    g_FnGetHealth = reinterpret_cast<FnGetFloat>(g_AlertGetHealthAddr);
                    g_FnMaxHealth = reinterpret_cast<FnGetFloat>(g_AlertMaxHealthAddr);
                    g_FnPlaySound = reinterpret_cast<FnPlaySound>(sound); // the same function idle binds
                    g_AlertsReady = true;
                }
                else if (!s_alertsFailLogged)
                {
                    s_alertsFailLogged = true;
                    Log(L"[RTS] ammo/scrap alerts: getter rows did not bind; RtsAmmoAlert, RtsScrapFullAlert "
                        L"disabled\n");
                }
            }
            // Airborne engagement resolves its own two names once the alerts
            // part is up (both ride the same pass and gate).
            if (g_AlertsReady && g_FnFloorQuery == nullptr)
            {
                g_FnFloorQuery =
                    reinterpret_cast<FnFloorQuery>(HookEngine::ResolveNamedAddress("Terrain::FloorQuery"));
                g_FnIsAlly = reinterpret_cast<FnIsAlly>(HookEngine::ResolveNamedAddress("RtsPowerIsAlly"));
                Log(L"[RTS] airborne engage: floor query %hs, ally test %hs\n",
                    g_FnFloorQuery ? "bound" : "unresolved", g_FnIsAlly ? "bound" : "unresolved");
            }
#endif
        }

        bool SmartMenuPartsReady()
        {
            return g_SharedReady && g_MergeReady && g_DispatchReady && g_BroadcastReady;
        }

        bool SmartRepairPartsReady()
        {
            return g_SharedReady && g_MergeReady && g_DispatchReady;
        }

        void MarkParts()
        {
            struct Mark
            {
                const char* key;
                bool ready;
                const char* reason;
            };
            const Mark marks[] = {
                { "RtsRemoteTarget", g_SharedReady && g_TargetReady,
                  "Unavailable: Remote Target did not hook on this game build (see openshim.log)." },
                { "RtsSmartCommandMenu", SmartMenuPartsReady(),
                  "Unavailable: the mixed-selection menu did not hook on this game build (see openshim.log)." },
                { "RtsSmartRepairReload", SmartRepairPartsReady(),
                  "Unavailable: smart Repair/Reload did not hook on this game build (see openshim.log)." },
                { "RtsAreaSelect", g_SharedReady && g_AreaReady,
                  "Unavailable: Area Select did not hook on this game build (see openshim.log)." },
                { "RtsHold", HoldHooksReady(),
                  "Unavailable: Hold did not hook on this game build (see openshim.log)." },
                { "RtsBuildAtNav", BuildNavPartsReady(),
                  "Unavailable: Build at Nav did not hook on this game build (see openshim.log)." },
                { "RtsIdleUnitAlert", g_SharedReady && g_IdleReady,
                  "Unavailable: the idle unit alert did not hook on this game build (see openshim.log)." },
                { "RtsAmmoAlert", g_SharedReady && g_AlertsReady,
                  "Unavailable: the ammo alert did not hook on this game build (see openshim.log)." },
                { "RtsScrapFullAlert", g_SharedReady && g_AlertsReady,
                  "Unavailable: the scrap full alert did not hook on this game build (see openshim.log)." },
                { "RtsAutoResupply", g_SharedReady && g_AlertsReady,
                  "Unavailable: auto resupply did not hook on this game build (see openshim.log)." },
                { "RtsFollowCamera", g_SharedReady && g_FollowReady,
                  "Unavailable: Satellite Follow did not hook on this game build (see openshim.log)." },
                { "RtsQuickCommands", QuickHooksReady(),
                  "Unavailable: Quick Commands did not hook on this game build (see openshim.log)." },
                { "RtsPersonOrders", PersonHooksReady(),
                  "Unavailable: Person Orders did not hook on this game build (see openshim.log)." },
                { "RtsGunTowerOrders", TowerHooksReady(),
                  "Unavailable: Gun Tower Orders did not hook on this game build (see openshim.log)." },
            };
            for (const Mark& m : marks)
            {
                if (m.ready)
                    ClearOptionHookFailed(m.key);
                else
                    MarkOptionHookFailed(m.key, m.reason);
            }
        }

        bool ReadBoolOption(const char* key, bool fallback)
        {
            bool value = fallback;
            return TryGetUserConfigBool("Gameplay", key, value) ? value : fallback;
        }
    }

    void ReloadRtsCommandsConfig()
    {
        g_TargetEnabled = ReadBoolOption("RtsRemoteTarget", false);
        g_SmartMenuEnabled = ReadBoolOption("RtsSmartCommandMenu", false);
        g_SmartRepairEnabled = ReadBoolOption("RtsSmartRepairReload", false);
        g_AreaEnabled = ReadBoolOption("RtsAreaSelect", false);
        g_BuildNavEnabled = ReadBoolOption("RtsBuildAtNav", false);
        g_IdleAlertEnabled = ReadBoolOption("RtsIdleUnitAlert", false);
        g_AmmoAlertEnabled = ReadBoolOption("RtsAmmoAlert", false);
        g_ScrapAlertEnabled = ReadBoolOption("RtsScrapFullAlert", false);
        std::string resupply;
        g_AutoResupplyLevel.store(0, std::memory_order_release);
        if (TryGetUserConfigString("Gameplay", "RtsAutoResupply", resupply) && !resupply.empty())
            g_AutoResupplyLevel.store(Policy::ClampAutoResupplyLevel(std::atoi(resupply.c_str())),
                                      std::memory_order_release);
        g_FollowEnabled = ReadBoolOption("RtsFollowCamera", false);
        g_QuickEnabled = ReadBoolOption("RtsQuickCommands", false);
        g_PersonOrdersEnabled = ReadBoolOption("RtsPersonOrders", false);
        g_GunTowerOrdersEnabled = ReadBoolOption("RtsGunTowerOrders", false);
        // Default ON: the user asked for this fix directly (2026-12-16); set
        // [Gameplay] RtsAirborneEngage = 0 to turn it off.
        g_AirborneEngageEnabled = ReadBoolOption("RtsAirborneEngage", true);
        // Default ON: direct user ask (2026-12-20): pilots that drop from an
        // APC keep attacking; with no target, or a dry rifle, they walk back
        // to the base (recycler first) instead of standing in the field.
        g_PilotOrdersEnabled = ReadBoolOption("RtsPilotOrders", true);
        // Default ON too: same direct user ask (2026-12-16 night).
        g_HowitzerAutoFireEnabled = ReadBoolOption("RtsHowitzerAutoFire", true);
        // Default ON: direct user ask (2026-12-16 night, hunt must persist).
        g_HuntKeeperEnabled = ReadBoolOption("RtsHuntKeeper", true);
        // Default ON: direct user ask (2026-12-17: "add a hunt option for
        // APC's to look for buildings in the map... option 7 like the others").
        g_HuntBuildingsEnabled = ReadBoolOption("RtsHuntBuildings", true);
        // 1.1.0.193 (user): AI expansion build orders for aiCore (full mode)
        // teams - rides the AI commander switch ([Gameplay] AiCommander).
        // 1.1.0.312: same absent-key default as the commander itself (on,
        // 1.1.0.311): a clean install had no AiCommander key and this read
        // kept expansion/sortie/wave gated off while [AICOMM] logged on.
        g_AiExpandEnabled = ReadBoolOption("AiCommander", true);
        std::string hold;
        g_HoldMode = Policy::kHoldOff;
        if (TryGetUserConfigString("Gameplay", "RtsHold", hold) && !hold.empty())
            g_HoldMode = Policy::ClampHoldMode(std::atoi(hold.c_str()));
        ResolveKeysFromConfig();
        if (!g_ConfigRead)
            Log(L"[RTS] Baseline RtsRemoteTarget=%hs RtsSmartCommandMenu=%hs RtsSmartRepairReload=%hs "
                L"RtsAreaSelect=%hs RtsHold=%d RtsBuildAtNav=%hs RtsIdleUnitAlert=%hs RtsAmmoAlert=%hs "
                L"RtsScrapFullAlert=%hs RtsAutoResupply=%d RtsFollowCamera=%hs RtsPersonOrders=%hs RtsGunTowerOrders=%hs "
                L"RtsAirborneEngage=%hs RtsHowitzerAutoFire=%hs RtsPilotOrders=%hs "
                L"RtsHuntKeeper=%hs RtsHuntBuildings=%hs\n",
                g_TargetEnabled ? "yes" : "no", g_SmartMenuEnabled ? "yes" : "no", g_SmartRepairEnabled ? "yes" : "no",
                g_AreaEnabled ? "yes" : "no", g_HoldMode, g_BuildNavEnabled ? "yes" : "no",
                g_IdleAlertEnabled ? "yes" : "no", g_AmmoAlertEnabled ? "yes" : "no",
                g_ScrapAlertEnabled ? "yes" : "no", g_AutoResupplyLevel.load(std::memory_order_relaxed),
                g_FollowEnabled ? "yes" : "no",
                g_PersonOrdersEnabled ? "yes" : "no", g_GunTowerOrdersEnabled ? "yes" : "no",
                g_AirborneEngageEnabled ? "yes" : "no", g_HowitzerAutoFireEnabled ? "yes" : "no",
                g_PilotOrdersEnabled ? "yes" : "no",
                g_HuntKeeperEnabled ? "yes" : "no", g_HuntBuildingsEnabled ? "yes" : "no");
        g_ConfigRead = true;
        RefreshRtsCommandsState();
    }

    // Patch thread, from InstallAiTuningHooksIfPossible; retried until every
    // part binds or kMaxInstallAttempts passes have run.
    void InstallRtsCommandsIfPossible()
    {
        static bool s_done = false;
        static int s_attempts = 0;
        if (s_done)
            return;
        if (!g_ConfigRead)
            ReloadRtsCommandsConfig();
        ++s_attempts;
        if (InstallShared())
            InstallParts();
        MarkParts();
        const bool all = SmartMenuPartsReady() && g_TargetReady && g_AreaReady && HoldHooksReady() &&
                         g_HoldClickReady && g_LabelReady && BuildNavPartsReady() && g_IdleReady && g_AlertsReady &&
                         g_FollowReady && g_BoxSlotReady && g_DrawMenuBarReady;
        if (all || s_attempts >= kMaxInstallAttempts)
        {
            s_done = true;
            Log(L"[RTS] install %hs after %d attempt(s): merge %hs, hunt stamp %hs, dispatch %hs, Defend target %hs, target %hs, "
                L"area %hs, hold %hs, Shift+Defend click %hs, label %hs, Build at Nav %hs, idle %hs, ammo/scrap alerts %hs, "
                L"follow %hs, drag box %hs, menu keys %hs, person orders %hs, gun tower orders %hs\n",
                all ? "complete" : "gave up", s_attempts, g_MergeReady ? "yes" : "no",
                g_MergePickReady ? "yes" : "no", g_DispatchReady ? "yes" : "no",
                g_BroadcastReady ? "yes" : "no", g_TargetReady ? "yes" : "no", g_AreaReady ? "yes" : "no",
                HoldHooksReady() ? "yes" : "no", g_HoldClickReady ? "yes" : "no", g_LabelReady ? "yes" : "no",
                BuildNavPartsReady() ? "yes" : "no", g_IdleReady ? "yes" : "no", g_AlertsReady ? "yes" : "no",
                g_FollowReady ? "yes" : "no", g_BoxSlotReady ? "yes" : "no", g_DrawMenuBarReady ? "yes" : "no",
                PersonHooksReady() ? "yes" : "no",
                TowerHooksReady() ? "yes" : "no");
            // Person and gun tower orders are optional and off by default, so
            // they are not part of `all`: a build whose rows fail does not
            // hold the other parts in retries.
            if (!PersonHooksReady())
                Log(L"[RTS] person orders: hooks did not bind (menu %hs, reticle %hs, satellite %hs, seat search %hs); "
                    L"RtsPersonOrders stays off\n",
                    g_PersonMenuReady ? "yes" : "no", g_PersonReticleReady ? "yes" : "no",
                    g_OverViewSelectReady ? "yes" : "no", g_PersonDoWaitReady ? "yes" : "no");
            if (!g_OverViewSelectReady)
                Log(L"[RTS] satellite select click did not hook; persons and gun towers select from the reticle only\n");
            if (!TowerHooksReady())
                Log(L"[RTS] gun tower orders: hooks did not bind (reticle %hs, satellite %hs, CanCommand %hs, "
                    L"GetCommand %hs); RtsGunTowerOrders stays off\n",
                    g_PersonReticleReady ? "yes" : "no", g_OverViewSelectReady ? "yes" : "no",
                    g_TowerCanCommandReady ? "yes" : "no", g_TowerGetCommandReady ? "yes" : "no");
        }
        RefreshRtsCommandsState();
    }

    // The menu, target and area parts run in every session: they only pick
    // which selected units receive a stock order, through the stock calls.
    // Build at Nav too: it orders only local rigs, with the stock BUILD call
    // the human drop uses (multiplayer UNVERIFIED live, Docs/RTS_COMMANDS.md).
    // Hold uses the single-player native hold, so its parts stand down online.
    void RefreshRtsCommandsState()
    {
        unsigned smart = 0;
        if (g_SmartMenuEnabled && SmartMenuPartsReady())
            smart |= Policy::kSmartCommandMenu;
        if (g_SmartRepairEnabled && SmartRepairPartsReady())
            smart |= Policy::kSmartRepairReload;
        g_SmartMask.store(smart, std::memory_order_release);
        g_TargetActive.store(g_TargetEnabled && g_SharedReady && g_TargetReady, std::memory_order_release);
        g_AreaActive.store(g_AreaEnabled && g_SharedReady && g_AreaReady, std::memory_order_release);
        g_BuildNavActive.store(g_BuildNavEnabled && BuildNavPartsReady(), std::memory_order_release);
        g_IdleKeyActive.store(g_SharedReady && g_IdleReady, std::memory_order_release);
        // A local camera move on the player's own units: no session gate.
        g_FollowActive.store(g_FollowEnabled && g_SharedReady && g_FollowReady, std::memory_order_release);
        const bool idleAlert = g_IdleAlertEnabled && g_SharedReady && g_IdleReady;
        // This runs every 250 ms from the MP gate reconcile: clear the table only
        // when the alert turns off, so an old table cannot alert later.
        if (g_IdleAlertActive.exchange(idleAlert, std::memory_order_acq_rel) && !idleAlert)
            g_IdleResetPending.store(true, std::memory_order_release);
        const bool ammoAlert = g_AmmoAlertEnabled && g_SharedReady && g_AlertsReady;
        if (g_AmmoAlertActive.exchange(ammoAlert, std::memory_order_acq_rel) && !ammoAlert)
            g_AmmoResetPending.store(true, std::memory_order_release);
        const bool scrapAlert = g_ScrapAlertEnabled && g_SharedReady && g_AlertsReady;
        if (g_ScrapAlertActive.exchange(scrapAlert, std::memory_order_acq_rel) && !scrapAlert)
            g_ScrapResetPending.store(true, std::memory_order_release);
        const bool sp = IsSinglePlayerSession();
        const bool holdKey = Policy::HoldAvailable(g_HoldMode != Policy::kHoldOff, HoldHooksReady(), sp);
        g_HoldKeyActive.store(holdKey, std::memory_order_release);
        g_QuickKeyActive.store(Policy::QuickCommandsAvailable(g_QuickEnabled, QuickHooksReady(), sp),
                               std::memory_order_release);
        // Change-only decision line: the option and the single-player gate.
        static volatile long s_quickState = -1;
        const long quickState = (g_QuickEnabled ? 1 : 0) | (sp ? 2 : 0);
        if (InterlockedExchange(&s_quickState, quickState) != quickState)
            Log(L"[RTS] quick commands enabled=%d sp=%d\n", g_QuickEnabled ? 1 : 0, sp ? 1 : 0);
        const bool personOrders = Policy::PersonOrdersAvailable(g_PersonOrdersEnabled, PersonHooksReady(), sp);
        g_PersonOrdersActive.store(personOrders, std::memory_order_release);
        static volatile long s_personState = -1;
        const long personState = (g_PersonOrdersEnabled ? 1 : 0) | (sp ? 2 : 0) | (PersonHooksReady() ? 4 : 0);
        if (InterlockedExchange(&s_personState, personState) != personState)
            Log(L"[RTS] person orders enabled=%d sp=%d hooks=%d active=%d\n", g_PersonOrdersEnabled ? 1 : 0,
                sp ? 1 : 0, PersonHooksReady() ? 1 : 0, personOrders ? 1 : 0);
        const bool towerOrders = Policy::GunTowerOrdersAvailable(g_GunTowerOrdersEnabled, TowerHooksReady(), sp);
        g_GunTowerOrdersActive.store(towerOrders, std::memory_order_release);
        static volatile long s_towerState = -1;
        const long towerState = (g_GunTowerOrdersEnabled ? 1 : 0) | (sp ? 2 : 0) | (TowerHooksReady() ? 4 : 0);
        if (InterlockedExchange(&s_towerState, towerState) != towerState)
            Log(L"[RTS] gun tower orders enabled=%d sp=%d hooks=%d active=%d\n", g_GunTowerOrdersEnabled ? 1 : 0,
                sp ? 1 : 0, TowerHooksReady() ? 1 : 0, towerOrders ? 1 : 0);
        const bool resupply =
            Policy::AutoResupplyAvailable(g_AutoResupplyLevel.load(std::memory_order_acquire) > 0,
                                           g_SharedReady && g_AlertsReady, sp);
        if (g_AutoResupplyActive.exchange(resupply, std::memory_order_acq_rel) && !resupply)
            g_ResupplyResetPending.store(true, std::memory_order_release);
        const bool airborneEngage = g_AirborneEngageEnabled && g_SharedReady && g_AlertsReady && sp;
        g_AirborneEngageActive.store(airborneEngage, std::memory_order_release);
        const bool howitzerFire = g_HowitzerAutoFireEnabled && g_SharedReady && g_AlertsReady && sp;
        g_HowitzerAutoFireActive.store(howitzerFire, std::memory_order_release);
        const bool huntKeep = g_HuntKeeperEnabled && g_SharedReady && g_AlertsReady && sp;
        g_HuntKeeperActive.store(huntKeep, std::memory_order_release);
        const bool pilotOrders = g_PilotOrdersEnabled && g_SharedReady && g_AlertsReady && sp;
        g_PilotOrdersActive.store(pilotOrders, std::memory_order_release);
        const bool buildRaid = g_HuntBuildingsEnabled && g_SharedReady && g_AlertsReady && sp;
        g_HuntBuildingsActive.store(buildRaid, std::memory_order_release);
        const bool aiExpand = g_AiExpandEnabled && g_SharedReady && g_AlertsReady && sp;
        g_AiExpandActive.store(aiExpand, std::memory_order_release);
        static volatile long s_airborneState = -1;
        const long airborneState = (g_AirborneEngageEnabled ? 1 : 0) | (sp ? 2 : 0) |
                                   ((g_SharedReady && g_AlertsReady) ? 4 : 0);
        if (InterlockedExchange(&s_airborneState, airborneState) != airborneState)
            Log(L"[RTS] airborne engage enabled=%d sp=%d hooks=%d active=%d\n", g_AirborneEngageEnabled ? 1 : 0,
                sp ? 1 : 0, (g_SharedReady && g_AlertsReady) ? 1 : 0, airborneEngage ? 1 : 0);
        static volatile long s_resupplyState = -1;
        const long resupplyState = (g_AutoResupplyLevel.load(std::memory_order_acquire) & 0xF) | (sp ? 0x10 : 0) |
                                    ((g_SharedReady && g_AlertsReady) ? 0x20 : 0) | (resupply ? 0x40 : 0);
        if (InterlockedExchange(&s_resupplyState, resupplyState) != resupplyState)
            Log(L"[RTS] auto resupply level=%d sp=%d hooks=%d active=%d\n",
                g_AutoResupplyLevel.load(std::memory_order_acquire), sp ? 1 : 0,
                (g_SharedReady && g_AlertsReady) ? 1 : 0, resupply ? 1 : 0);        g_HoldMenuActive.store(holdKey && g_HoldMode == Policy::kHoldKeyAndShiftMenu && g_HoldClickReady &&
                                   g_LabelReady,
                               std::memory_order_release);
    }

    // Frame/game thread (beside TickOffenseOverflow, inside the world
    // render-queue hook): installs the key filters once a feature with a key
    // is on. The queued key actions change the selection, the player's
    // target and unit orders (SelectAdd calls the object's OnSelect), so they
    // run from the scene-mutation drain at frameStarted, outside the
    // traversal; only while that drain is not installed do they run here,
    // the pre-drain behaviour every other feature keeps.
    void TickRtsCommands()
    {
        const bool anyKey = g_TargetActive.load(std::memory_order_acquire) ||
                            g_AreaActive.load(std::memory_order_acquire) ||
                            g_HoldKeyActive.load(std::memory_order_acquire) ||
                            g_QuickKeyActive.load(std::memory_order_acquire) ||
                            g_IdleKeyActive.load(std::memory_order_acquire) ||
                            g_IdleAlertActive.load(std::memory_order_acquire) ||
                            g_AmmoAlertActive.load(std::memory_order_acquire) ||
                            g_ScrapAlertActive.load(std::memory_order_acquire) ||
                            g_AutoResupplyActive.load(std::memory_order_acquire) ||
                            g_FollowActive.load(std::memory_order_acquire);
        if (!anyKey)
            return;
        g_LastTickMs.store(GetTickCount64(), std::memory_order_relaxed);
        EnsureKeyFilters();
        if (!InsideRenderQueueHookWithDeferral())
            RunRtsCommandsPendingActions();
    }

    // RunDeferredSceneMutations (bzr_hooks.cpp), or the tick above when the
    // drain is not installed: runs the actions the key filter queued.
    void RunRtsCommandsPendingActions() noexcept
    {
        try
        {
            if (g_PendingRemoteTarget.exchange(false))
                DoRemoteTarget();
            if (g_PendingBuilding.exchange(false))
                DoBuildingCycle();
            if (const int area = g_PendingArea.exchange(0))
                DoAreaSelect(area == 2);
            if (g_PendingHold.exchange(false))
                DoHoldKey();
            if (const unsigned quick = g_PendingQuick.exchange(0))
            {
                for (int i = 0; i < Policy::kKeyCount; ++i)
                {
                    if ((quick >> i) & 1u)
                        DoQuickCommand(static_cast<Policy::KeyId>(i));
                }
            }
            if (const int idle = g_PendingIdle.exchange(0))
                DoIdleSelect(idle == 2);
            if (g_IdleResetPending.exchange(false))
            {
                g_IdleTracker.Clear();
                std::memset(g_ScavStateCache, 0, sizeof(g_ScavStateCache));
            }
            if (g_IdlePickResetPending.exchange(false))
                g_LastIdlePick = 0;
            if (g_AmmoResetPending.exchange(false))
                g_AmmoTracker.Clear();
            if (g_ResupplyResetPending.exchange(false))
            {
                g_ResupplyCooldown.Clear();
                g_PathResumeCount = 0;
                g_PathDetourCooldown.Clear();
                g_PathYieldCooldown.Clear();
                g_PathReplanCooldown.Clear();
            }
            if (g_ScrapResetPending.exchange(false))
                g_ScrapDetector.Clear();
            if (g_FollowResetPending.exchange(false))
                g_FollowHandle = 0;
            if (g_PendingFollow.exchange(false))
                DoFollowKey();
            TickFollowCamera();
            ScanIdleAlerts();
        }
        catch (...)
        {
            LogBudgeted(L"[RTS] a queued key action threw; dropped\n");
        }
    }

    // Mission end/load: drop queued actions.
    void ResetRtsCommands()
    {
        g_PendingRemoteTarget.store(false);
        g_PendingBuilding.store(false);
        g_PendingArea.store(0);
        g_PendingHold.store(false);
        g_PendingQuick.store(0);
        g_PendingIdle.store(0);
        g_PendingFollow.store(false);
        g_FollowResetPending.store(true); // the drain thread drops the follow
        g_IdleResetPending.store(true); // the drain thread clears the table
        g_IdlePickResetPending.store(true);
        g_AmmoResetPending.store(true); // a new mission's first observation is silent
        g_ScrapResetPending.store(true);
        g_ResupplyResetPending.store(true); // cooldowns start fresh each mission
        g_IdleStateLogBudget = 300;
        g_AlertLogBudget = 300;
        g_ResupplyLogBudget = 300;
        g_ScavStateLogBudget = 300;
        g_LogBudget = 48;
        g_PersonLogBudget = 64;
        ResetPersonTouched();
        RefreshRtsCommandsState();
    }

    // Game thread: the order queue's idle test (rts_order_queue.cpp), the same
    // record reads as the idle features (current and pending `what` both
    // none, select or stop).
    bool RtsCommandsUnitIdle(void* obj)
    {
        int current = 0;
        int pending = 0;
        const uintptr_t base = reinterpret_cast<uintptr_t>(obj);
        return obj &&
               ReadInt(base + RtsPlacement::kCurrentRecordOffset + RtsPlacement::kRecordWhatOffset, current) &&
               ReadInt(base + RtsPlacement::kPendingRecordOffset + RtsPlacement::kRecordWhatOffset, pending) &&
               Policy::IsIdle(current, pending);
    }

    bool RtsCommandsHelpersReady()
    {
        return g_SharedReady;
    }

    bool RtsCommandsWorldActive()
    {
        return g_SharedReady && WorldInteractive() && !EditorActive();
    }

    // 1.1.0.261 (user 2026-12-27: "the constructor is building on a plateau
    // where nobody can reach ... add the old building restrictions where it
    // turns red where they can build for AI only"): Lua BuildAt(handle, odf,
    // pos) is what aiCore's ConstructorManager uses to place buildings. The
    // engine path (0x005CC6E0) sets the drop matrix and issues CMD_BUILD
    // straight away - it never runs the player's hover check, so an AI rig can
    // be told to build anywhere (a mesa top, inside walls). For an AI team's
    // ConstructionRig this gate runs that same check the player's ghost runs
    // (ConstructionRig::GetCommand 0x49D230 -> CanBuildHere 0x466E50, blocked
    // cells / slope variance / building overlap, plus our strict power test)
    // and refuses the order when it answers anything but CMD_DROPOFF (8).
    // Player-team rigs, non-rig producers (armory/factory BuildAt) and a busy
    // rig (GetCommand answers 0 while [rig+0x228] != 0) pass through
    // untouched. aiCore counts the BuildAt as attempted; its ConstructorManager
    // then fails the job and picks another site.
    bool RtsAiBuildSiteAllowed(uint32_t handle, const char* odf, uint32_t targetPtr)
    {
        if (!handle || !odf || !targetPtr)
            return true;
        void* const obj = SafeGetObj(handle);
        if (!obj)
            return true;
        __try
        {
            if (IsPlayerTeam(obj))
                return true;
            char rigOdf[24] = {};
            if (!TryGetCraftOdfName(obj, rigOdf, sizeof(rigOdf)) || std::strstr(rigOdf, "cnst") == nullptr)
                return true;
            float pos[3] = { 0.0f, 0.0f, 0.0f };
            if (!ReadBytes(targetPtr, pos, sizeof(pos)))
                return true;
            static uintptr_t s_findClass = 0;
            if (!s_findClass)
            {
                uint32_t findClass = 0;
                const HookEngine::EngineRow guardRows[] = {
                    { "GameObjectClassFindByName", &findClass },
                };
                if (HookEngine::BindEngineRows("RTS AI build guard", guardRows) && findClass != 0)
                    s_findClass = findClass;
            }
            if (!s_findClass)
                return true;
            typedef void* (__cdecl* FnFindClassByName)(const char*);
            void* cls = nullptr;
            __try
            {
                cls = reinterpret_cast<FnFindClassByName>(s_findClass)(odf);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                cls = nullptr;
            }
            if (!cls)
                return true;
            const uintptr_t base = reinterpret_cast<uintptr_t>(obj);
            int busy = 1;
            if (!ReadInt(base + kRigBusyOffset, busy) || busy != 0)
                return true;
            const uintptr_t rigModeList = base + 0x1A4;
            int selSaved = -1;
            int slotOld = 0;
            int dropOld = 0;
            bool slotWritten = false;
            bool selWritten = false;
            bool dropWritten = false;
            int slot = -1;
            const int clsInt = static_cast<int>(reinterpret_cast<uintptr_t>(cls));
            for (int i = 0; i < 11; ++i)
            {
                int v = 0;
                if (ReadInt(rigModeList + static_cast<uintptr_t>(i) * 4, v) && v == clsInt)
                {
                    slot = i;
                    break;
                }
            }
            if (slot < 0)
            {
                slot = 10;
                slotWritten = ReadInt(rigModeList + 40, slotOld) && WriteBytes(rigModeList + 40, &clsInt, sizeof(clsInt));
            }
            if (ReadInt(rigModeList + 0x30, selSaved))
                selWritten = WriteBytes(rigModeList + 0x30, &slot, sizeof(slot));
            dropWritten = ReadInt(base + kRigDropClassOffset, dropOld) &&
                          WriteBytes(base + kRigDropClassOffset, &clsInt, sizeof(clsInt));
            int result = 0;
            SuppressRtsGhostRecord(true);
            const bool queried = SafeRigGetCommand(obj, pos, result);
            SuppressRtsGhostRecord(false);
            if (queried)
                result = FilterRtsPowerPlacement(obj, result);
            if (selWritten && selSaved >= 0)
                WriteBytes(rigModeList + 0x30, &selSaved, sizeof(selSaved));
            if (slotWritten)
                WriteBytes(rigModeList + 40, &slotOld, sizeof(slotOld));
            if (dropWritten)
                WriteBytes(base + kRigDropClassOffset, &dropOld, sizeof(dropOld));
            if (!queried || result == Policy::kCmdDropoff)
                return true;
            int team = 0;
            ReadInt(base + kGameObjectActualTeamOffset, team);
            static ULONGLONG s_lastLogMs = 0;
            const ULONGLONG nowMs = GetTickCount64();
            if (s_lastLogMs == 0 || nowMs - s_lastLogMs >= 5000)
            {
                s_lastLogMs = nowMs;
                Log(L"[RTS] ai build guard: refused %hs at (%.0f, %.0f) team %d (GetCommand %d) - the placement check answers red there\n",
                    odf, static_cast<double>(pos[0]), static_cast<double>(pos[2]), team, result);
            }
            return false;
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            return true;
        }
    }

    // Game thread (the build ghost tick): the first selected commandable
    // rig with a building picked, while Build at Nav is active.
    bool RtsBuildAtNavPickedRig(void*& rig, uint32_t& buildClass)
    {
        rig = nullptr;
        buildClass = 0;
        if (!g_BuildNavActive.load(std::memory_order_acquire))
            return false;
        uint32_t handles[Policy::kSelectCapacity];
        const int n = ReadSelection(handles);
        for (int i = 0; i < n; ++i)
        {
            void* const obj = SafeGetObj(handles[i]);
            Policy::RigPick pick;
            if (!obj || !SafeCanCommand(obj) || !ReadRigPick(obj, pick))
                continue;
            const uint32_t cls = Policy::PickedBuildClass(pick);
            if (cls != 0)
            {
                rig = obj;
                buildClass = cls;
                return true;
            }
        }
        return false;
    }

    const char* RtsCommandActionTakingChord(const QuickSaveKeyPolicy::Chord& chord)
    {
        const Policy::KeyId id =
            Policy::ActionTakingChord(g_Keys, chord.vk, chord.extended, chord.shift, chord.ctrl, chord.alt);
        return id == Policy::KeyId::Count ? nullptr : Policy::GetKeyDef(id).displayText;
    }

    const char* RtsCommandActionUsingKey(unsigned vk, bool extended)
    {
        const Policy::KeyId id = Policy::ActionUsingKey(g_Keys, vk, extended);
        return id == Policy::KeyId::Count ? nullptr : Policy::GetKeyDef(id).displayText;
    }

    int RtsCommandKeyCount()
    {
        return Policy::kKeyCount;
    }

    const char* RtsCommandKeyText(int index)
    {
        return index >= 0 && index < Policy::kKeyCount ? g_KeyText[index].c_str() : "";
    }

    const char* SetRtsCommandKeyText(int index, const char* text)
    {
        if (index < 0 || index >= Policy::kKeyCount || !text)
            return "unknown action";
        const Policy::KeyId id = static_cast<Policy::KeyId>(index);
        if (text[0] == '\0')
        {
            // Rollback of a binding that had no key (its default was taken).
            g_Keys[index] = {};
            g_KeyText[index].clear();
            g_Latch[index] = {};
            Log(L"[RTS] %hs unbound\n", Policy::GetKeyDef(id).iniKey);
            return nullptr;
        }
        Policy::Key key;
        if (const char* reason = CheckKey(id, text, key))
            return reason;
        g_Keys[index] = key;
        g_KeyText[index] = text;
        g_Latch[index] = {};
        Log(L"[RTS] %hs rebound to %hs\n", Policy::GetKeyDef(id).iniKey, text);
        return nullptr;
    }
}
