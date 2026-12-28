#include "skirmish.h"

#include "bzr_hooks_internal.h"
#include "engine_globals.h"
#include "global_cr_assets.h"
#include "hook_engine.h"
#include "openshim_layout.h"
#include "scene_mutation_drain.h"
#include "shim_log.h"

#include <Windows.h>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <string>

// Native skirmish, phase 0 (issue #1227,
// reverse_engineering/notes/skirmish_phase0_re_20261207.md).
//
// A stock strategy map (multst*.bzn, class MultSTMission) runs offline: the
// stock mission already builds the player's craft at a spawn point. This
// adds what the stock networked Init would have added and what an AI
// opponent needs: a Recycler and scrap for team 1 and for the AI team (at
// the spawn point farthest from the player), the AI team's AIP, and the end
// of the mission when one side has lost every Recycler and Factory.
//
// Everything runs on the frame thread: object creation from the frameStarted
// drain (RunDeferred), or the world render tick when no drain is installed.
// Off unless [Skirmish] Enabled = 1; single player only.

namespace BZROpenShim
{
    namespace Skirmish
    {
        namespace
        {
            constexpr char kComponent[] = "SKIRMISH";
            constexpr char kKillSwitch[] = "OPENSHIM_DISABLE_SKIRMISH";

            // GameObject / GameObjectClass layout (mru_class.cpp has the evidence).
            constexpr size_t kObjObj76 = 0xF4;
            constexpr size_t kObjClass = 0xF8;
            constexpr size_t kObjTeam = 0x174;
            constexpr size_t kObj76Matrix = 0x20;
            constexpr size_t kMatrixBytes = 0x40;
            constexpr size_t kMatrixPosit = 0x28;   // doubles x, y, z
            constexpr size_t kClassOdfName = 0x30;  // char[8], may be unterminated
            // GameObjectClass sig, set by each class constructor (RecyclerClass
            // 'RCYC', FactoryClass 'FACT'; auto_group_policy.h IsProducerClassSig).
            constexpr size_t kClassSig = 0x14;
            constexpr uint32_t kSigRecycler = 0x52435943u;  // 'RCYC'
            constexpr uint32_t kSigFactory = 0x46414354u;   // 'FACT'
            constexpr size_t kOdfNameMax = 8;

            constexpr int kPlayerTeam = 1;
            constexpr ULONGLONG kTickMs = 500;
            // Seconds after the spawn before a side may lose (both producers
            // must have been seen first, or kNeverSeenMs must have passed).
            constexpr ULONGLONG kEndGraceMs = 10000;
            // A side with no producer this long after the spawn (its Recycler
            // failed to build) counts as having had one, so the game can end.
            constexpr ULONGLONG kNeverSeenMs = 60000;
            // Seconds between the last producer dying and the end screen, as
            // stock missions pass GetTime() + 5.
            constexpr float kEndDelaySeconds = 5.0f;

            using FnFindClassByName = void* (__cdecl*)(const char*);
            using FnBuild = void* (__thiscall*)(void*, const void*, int, int, int, void*);
            using FnAiMissionGetCurrent = void* (__cdecl*)();
            using FnAiMissionAdd = void (__thiscall*)(void*, void*);
            using FnSetScrap = void (__cdecl*)(int, int);
            using FnSetAip = void (__cdecl*)(const char*, int);
            using FnEndMission = void (__thiscall*)(void*, float, const char*);
            using FnGetGameTime = float (__cdecl*)();
            using FnAddObjective = void (__cdecl*)(const char*, uint32_t, float, const char*);
            // Terrain::FloorQuery: terrain plus object floors below y + 1, as
            // stock HoverCraft::Simulate and Lua GetFloorHeightAndNormal use it.
            struct FloorNormal { float x, y, z; };
            using FnFloorQuery = void (__cdecl*)(int ignore, double x, double y, double z, float* floorY,
                                                 FloorNormal* normal, int* floorObject);
            using FnSetAiControl = void (__cdecl*)(int, bool);
            using FnSetPilot = void (__cdecl*)(int, int);
            // PlayerShip swap: GameObject::SetAsUser (thiscall, no args) and
            // the native mission RemoveObject(Handle) stock Lua calls.
            using FnSetAsUser = void (__thiscall*)(void*);
            using FnRemoveObject = void (__cdecl*)(uint32_t);
            // MultSTMission vtable slot 1 (LuaMission Load 0x0050A060), thiscall
            // ret 4. Its EAX result is the load verdict: RtimeClass::Load quits
            // with "failed to load game files" when it is false.
            using FnMissionLoad = uint32_t (__thiscall*)(void*, void*);
            // AI class registry (RE note, Phase 0d). AddObjectClass(cls, maker):
            // registers a class and walks its build tree; maker 0 for a root;
            // a class already registered is a no-op.
            using FnAiAddObjectClass = void (__cdecl*)(void*, void*);
            // The tail of AI init that runs after the registry is built
            // (0x006A2500) and assigns type ids (Units_Init). cdecl void(void).
            using FnAiInitTail = void (__cdecl*)();

            struct Config
            {
                bool enabled = false;
                int aiTeam = 2;
                int startScrap = 40;
                char playerRecycler[16] = "avrecy";
                char aiRecycler[16] = "svrecy";
                char aiPlan[16] = "auto";
                // Empty: keep the craft the map gives the player.
                char playerShip[16] = "";
                // [Skirmish] AiMode: who runs the AI team. aip = native plan only;
                // units = plan builds, CR's aiCore manages the units; full = aiCore
                // does everything and no plan is set. units/full need CR.
                enum class AiMode { Aip, Units, Full } aiMode = AiMode::Units;
                // [Skirmish] AiDifficulty / Ai2Difficulty: 0..4, -1 = game
                // difficulty (resolved live via EngineGlobals::GameDifficulty
                // at both spawn and score time). CR's aiCore reads the same
                // keys; here they scale the AI's start scrap and pick the
                // commander profile.
                int aiDifficulty = -1;
                // [Skirmish] Ai2/Ai3/Ai4: extra AI teams (second, third and
                // fourth). off, ally (with the player) or enemy (allied with
                // the first AI, against the player). 1.1.0.150: an array of
                // slots; a slot needs a free spawn point (the map's pspwn_1
                // count: player + first AI + one per slot).
                enum class Ai2 { Off, Ally, Enemy };
                // 1.1.0.156: [Skirmish] Ai1: the first AI's team number. The
                // player is team 1; an AI whose team is 1 is the player's ally,
                // same-team AIs are allies, every other team is hostile.
                int aiGroup = 2;
                // 1.1.0.158: [Skirmish] PlayerTeam: the player's team number
                // (default 1). Same number = ally; any other team is hostile.
                int playerGroup = 1;
                // 1.1.0.159: [Skirmish] ShareResources pooled scrap and pilots
                // together. 1.1.0.191 (user): split into ShareScrap and
                // SharePilots; the legacy ShareResources key is still read as
                // the default for both when the new keys are absent.
                bool shareScrap = true;
                bool sharePilots = true;
                // 1.1.0.166 (user): SKIRMISH 'AI build delay' - an AI team waits
                // that many seconds between builds (0 = off; steps of 10 in the
                // screen). The player's team is never delayed.
                int aiBuildDelay = 0;
                static constexpr int kExtraAiSlots = 3;
                struct ExtraAi
                {
                    int group = 0;  // 1.1.0.156: team number; 0 = off
                    int team = 0;   // engine team id (3, 4, 5)
                    char recycler[16] = "cvrecy";
                    int difficulty = -1;
                    // 1.1.0.154: this AI's own AI mode (Ai2Mode/Ai3Mode/Ai4Mode):
                    // aip (native plan), units (plan builds, aiCore leads) or
                    // full (aiCore only, no plan).
                    AiMode aiMode = AiMode::Units;
                };
                ExtraAi extra[kExtraAiSlots];
            };

            enum class Phase { Idle, WaitWorld, Spawned, Ended, Off };

            bool g_Installed = false;
            bool g_Bound = false;
            Config g_Config;

            FnFindClassByName g_FindClass = nullptr;
            FnBuild g_Build = nullptr;
            FnAiMissionGetCurrent g_GetMission = nullptr;
            FnSetScrap g_SetScrap = nullptr;
            FnSetAip g_SetAip = nullptr;
            FnEndMission g_Succeed = nullptr;
            FnEndMission g_Fail = nullptr;
            // Optional: unbound, the end screen comes at once and the debrief
            // has no time played.
            FnGetGameTime g_GetGameTime = nullptr;
            // Optional: unbound, no objective is shown.
            FnAddObjective g_AddObjective = nullptr;
            // Optional: unbound, Recyclers go at the stock +20 m offset unchecked.
            FnFloorQuery g_FloorQuery = nullptr;
            // Mission time past this at the first tick means a loaded save
            // (a fresh load ticks within a second or two of time 0).
            constexpr float kLoadedGameTime = 10.0f;
            FnSetAiControl g_SetAiControl = nullptr;
            FnSetPilot g_SetPilot = nullptr;
            FnMissionLoad g_OrigMissionLoad = nullptr;
            FnAiAddObjectClass g_AiAddObjectClass = nullptr;
            FnAiInitTail g_OrigAiInitTail = nullptr;
            // Test kill only (OPENSHIM_SKIRMISH_TEST_KILL); null leaves it off.
            using FnGetHandle = uint32_t (__thiscall*)(void*);
            // Lua Damage worker: the real damage path, which flags the object dead.
            using FnDamage = void (__cdecl*)(uint32_t, float);
            FnGetHandle g_GetHandle = nullptr;
            FnDamage g_Damage = nullptr;
            FnSetAsUser g_SetAsUser = nullptr;
            FnRemoveObject g_RemoveObject = nullptr;
            constexpr int kStartPilots = 10;
            uintptr_t g_ObjectList = 0;
            uintptr_t g_QueuedName = 0;
            uintptr_t g_AiTeamTable = 0;
            // Producer deploy state (rts_build_queue.cpp kDeployStateOffset): 2 deployed.
            constexpr size_t kObjDeployState = 0x228;

            Phase g_Phase = Phase::Idle;
            void* g_Mission = nullptr;
            ULONGLONG g_LastTickMs = 0;
            ULONGLONG g_SpawnMs = 0;
            bool g_PlanSet = false;
            bool g_AiDeployHandled = false;
            // Second AI: spawned (or found in a loaded save) this mission.
            bool g_ExtraActive[Config::kExtraAiSlots] = {};
            bool g_ExtraDeployHandled[Config::kExtraAiSlots] = {};
            bool g_ExtraSeenProducer[Config::kExtraAiSlots] = {};
            int g_PeakExtra[Config::kExtraAiSlots] = {};
            using FnAlly = void (__cdecl*)(int, int);
            FnAlly g_Ally = nullptr;
            // The objective is added once per fresh skirmish; a loaded game
            // restores its own from the save.
            bool g_ObjectiveDone = false;

            // ---- offline respawn ([Skirmish] Respawn, default 1) -------------
            // Offline, the mission tick (0x0045BF90) fails the mission once the
            // user has no UserProcess, unless IsNetGame says network; a network
            // strategy game respawns the player instead (MultSTMission::Respawn
            // 0x0056F180, which needs Net::theNet and so cannot run offline).
            // Skirmish answers that one IsNetGame call as "network" while the
            // player still owns a Recycler or Factory, and respawns the pilot
            // itself the way stock Respawn does.
            using FnIntVoid = int (__cdecl*)();
            using FnVoidVoid = void (__cdecl*)();
            using FnSetTeamIface = void (__thiscall*)(void*, int);
            bool g_RespawnEnabled = true;
            bool g_RespawnBound = false;
            FnIntVoid g_OrigLossIsNet = nullptr;
            FnIntVoid g_CameraPop = nullptr;
            FnVoidVoid g_EnableInputs = nullptr;
            void* g_SetView = nullptr;  // cdecl(view), called from the thunk
            uintptr_t g_LossCheckCall = 0;
            constexpr ULONGLONG kRespawnDelayMs = 2000;  // stock: now + 2 s
            constexpr unsigned kMaxRespawnFailures = 3;
            constexpr size_t kObjProcess = 0xFC;          // UserProcess / AiProcess
            constexpr uint32_t kSigPerson = 0x50455253u;  // 'PERS'
            constexpr size_t kClassPilotClass = 0xD4;     // vehicle class -> its pilot class
            int g_PlayerProducersNow = 0;
            ULONGLONG g_RespawnDueMs = 0;
            unsigned g_Respawns = 0;
            unsigned g_RespawnFailures = 0;   // 3 in a row: give up, stock loss
            bool g_EndedWon = false;          // CheckEnd handed a win to the mission
            void* g_PilotClass = nullptr;
            double g_PlayerSpawn[3] = {};
            bool g_HasPlayerSpawn = false;
            uint8_t g_PlayerSpawnMatrix[kMatrixBytes] = {};
            bool g_HasSpawnMatrix = false;
            bool g_SeenPlayerProducer = false;
            bool g_SeenAiProducer = false;
            // Debrief numbers for this mission.
            char g_MapStem[17] = {};
            int g_PeakPlayer = 0;
            int g_PeakAi = 0;

            void ReadString(const char* ini, const char* key, const char* fallback, char (&out)[16])
            {
                char buf[64] = {};
                GetPrivateProfileStringA("Skirmish", key, fallback, buf, sizeof(buf), ini);
                // SetAIP copies the plan name into a 16-byte slot without a
                // length check (RE note Q2); ODF names are 8 chars at most.
                if (std::strlen(buf) >= sizeof(out))
                {
                    LogShimA(LogLevel::Warn, kComponent, "%s=%s is too long; using %s", key, buf, fallback);
                    strncpy_s(out, fallback, _TRUNCATE);
                    return;
                }
                strncpy_s(out, buf, _TRUNCATE);
            }

            void LoadConfig()
            {
                const std::string ini = Layout::OpenShimIniPathA();
                g_Config = {};
                // On by default: it only ever acts offline (IsSinglePlayerNow).
                g_Config.enabled = GetPrivateProfileIntA("Skirmish", "Enabled", 1, ini.c_str()) != 0;
                const int team = static_cast<int>(GetPrivateProfileIntA("Skirmish", "AiTeam", 2, ini.c_str()));
                g_Config.aiTeam = (team >= 2 && team <= 15) ? team : 2;
                const int scrap = static_cast<int>(GetPrivateProfileIntA("Skirmish", "StartScrap", 40, ini.c_str()));
                g_Config.startScrap = (scrap >= 0 && scrap <= 1000) ? scrap : 40;
                ReadString(ini.c_str(), "PlayerRecycler", "avrecy", g_Config.playerRecycler);
                // Offline respawn while the player still has a Recycler or
                // Factory (as a network strategy game does). Skirmish only.
                g_RespawnEnabled = GetPrivateProfileIntA("Skirmish", "Respawn", 1, ini.c_str()) != 0;
                ReadString(ini.c_str(), "AiRecycler", "svrecy", g_Config.aiRecycler);
                ReadString(ini.c_str(), "AiPlan", "auto", g_Config.aiPlan);
                ReadString(ini.c_str(), "PlayerShip", "", g_Config.playerShip);
                char mode[16] = {};
                ReadString(ini.c_str(), "AiMode", "units", mode);
                if (_stricmp(mode, "aip") == 0)
                    g_Config.aiMode = Config::AiMode::Aip;
                else if (_stricmp(mode, "full") == 0)
                    g_Config.aiMode = Config::AiMode::Full;
                else
                    g_Config.aiMode = Config::AiMode::Units;
                const auto difficulty = [&](const char* key) {
                    const int d = static_cast<int>(GetPrivateProfileIntA("Skirmish", key, -1, ini.c_str()));
                    return (d >= 0 && d <= 4) ? d : -1;
                };
                g_Config.aiDifficulty = difficulty("AiDifficulty");
                // 1.1.0.156: [Skirmish] Ai1/Ai2/Ai3/Ai4 are team numbers now:
                // 0 = off (extra AIs), 1 = the player's team (an ally). Legacy
                // words still read: ally = 1, enemy = 2, off = 0.
                const auto teamOf = [](const char* v, int fallback) {
                    if (!v || !*v)
                        return fallback;
                    if (_stricmp(v, "off") == 0)
                        return 0;
                    if (_stricmp(v, "ally") == 0)
                        return 1;
                    if (_stricmp(v, "enemy") == 0)
                        return 2;
                    if (v[0] >= '0' && v[0] <= '9')
                    {
                        const int n = atoi(v);
                        return (n >= 0 && n <= 15) ? n : fallback;
                    }
                    return fallback;
                };
                {
                    char ai1[16] = {};
                    ReadString(ini.c_str(), "Ai1", "2", ai1);
                    g_Config.aiGroup = teamOf(ai1, 2);
                    if (g_Config.aiGroup < 1)
                        g_Config.aiGroup = 2;
                    char playerTeam[16] = {};
                    ReadString(ini.c_str(), "PlayerTeam", "1", playerTeam);
                    g_Config.playerGroup = teamOf(playerTeam, 1);
                    if (g_Config.playerGroup < 1)
                        g_Config.playerGroup = 1;
                    {
                        const int legacyShare = GetPrivateProfileIntA("Skirmish", "ShareResources", 1, ini.c_str());
                        g_Config.shareScrap =
                            GetPrivateProfileIntA("Skirmish", "ShareScrap", legacyShare ? 1 : 0, ini.c_str()) != 0;
                        g_Config.sharePilots =
                            GetPrivateProfileIntA("Skirmish", "SharePilots", legacyShare ? 1 : 0, ini.c_str()) != 0;
                    }
                    g_Config.aiBuildDelay = GetPrivateProfileIntA("Skirmish", "AiBuildDelay", 0, ini.c_str());
                    if (g_Config.aiBuildDelay < 0)
                        g_Config.aiBuildDelay = 0;
                    if (g_Config.aiBuildDelay > 120)
                        g_Config.aiBuildDelay = 120;
                }
                static const char* const kModeKeys[Config::kExtraAiSlots] = { "Ai2", "Ai3", "Ai4" };
                static const char* const kTeamKeys[Config::kExtraAiSlots] = { "Ai2Team", "Ai3Team", "Ai4Team" };
                static const char* const kRecKeys[Config::kExtraAiSlots] = { "Ai2Recycler", "Ai3Recycler", "Ai4Recycler" };
                static const char* const kDiffKeys[Config::kExtraAiSlots] = { "Ai2Difficulty", "Ai3Difficulty", "Ai4Difficulty" };
                static const int kDefaultTeam[Config::kExtraAiSlots] = { 3, 4, 5 };
                static const char* const kAiModeKeys[Config::kExtraAiSlots] = { "Ai2Mode", "Ai3Mode", "Ai4Mode" };
                for (int s = 0; s < Config::kExtraAiSlots; ++s)
                {
                    Config::ExtraAi& e = g_Config.extra[s];
                    e.difficulty = difficulty(kDiffKeys[s]);
                    char mode[16] = {};
                    ReadString(ini.c_str(), kModeKeys[s], "off", mode);
                    e.group = teamOf(mode, 0);
                    const int team = static_cast<int>(GetPrivateProfileIntA("Skirmish", kTeamKeys[s], kDefaultTeam[s], ini.c_str()));
                    e.team = (team >= 2 && team <= 15 && team != g_Config.aiTeam) ? team : kDefaultTeam[s];
                    for (int q = 0; q < s; ++q)
                        if (e.team == g_Config.extra[q].team || e.team == kDefaultTeam[q])
                            e.team = kDefaultTeam[s];
                    if (e.team == g_Config.aiTeam)
                        e.team = kDefaultTeam[s];
                    ReadString(ini.c_str(), kRecKeys[s], "cvrecy", e.recycler);
                    char extraMode[16] = {};
                    ReadString(ini.c_str(), kAiModeKeys[s], "units", extraMode);
                    e.aiMode = _stricmp(extraMode, "aip") == 0     ? Config::AiMode::Aip
                             : _stricmp(extraMode, "full") == 0    ? Config::AiMode::Full
                                                                    : Config::AiMode::Units;
                }
            }

            bool ExtraOn(int s) { return g_Config.extra[s].group > 0; }
            bool ExtraEnemy(int s)
            {
                const int g = g_Config.extra[s].group;
                return g > 0 && g != g_Config.playerGroup;  // any team but the player's
            }
            const char* ExtraName(int s)
            {
                static const char* const kNames[Config::kExtraAiSlots] = { "second", "third", "fourth" };
                return kNames[s];
            }

            // Start scrap by difficulty (as DiffUtils' enemy scale): Very Easy
            // half, Very Hard double. -1 = "Game setting": follow the live
            // game difficulty (EngineGlobals::GameDifficulty); unbound keeps
            // the unscaled start scrap, the shipped fallback.
            int AiStartScrap(int difficulty)
            {
                static const float kScale[] = { 0.5f, 0.75f, 1.0f, 1.5f, 2.0f };
                if (difficulty < 0)
                    difficulty = EngineGlobals::GameDifficulty();
                if (difficulty < 0 || difficulty > 4)
                    return g_Config.startScrap;
                return static_cast<int>(static_cast<float>(g_Config.startScrap) * kScale[difficulty] + 0.5f);
            }

            // Full mode leaves the team without a plan, so it needs aiCore:
            // without CR's scripts the native plan stays on.
            bool UsePlan()
            {
                if (g_Config.aiMode != Config::AiMode::Full)
                    return true;
                return !Hooks::AreSkirmishScriptsServed();
            }

            // 1.1.0.154: an extra AI's own AI mode decides whether its team gets
            // the build plan (full mode leaves the team to aiCore only).
            bool UsePlanFor(int s)
            {
                if (g_Config.extra[s].aiMode != Config::AiMode::Full)
                    return true;
                return !Hooks::AreSkirmishScriptsServed();
            }

            const char* ExtraAiModeLabel(int s)
            {
                switch (g_Config.extra[s].aiMode)
                {
                case Config::AiMode::Aip: return "Basic AI";
                case Config::AiMode::Full: return "Advanced AI";
                default: return "Dynamic AI";
                }
            }

            // AiPlan "auto" (or the old default inst01.aip, which builds CCA
            // units only): the AI Recycler's faction plan, skirm_<xx>.aip,
            // when this DLL serves them; inst01.aip otherwise. Any other
            // value is the player's own plan.
            const char* ResolvedPlanFor(const char* recycler, char (&plan)[16])
            {
                const char* configured = g_Config.aiPlan;
                if (configured[0] && _stricmp(configured, "auto") != 0 && _stricmp(configured, "inst01.aip") != 0)
                    return configured;
                const char a = static_cast<char>(std::tolower(static_cast<unsigned char>(recycler[0])));
                const char b = static_cast<char>(std::tolower(static_cast<unsigned char>(recycler[1])));
                const bool known = b == 'v' && (a == 'a' || a == 's' || a == 'c' || a == 'b');
                if (!known || !Hooks::AreSkirmishAipsServed())
                    return "inst01.aip";
                sprintf_s(plan, "skirm_%c%c.aip", a, b);
                return plan;
            }

            const char* ResolvedPlan()
            {
                static char plan[16];
                return ResolvedPlanFor(g_Config.aiRecycler, plan);
            }

            // An extra AI's own faction plan (an explicit AiPlan applies to all).
            const char* ResolvedExtraPlan(int s)
            {
                static char plan[16];
                return ResolvedPlanFor(g_Config.extra[s].recycler, plan);
            }

            const char* AiModeName()
            {
                switch (g_Config.aiMode)
                {
                case Config::AiMode::Aip: return "aip";
                case Config::AiMode::Full: return UsePlan() ? "full (no CR: plan kept)" : "full";
                default: return "units";
                }
            }

            // ---- object reads -------------------------------------------------

            struct ObjectView
            {
                void* object = nullptr;
                int team = 0;
                uint32_t sig = 0;
                char odf[kOdfNameMax + 1] = {};
                double posit[3] = {};
            };

            bool ReadObject(void* object, ObjectView& view)
            {
                view = {};
                __try
                {
                    const auto* p = static_cast<const uint8_t*>(object);
                    const auto* cls = *reinterpret_cast<const uint8_t* const*>(p + kObjClass);
                    const auto* obj76 = *reinterpret_cast<const uint8_t* const*>(p + kObjObj76);
                    if (!cls || !obj76)
                        return false;
                    view.object = object;
                    std::memcpy(&view.team, p + kObjTeam, sizeof(view.team));
                    std::memcpy(&view.sig, cls + kClassSig, sizeof(view.sig));
                    std::memcpy(view.odf, cls + kClassOdfName, kOdfNameMax);
                    view.odf[kOdfNameMax] = '\0';
                    std::memcpy(view.posit, obj76 + kObj76Matrix + kMatrixPosit, sizeof(view.posit));
                    return true;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return false;
                }
            }

            bool ReadMatrix(void* object, uint8_t (&matrix)[kMatrixBytes])
            {
                __try
                {
                    const auto* obj76 = *reinterpret_cast<const uint8_t* const*>(
                        static_cast<const uint8_t*>(object) + kObjObj76);
                    if (!obj76)
                        return false;
                    std::memcpy(matrix, obj76 + kObj76Matrix, kMatrixBytes);
                    return true;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return false;
                }
            }

            template <typename Fn>
            size_t ForEachObject(Fn&& fn)
            {
                constexpr size_t kMax = 4096;
                static void* s_Objects[kMax];
                size_t count = 0;
                __try
                {
                    const uint8_t* vec = *reinterpret_cast<uint8_t* const*>(g_ObjectList);
                    if (!vec)
                        return 0;
                    void* const* first = *reinterpret_cast<void* const* const*>(vec);
                    void* const* last = *reinterpret_cast<void* const* const*>(vec + 4);
                    if (!first || last < first || static_cast<size_t>(last - first) > kMax)
                        return 0;
                    for (void* const* it = first; it != last; ++it)
                        if (*it)
                            s_Objects[count++] = *it;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return 0;
                }
                for (size_t i = 0; i < count; ++i)
                {
                    ObjectView view;
                    if (ReadObject(s_Objects[i], view))
                        fn(view);
                }
                return count;
            }

            bool OdfIs(const char* odf, const char* name) { return _stricmp(odf, name) == 0; }

            // Recycler or Factory, by class (any ODF name, modded ones too).
            bool IsProducer(const ObjectView& v)
            {
                return v.sig == kSigRecycler || v.sig == kSigFactory;
            }

            double DistanceSq(const double (&a)[3], const double (&b)[3])
            {
                const double dx = a[0] - b[0], dz = a[2] - b[2];
                return dx * dx + dz * dz;
            }

            // ---- engine calls (SEH: a fault is logged, never propagated) ------

            void* SafeBuild(const char* odf, int team, uint8_t (&matrix)[kMatrixBytes])
            {
                __try
                {
                    void* cls = g_FindClass(odf);
                    if (!cls)
                        return nullptr;
                    void* obj = g_Build(cls, matrix, team, 0, -1, nullptr);
                    if (!obj)
                        return nullptr;
                    // As BuildObject and Dispenser do: hand it to the mission.
                    if (void* mission = g_GetMission())
                    {
                        const auto add = reinterpret_cast<FnAiMissionAdd>(
                            (*reinterpret_cast<void* const* const*>(mission))[7]);
                        add(mission, obj);
                    }
                    return obj;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return nullptr;
                }
            }

            bool IsUserObject(const void* object)
            {
                const uintptr_t slot = EngineGlobals::UserObjectSlot();
                if (!slot || !object)
                    return false;
                __try
                {
                    return *reinterpret_cast<void* const*>(slot) == object;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return false;
                }
            }

            bool IsSinglePlayerNow();

            // The user object, or null; alive = it still has its process
            // (the offline loss test in 0x0045BF90 reads the same field).
            void* ReadUser(bool& alive)
            {
                alive = false;
                const uintptr_t slot = EngineGlobals::UserObjectSlot();
                if (!slot)
                    return nullptr;
                __try
                {
                    void* user = *reinterpret_cast<void* const*>(slot);
                    if (user)
                        alive = *reinterpret_cast<void* const*>(static_cast<const uint8_t*>(user) + kObjProcess) != nullptr;
                    return user;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return nullptr;
                }
            }

            // While the user drives a craft, remember the pilot class that craft
            // carries (as stock Respawn builds Net::odfName's class +0xD4), so a
            // modded faction respawns its own pilot.
            void NotePilotClass(void* user)
            {
                __try
                {
                    const auto* cls = *reinterpret_cast<const uint8_t* const*>(static_cast<const uint8_t*>(user) + kObjClass);
                    if (!cls || *reinterpret_cast<const uint32_t*>(cls + kClassSig) == kSigPerson)
                        return;
                    void* pilot = *reinterpret_cast<void* const*>(cls + kClassPilotClass);
                    if (pilot && *reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(pilot) + kClassSig) == kSigPerson)
                        g_PilotClass = pilot;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                }
            }

            const char* FactionPilotOdf()
            {
                switch (std::tolower(static_cast<unsigned char>(g_Config.playerRecycler[0])))
                {
                case 's': return "sspilo";
                case 'c': return "cspilo";
                case 'b': return "bspilo";
                default: return "aspilo";
                }
            }

            // Stock Respawn's tail (0x0056F2E5-0x0056F2FE): push 1, ecx = the
            // object's +0x18 interface, call its vtable +0x2C, push the result,
            // call Set_View 0x0061D120, then one add esp, 8 for both pushes.
            void __declspec(noinline) SetCockpitView(void* iface)
            {
                void* setView = g_SetView;
                __asm
                {
                    push 1
                    mov ecx, iface
                    mov eax, [ecx]
                    call dword ptr [eax + 0x2C]
                    push eax
                    call setView
                    add esp, 8
                }
            }

            // Builds the pilot at the player's spawn (stock: start location,
            // +/-20 m in x and z, +50 m up), makes it the user, and restores the
            // camera and inputs as stock Respawn does. No net id (FUN_004b8460).
            bool SafeRespawnPilot(void* pilotClass, uint8_t (&matrix)[kMatrixBytes])
            {
                __try
                {
                    void* obj = g_Build(pilotClass, matrix, kPlayerTeam, 0, -1, nullptr);
                    if (!obj)
                        return false;
                    if (void* mission = g_GetMission())
                    {
                        const auto add = reinterpret_cast<FnAiMissionAdd>(
                            (*reinterpret_cast<void* const* const*>(mission))[7]);
                        add(mission, obj);
                    }
                    const auto setAsUser = reinterpret_cast<FnSetAsUser>((*reinterpret_cast<void* const* const*>(obj))[3]);
                    setAsUser(obj);
                    void* iface = static_cast<uint8_t*>(obj) + 0x18;
                    const auto setTeam = reinterpret_cast<FnSetTeamIface>((*reinterpret_cast<void* const* const*>(iface))[2]);
                    setTeam(iface, kPlayerTeam);
                    for (int i = 0; i < 16 && g_CameraPop(); ++i)
                    {
                    }
                    g_EnableInputs();
                    SetCockpitView(iface);
                    return true;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return false;
                }
            }

            // Where the pilot comes back: the player's spawn point, or for a
            // loaded save (no spawn recorded) a player Recycler/Factory.
            bool RespawnOrigin(double (&posit)[3])
            {
                if (g_HasPlayerSpawn)
                {
                    std::memcpy(posit, g_PlayerSpawn, sizeof(posit));
                    return true;
                }
                bool found = false;
                ForEachObject([&](const ObjectView& v) {
                    if (!found && v.team == kPlayerTeam && IsProducer(v))
                    {
                        std::memcpy(posit, v.posit, sizeof(posit));
                        found = true;
                    }
                });
                return found;
            }

            void Respawn()
            {
                void* cls = g_PilotClass;
                const char* source = "craft's pilot";
                if (!cls)
                {
                    __try { cls = g_FindClass(FactionPilotOdf()); }
                    __except (EXCEPTION_EXECUTE_HANDLER) { cls = nullptr; }
                    source = FactionPilotOdf();
                }
                double posit[3];
                if (!cls || !RespawnOrigin(posit))
                {
                    ++g_RespawnFailures;
                    LogShimA(LogLevel::Warn, kComponent, "respawn: %s", cls ? "no spawn point or producer to respawn at" : "no pilot class");
                    return;
                }
                const ULONGLONG r = GetTickCount64();
                posit[0] += static_cast<double>(static_cast<int>(r % 41) - 20);
                posit[2] += static_cast<double>(static_cast<int>((r / 41) % 41) - 20);
                posit[1] += 50.0;
                // Orientation from the spawn point (as stock copies a template
                // matrix); identity rows if it cannot be read.
                uint8_t matrix[kMatrixBytes] = {};
                if (g_HasPlayerSpawn && g_HasSpawnMatrix)
                    std::memcpy(matrix, g_PlayerSpawnMatrix, sizeof(matrix));
                else
                {
                    const float identity[9] = { 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f };
                    std::memset(matrix, 0, sizeof(matrix));
                    std::memcpy(matrix, identity, sizeof(identity));
                }
                std::memcpy(matrix + kMatrixPosit, posit, sizeof(posit));
                const bool ok = SafeRespawnPilot(cls, matrix);
                if (ok)
                {
                    ++g_Respawns;
                    g_RespawnFailures = 0;
                }
                else
                    ++g_RespawnFailures;
                LogShimA(LogLevel::Info, kComponent, "respawn %u: pilot (%s) at %.0f, %.0f, %.0f %s", g_Respawns, source,
                         posit[0], posit[1], posit[2], ok ? "ok" : "FAILED");
            }


            // The player's chosen starting ship ([Skirmish] PlayerShip): build
            // it where the map's craft stands, make it the user craft, then
            // remove the old one through the same RemoveObject stock Lua uses.
            // Returns a short result for the spawn log.
            const char* SwapPlayerShip(const ObjectView& player)
            {
                if (!g_Config.playerShip[0])
                    return "map craft";
                if (OdfIs(player.odf, g_Config.playerShip))
                    return "already";
                if (!g_SetAsUser || !g_RemoveObject || !g_GetHandle)
                    return "NOT bound";
                // Replace only the craft the player is in: the first team-1 object
                // can be a turret or scav on some maps.
                if (!IsUserObject(player.object))
                    return "skipped (not the user craft)";
                uint8_t matrix[kMatrixBytes] = {};
                if (!ReadMatrix(player.object, matrix))
                    return "no matrix";
                void* ship = SafeBuild(g_Config.playerShip, kPlayerTeam, matrix);
                if (!ship)
                    return "build FAILED (class not found?)";
                __try
                {
                    g_SetAsUser(ship);
                    const uint32_t old = g_GetHandle(player.object);
                    if (old)
                        g_RemoveObject(old);
                    return "swapped";
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return "swap FAULTED";
                }
            }

            bool SafeSetPilot(int team, int count)
            {
                __try { g_SetPilot(team, count); return true; }
                __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
            }

            // BeginBuild refuses a unit whose pilot cost exceeds the team's
            // pilots (RE note 0b Q4); the stock networked Init gives pilots too.
            bool SafePilotsBoth();

            bool SafeSetScrap(int team, int amount)
            {
                __try { g_SetScrap(team, amount); return true; }
                __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
            }

            bool SafeSetAip(const char* plan, int team)
            {
                __try { g_SetAip(plan, team); return true; }
                __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
            }

            float SafeGameTime()
            {
                if (!g_GetGameTime)
                    return 0.0f;
                __try { return g_GetGameTime(); }
                __except (EXCEPTION_EXECUTE_HANDLER) { return 0.0f; }
            }

            // End time is absolute mission time, as stock passes GetTime() + 5.
            bool SafeEnd(bool won, float endTime, const char* des)
            {
                __try
                {
                    void* mission = g_GetMission();
                    if (!mission)
                        return false;
                    (won ? g_Succeed : g_Fail)(mission, endTime, des);
                    return true;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return false;
                }
            }

            // ---- state machine --------------------------------------------------

            // Set only by the Skirmish screen (main thread), read on load/tick.
            char g_LaunchedMap[16] = {};
            // "<stem>.lua" must fit a 16-byte VFS record name with its NUL.
            constexpr size_t kMaxLaunchedStem = 11;
            // The latched map was mounted for a load; the next main menu
            // clears the latch (a later Load Game must not inherit it).
            bool g_LaunchedMapUsed = false;
            // 1.1.0.160: set by the Skirmish screen's LAUNCH (NoteSkirmishLaunched):
            // that mission is a fresh skirmish, not a loaded save, however long
            // its map load takes (the mission clock runs during the load).
            bool g_LaunchedSkirmish = false;

            // Workshop strategy map mount (MountLaunchedMap).
            using FnBuildSingleIa = void(__thiscall*)(void* workshop, void* item);
            FnBuildSingleIa g_BuildSingleIa = nullptr;
            uint32_t g_MountSkipFlag = 0;

            bool BindMountRows()
            {
                if (!g_BuildSingleIa || !g_MountSkipFlag)
                {
                    g_BuildSingleIa = reinterpret_cast<FnBuildSingleIa>(
                        static_cast<uintptr_t>(HookEngine::EngineAddress("BuildSingleIAResource")));
                    g_MountSkipFlag = HookEngine::EngineAddress("WorkshopMountSkipFlag");
                }
                return g_BuildSingleIa && g_MountSkipFlag;
            }

            // Stock mounts a single-player mission's content in the mission
            // mount 0x0076E6C0: a stock campaign mission gets the main set
            // (BZ_ASSETS and the enabled mods, setter 0x0076A030), an Instant
            // Action item its own folder. A stock strategy map is neither
            // (stock never loads one offline), so no setter runs and the
            // mission keeps the Instant Action screen's set: every map pack in
            // addon\, mods\ and the Workshop (live 2026-12-09: Resurgence's
            // HUD in a multst01 skirmish). Mount the main set, as stock does
            // for its own campaign missions.
            using FnMountSetter = void(__thiscall*)(void* workshop);
            FnMountSetter g_MainMountSetter = nullptr;

            bool SafeMountMain(void* workshop)
            {
                __try { g_MainMountSetter(workshop); return true; }
                __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
            }

            void MountStockStrategyMap(void* workshop, const char* stem)
            {
                if (!g_MainMountSetter)
                    g_MainMountSetter = reinterpret_cast<FnMountSetter>(
                        static_cast<uintptr_t>(HookEngine::EngineAddress("UiPerfBuildMainResources")));
                if (!g_MainMountSetter || !BindMountRows())
                {
                    LogShimA(LogLevel::Warn, kComponent, "map %s: main content set not mounted (rows unbound)", stem);
                    return;
                }
                if (*reinterpret_cast<const volatile int*>(g_MountSkipFlag) != 0)
                {
                    LogShimA(LogLevel::Warn, kComponent, "map %s: main content set not mounted: engine mount skip flag set", stem);
                    return;
                }
                const bool ok = SafeMountMain(workshop);
                LogShimA(ok ? LogLevel::Info : LogLevel::Warn, kComponent, "map %s: stock map, main content set mounted (%s)", stem,
                         ok ? "ok" : "FAILED");
            }

            // Live-test aid: OPENSHIM_SKIRMISH_TEST_MAP=<stem> stands in for a
            // Skirmish-screen launch of that map (the harness cannot click LAUNCH).
            const char* TestMap()
            {
                static char s_Map[16] = {};
                static bool s_Read = false;
                if (!s_Read)
                {
                    s_Read = true;
                    char v[32] = {};
                    const DWORD n = GetEnvironmentVariableA("OPENSHIM_SKIRMISH_TEST_MAP", v, sizeof(v));
                    if (n > 0 && n <= kMaxLaunchedStem)
                        for (DWORD i = 0; i < n; ++i)
                            s_Map[i] = static_cast<char>(std::tolower(static_cast<unsigned char>(v[i])));
                }
                return s_Map;
            }

            const char* CurrentLaunchedMap()
            {
                return g_LaunchedMap[0] ? g_LaunchedMap : TestMap();
            }

            bool ReadQueuedName(char (&name)[17])
            {
                std::memset(name, 0, sizeof(name));
                __try { std::memcpy(name, reinterpret_cast<const void*>(g_QueuedName), 16); }
                __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
                return true;
            }

            // The queued load is "<latched stem>.bzn".
            bool QueuedIsLaunchedMap()
            {
                char name[17];
                if (!ReadQueuedName(name))
                    return false;
                const char* launched = CurrentLaunchedMap();
                if (!launched[0])
                    return false;
                const size_t n = std::strlen(launched);
                return _strnicmp(name, launched, n) == 0 && _stricmp(name + n, ".bzn") == 0;
            }

            bool IsStrategyMap()
            {
                char name[17];
                if (!ReadQueuedName(name))
                    return false;
                if (_strnicmp(name, "multst", 6) == 0)
                    return true;
                return QueuedIsLaunchedMap();
            }

            // Offline only, failing closed. The network-game byte is set by the
            // lobby before the mission is constructed and cleared when the
            // game ends (the authority the pause probe uses since #1204); live,
            // it alone flagged a hosted multst01 at AI init. The network
            // session object must also be null (stock MultSTMission::Init
            // skips its own setup without it). The local net id is not used:
            // it stays non-zero after any network game, so later offline loads
            // would read as network. Returns 0 when offline, else a mask of the
            // signals that say "network": 2 net-game byte, 4 session,
            // 8 unreadable.
            uintptr_t g_IsNetGameFlag = 0;
            uintptr_t g_NetSession = 0;
            unsigned NetworkSignals()
            {
                unsigned mask = 0;
                if (!g_IsNetGameFlag || !g_NetSession)
                    return 8u;
                uint8_t net = 1;
                uint32_t session = 1;
                __try
                {
                    net = *reinterpret_cast<const volatile uint8_t*>(g_IsNetGameFlag);
                    session = *reinterpret_cast<const volatile uint32_t*>(g_NetSession);
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return mask | 8u;
                }
                if (net != 0)
                    mask |= 2u;
                if (session != 0)
                    mask |= 4u;
                return mask;
            }

            bool IsSinglePlayerNow()
            {
                return NetworkSignals() == 0;
            }

            // Bumped by every AiMission construction (AiInitTailHook), so a
            // new mission resets the state even when it lands at the address
            // of the last one.
            uint32_t g_MissionGen = 0;
            uint32_t g_SeenGen = 0;

            bool SafeFloor(double x, double y, double z, double& height, double& normalY, int& floorObject)
            {
                if (!g_FloorQuery)
                    return false;
                float floorY = 0.0f;
                FloorNormal n{ 0.0f, 1.0f, 0.0f };
                floorObject = 0;
                __try
                {
                    g_FloorQuery(0, x, y, z, &floorY, &n, &floorObject);
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return false;
                }
                if (!std::isfinite(floorY) || std::fabs(floorY) >= 1.0e6f || !std::isfinite(n.y))
                    return false;
                height = floorY;
                normalY = n.y;
                return true;
            }

            double g_PickedDx = 20.0;
            double g_PickedDz = 20.0;

            // Sets g_PickedDx/Dz to the first offset (stock +20/+20 first)
            // whose floor is open ground (no object floor), within 4 m of the
            // spawn's and no steeper than about 20 degrees (normal y >= 0.94);
            // ground gets its height (0 when unknown). Unbound or no fit: the
            // stock offset.
            void PickRecyclerOffset(double x, double y, double z, double& ground, const char* odf)
            {
                static const double kOffsets[][2] = {
                    { 20.0, 20.0 }, { -20.0, -20.0 }, { 20.0, -20.0 }, { -20.0, 20.0 },
                    { 28.0, 0.0 }, { -28.0, 0.0 }, { 0.0, 28.0 }, { 0.0, -28.0 },
                };
                constexpr double kProbeUp = 200.0;  // start above any hill lip
                g_PickedDx = 20.0;
                g_PickedDz = 20.0;
                ground = 0.0;
                double base = 0.0, ny = 1.0;
                int object = 0;
                if (!SafeFloor(x, y + kProbeUp, z, base, ny, object))
                {
                    LogShimA(LogLevel::Info, kComponent, "%s: floor query %s; stock offset", odf,
                             g_FloorQuery ? "failed at the spawn" : "unbound");
                    return;
                }
                for (size_t i = 0; i < sizeof(kOffsets) / sizeof(kOffsets[0]); ++i)
                {
                    double h = 0.0;
                    if (!SafeFloor(x + kOffsets[i][0], y + kProbeUp, z + kOffsets[i][1], h, ny, object))
                        continue;
                    if (object != 0 || std::fabs(h - base) > 4.0 || ny < 0.94)
                        continue;
                    g_PickedDx = kOffsets[i][0];
                    g_PickedDz = kOffsets[i][1];
                    ground = h;
                    LogShimA(LogLevel::Info, kComponent, "%s: offset %+.0f/%+.0f%s (floor %.1f m, spawn %.1f m, normal y %.2f)",
                             odf, g_PickedDx, g_PickedDz, i ? " (stock spot rough)" : " (stock)", h, base, ny);
                    return;
                }
                LogShimA(LogLevel::Info, kComponent, "%s: no flat open spot near the spawn; stock offset", odf);
            }

            // Stock Ally (0x005C9470, what Lua Ally calls) sets both teams' ally
            // masks, which unit AI targeting and the HUD colours read, and one
            // direction of the radar relation table: called both ways. After
            // the mission file has loaded (its dwAllies would overwrite it).
            bool SafeAlly(int a, int b)
            {
                if (!g_Ally)
                    return false;
                __try
                {
                    g_Ally(a, b);
                    g_Ally(b, a);
                    return true;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return false;
                }
            }

            bool ApplyAlliances()
            {
                // 1.1.0.156: team numbers. The player is team 1; the first AI
                // and each active extra AI carry their own team number. AIs of
                // one team are allies; every other pair stays hostile, whatever
                // their faction.
                bool ok = true;
                constexpr int kCount = 2 + Config::kExtraAiSlots;
                const int ids[kCount] = { kPlayerTeam, g_Config.aiTeam, g_Config.extra[0].team,
                                          g_Config.extra[1].team, g_Config.extra[2].team };
                const int teams[kCount] = { g_Config.playerGroup, g_Config.aiGroup,
                                            g_ExtraActive[0] ? g_Config.extra[0].group : 0,
                                            g_ExtraActive[1] ? g_Config.extra[1].group : 0,
                                            g_ExtraActive[2] ? g_Config.extra[2].group : 0 };
                for (int i = 0; i < kCount; ++i)
                {
                    if (teams[i] <= 0)
                        continue;
                    for (int j = i + 1; j < kCount; ++j)
                        if (teams[j] > 0 && teams[i] == teams[j])
                            ok = SafeAlly(ids[i], ids[j]) && ok;
                }
                return ok;
            }

            // How far from its spawn point an AI Recycler may start, beside a
            // geyser (Spawn). Stock strategy spawns are 100-500 m from one.
            constexpr double kAiGeyserStartMaxM = 800.0;

            bool Spawn()
            {
                // A loaded save keeps what it has: no spawn, no scrap/pilot
                // reset, no second objective. A save whose AI already lost
                // every producer then ends through the kNeverSeenMs rule.
                bool aiHasProducer = false, extraHasProducer[Config::kExtraAiSlots] = {};
                ForEachObject([&](const ObjectView& v) {
                    if (v.team == g_Config.aiTeam && IsProducer(v))
                        aiHasProducer = true;
                    else
                        for (int s = 0; s < Config::kExtraAiSlots; ++s)
                            if (ExtraOn(s) && v.team == g_Config.extra[s].team && IsProducer(v))
                                extraHasProducer[s] = true;
                });
                const float gameTime = SafeGameTime();
                // 1.1.0.160: a mission launched from the SKIRMISH button is a
                // fresh launch however long the map load took (multst32 loaded
                // 15 s: gameTime was 15 s > kLoadedGameTime, and the shim took
                // it for a loaded save and skipped the spawn - no Recyclers for
                // the player or the AIs). The time test stays for Load Game.
                const bool loadedSave = aiHasProducer || (!g_LaunchedSkirmish && gameTime > kLoadedGameTime);
                if (loadedSave)
                {
                    g_LaunchedSkirmish = false;
                    g_SpawnMs = GetTickCount64();
                    g_AiDeployHandled = true;
                    // The save holds the alliances (per-team dwAllies).
                    for (int s = 0; s < Config::kExtraAiSlots; ++s)
                    {
                        g_ExtraActive[s] = extraHasProducer[s];
                        g_ExtraDeployHandled[s] = true;
                    }
                    g_ObjectiveDone = true;
                    g_Phase = Phase::Spawned;
                    LogShimA(LogLevel::Info, kComponent, "loaded game (team %d producer %s, mission time %.0f s): no spawn",
                             g_Config.aiTeam, aiHasProducer ? "present" : "none", gameTime);
                    return true;
                }

                // The player's craft: the first team-1 object that is not a
                // spawn point. Spawn points are pspwn_1 objects (RE note Q3).
                ObjectView player;
                ObjectView spawns[16];
                size_t spawnCount = 0;
                ForEachObject([&](const ObjectView& v) {
                    if (OdfIs(v.odf, "pspwn_1"))
                    {
                        if (spawnCount < 16)
                            spawns[spawnCount++] = v;
                    }
                    else if (v.team == kPlayerTeam && !player.object)
                    {
                        player = v;
                    }
                });
                if (!player.object)
                    return false;  // not built yet; try next tick
                if (spawnCount < 2)
                {
                    LogShimA(LogLevel::Warn, kComponent, "map has %u spawn point(s); skirmish needs 2. Off for this mission.",
                             static_cast<unsigned>(spawnCount));
                    g_Phase = Phase::Off;
                    g_LaunchedSkirmish = false;
                    return false;
                }

                size_t ownIdx = 0, farIdx = 0;
                for (size_t i = 1; i < spawnCount; ++i)
                {
                    if (DistanceSq(spawns[i].posit, player.posit) < DistanceSq(spawns[ownIdx].posit, player.posit))
                        ownIdx = i;
                }
                if (farIdx == ownIdx)
                    farIdx = (ownIdx + 1) % spawnCount;
                for (size_t i = 0; i < spawnCount; ++i)
                {
                    if (i != ownIdx && DistanceSq(spawns[i].posit, spawns[ownIdx].posit) > DistanceSq(spawns[farIdx].posit, spawns[ownIdx].posit))
                        farIdx = i;
                }
                // Variety on maps with 3+ spawns: any spawn at least 80% as far
                // as the farthest (squared: 0.64) can be the AI's.
                {
                    const double farSq = DistanceSq(spawns[farIdx].posit, spawns[ownIdx].posit);
                    size_t candidates[16];
                    size_t candidateCount = 0;
                    for (size_t i = 0; i < spawnCount; ++i)
                        if (i != ownIdx && DistanceSq(spawns[i].posit, spawns[ownIdx].posit) >= 0.64 * farSq)
                            candidates[candidateCount++] = i;
                    if (candidateCount > 1)
                        farIdx = candidates[static_cast<size_t>(GetTickCount64() / 7) % candidateCount];
                }

                // Extra AIs (1.1.0.150): an ally starts at the free spawn
                // nearest the player, an enemy at the one nearest the first
                // AI. Slot s needs spawn point 3 + s.
                size_t extraIdx[Config::kExtraAiSlots];
                bool spawnTaken[16] = {};
                spawnTaken[ownIdx] = true;
                spawnTaken[farIdx] = true;
                for (int s = 0; s < Config::kExtraAiSlots; ++s)
                {
                    extraIdx[s] = spawnCount;
                    if (!ExtraOn(s))
                        continue;
                    const size_t anchor = ExtraEnemy(s) ? farIdx : ownIdx;
                    for (size_t i = 0; i < spawnCount; ++i)
                    {
                        if (spawnTaken[i])
                            continue;
                        if (extraIdx[s] == spawnCount ||
                            DistanceSq(spawns[i].posit, spawns[anchor].posit) < DistanceSq(spawns[extraIdx[s]].posit, spawns[anchor].posit))
                            extraIdx[s] = i;
                    }
                    if (extraIdx[s] == spawnCount)
                        LogShimA(LogLevel::Warn, kComponent, "%s AI off: the map has %u spawn points, it needs %d",
                                 ExtraName(s), static_cast<unsigned>(spawnCount), s + 3);
                    else
                        spawnTaken[extraIdx[s]] = true;
                }

                // Stock MultSTMission::Init builds the Recycler at the spawn
                // point + 20 m in x and z (RE note Q1). That spot can be a cliff
                // on a tight map: take the first offset whose ground is near
                // the spawn's and flat, else the stock one.
                const auto buildAt = [](const ObjectView& spawn, const char* odf, int team, const double* at = nullptr) {
                    uint8_t matrix[kMatrixBytes] = {};
                    if (!ReadMatrix(spawn.object, matrix))
                        return false;
                    double posit[3];
                    std::memcpy(posit, at ? static_cast<const void*>(at) : matrix + kMatrixPosit, sizeof(posit));
                    double ground = 0.0;
                    PickRecyclerOffset(posit[0], posit[1], posit[2], ground, odf);
                    posit[0] += g_PickedDx;
                    posit[2] += g_PickedDz;
                    if (ground > posit[1])
                        posit[1] = ground;
                    std::memcpy(matrix + kMatrixPosit, posit, sizeof(posit));
                    return SafeBuild(odf, team, matrix) != nullptr;
                };

                g_HasSpawnMatrix = ReadMatrix(spawns[ownIdx].object, g_PlayerSpawnMatrix);
                std::memcpy(g_PlayerSpawn, spawns[ownIdx].posit, sizeof(g_PlayerSpawn));
                g_HasPlayerSpawn = true;
                LogShimA(LogLevel::Info, kComponent, "player spawn point at %.0f, %.0f, %.0f (player craft at %.0f, %.0f, %.0f)",
                         g_PlayerSpawn[0], g_PlayerSpawn[1], g_PlayerSpawn[2], player.posit[0], player.posit[1], player.posit[2]);
                const bool playerOk = buildAt(spawns[ownIdx], g_Config.playerRecycler, kPlayerTeam);
                // 1.1.0.161 (user): the player starts next to their Recycler
                // instead of where the map left the team-1 craft (multst32's
                // stock craft threw the player out of bounds). Find the Recycler
                // just built, build the player's craft beside it on the ground
                // (16 m out in x and z; the stock Recycler offset is 20 m) and
                // make it the user craft, then remove the old craft (the same
                // steps the ship swap takes).
                const char* ship = "map craft";
                {
                    ObjectView recycler;
                    ForEachObject([&](const ObjectView& v) {
                        if (!recycler.object && v.team == kPlayerTeam && IsProducer(v) &&
                            OdfIs(v.odf, g_Config.playerRecycler))
                            recycler = v;
                    });
                    if (playerOk && recycler.object && IsUserObject(player.object) && g_SetAsUser && g_RemoveObject &&
                        g_GetHandle)
                    {
                        uint8_t matrix[kMatrixBytes] = {};
                        if (g_HasSpawnMatrix)
                            std::memcpy(matrix, g_PlayerSpawnMatrix, sizeof(matrix));
                        else
                            ReadMatrix(recycler.object, matrix);
                        double posit[3];
                        std::memcpy(posit, recycler.posit, sizeof(posit));
                        posit[0] += 16.0;
                        posit[2] += 16.0;
                        double ground = 0.0, ny = 1.0;
                        int floorObj = 0;
                        if (SafeFloor(posit[0], posit[1] + 200.0, posit[2], ground, ny, floorObj) && floorObj == 0 &&
                            std::fabs(ground - posit[1]) < 8.0)
                            posit[1] = ground;
                        std::memcpy(matrix + kMatrixPosit, posit, sizeof(posit));
                        const char* craftOdf = g_Config.playerShip[0] ? g_Config.playerShip : player.odf;
                        void* craft = SafeBuild(craftOdf, kPlayerTeam, matrix);
                        if (craft)
                        {
                            __try
                            {
                                g_SetAsUser(craft);
                                const uint32_t old = g_GetHandle(player.object);
                                if (old)
                                    g_RemoveObject(old);
                                ship = "beside Recycler";
                                LogShimA(LogLevel::Info, kComponent,
                                         "player craft %s built beside the Recycler at %.0f, %.0f, %.0f", craftOdf,
                                         posit[0], posit[1], posit[2]);
                            }
                            __except (EXCEPTION_EXECUTE_HANDLER)
                            {
                                ship = "beside Recycler: FAULTED";
                            }
                        }
                        else
                            ship = "beside Recycler: build FAILED";
                    }
                    if (std::strcmp(ship, "map craft") == 0)
                        ship = SwapPlayerShip(player);  // the old path (map craft position)
                }
                // The AI drives its Recycler to a geyser before deploying it,
                // minutes from a spawn point far from one (multst01: 451 m,
                // deployed after 2 min). Start an AI Recycler beside the geyser
                // nearest its spawn point, when that geyser is within
                // kAiGeyserStartMaxM and nearer that spawn than any other
                // team's, so it never takes a contested one.
                ObjectView geysers[64];
                size_t geyserCount = 0;
                ForEachObject([&](const ObjectView& v) {
                    if ((std::strstr(v.odf, "geiz") || std::strstr(v.odf, "geys")) && geyserCount < 64)
                        geysers[geyserCount++] = v;
                });
                size_t used[6] = { ownIdx, farIdx };
                size_t usedCount = 2;
                for (int s = 0; s < Config::kExtraAiSlots; ++s)
                    if (extraIdx[s] < spawnCount)
                        used[usedCount++] = extraIdx[s];
                const auto aiStart = [&](size_t idx, double (&at)[3]) -> const double* {
                    const ObjectView* best = nullptr;
                    double bestSq = kAiGeyserStartMaxM * kAiGeyserStartMaxM;
                    for (size_t g = 0; g < geyserCount; ++g)
                    {
                        const double dSq = DistanceSq(geysers[g].posit, spawns[idx].posit);
                        if (dSq >= bestSq)
                            continue;
                        bool contested = false;
                        for (size_t ui = 0; ui < usedCount; ++ui)
                        {
                            const size_t u = used[ui];
                            if (u < spawnCount && u != idx && DistanceSq(geysers[g].posit, spawns[u].posit) <= dSq)
                                contested = true;
                        }
                        if (!contested)
                        {
                            best = &geysers[g];
                            bestSq = dSq;
                        }
                    }
                    if (!best)
                        return nullptr;
                    std::memcpy(at, best->posit, 3 * sizeof(double));
                    LogShimA(LogLevel::Info, kComponent, "AI Recycler at spawn %u starts beside a geyser %.0f m away",
                             static_cast<unsigned>(idx), std::sqrt(bestSq));
                    return at;
                };
                double aiAt[3];
                const bool aiOk = buildAt(spawns[farIdx], g_Config.aiRecycler, g_Config.aiTeam, aiStart(farIdx, aiAt));
                for (int s = 0; s < Config::kExtraAiSlots; ++s)
                {
                    if (extraIdx[s] >= spawnCount)
                        continue;
                    double extraAt[3];
                    const char* recycler = g_Config.extra[s].recycler;
                    const int team = g_Config.extra[s].team;
                    const int difficulty = g_Config.extra[s].difficulty;
                    g_ExtraActive[s] = buildAt(spawns[extraIdx[s]], recycler, team, aiStart(extraIdx[s], extraAt));
                    const bool allyOk = g_ExtraActive[s] && ApplyAlliances();
                    const bool extraScrapOk = g_ExtraActive[s] &&
                                              SafeSetScrap(team, AiStartScrap(difficulty)) &&
                                              SafeSetPilot(team, kStartPilots);
                    LogShimA(LogLevel::Info, kComponent, "%s AI (%s): team %d %s at spawn %u (%s), alliances %s, scrap %d (%s)",
                             ExtraName(s), ExtraEnemy(s) ? "enemy" : "ally", team, recycler,
                             static_cast<unsigned>(extraIdx[s]), g_ExtraActive[s] ? "ok" : "FAILED", allyOk ? "set" : "NOT set",
                             AiStartScrap(difficulty), extraScrapOk ? "ok" : "FAILED");
                }
                // 1.1.0.155: the first AI's alliance too (ally or the default
                // enemy); idempotent with the per-slot calls above.
                ApplyAlliances();
                // After the Recyclers: scrap is clamped to the team's max
                // scrap, which the Recycler's scrapHold raises (RE note 0b Q4).
                const bool scrapOk = SafeSetScrap(kPlayerTeam, g_Config.startScrap) &&
                                     SafeSetScrap(g_Config.aiTeam, AiStartScrap(g_Config.aiDifficulty)) &&
                                     SafePilotsBoth();
                LogShimA(LogLevel::Info, kComponent,
                         "spawned: player ship %s (%s), player %s at spawn %u (%s), team %d %s at spawn %u (%s), scrap %d (%s), "
                         "%u spawn points",
                         g_Config.playerShip[0] ? g_Config.playerShip : player.odf, ship, g_Config.playerRecycler, static_cast<unsigned>(ownIdx), playerOk ? "ok" : "FAILED",
                         g_Config.aiTeam, g_Config.aiRecycler, static_cast<unsigned>(farIdx), aiOk ? "ok" : "FAILED",
                         g_Config.startScrap, scrapOk ? "ok" : "FAILED", static_cast<unsigned>(spawnCount));
                g_Phase = Phase::Spawned;
                g_SpawnMs = GetTickCount64();
                g_LaunchedSkirmish = false;
                return true;
            }

            bool ReadDeployState(void* object, int& state);

            bool AiProducerDeployed(int team)
            {
                bool deployed = false;
                ForEachObject([&](const ObjectView& v) {
                    if (deployed || v.team != team || !IsProducer(v))
                        return;
                    int state = 0;
                    if (ReadDeployState(v.object, state) && state == 2)
                        deployed = true;
                });
                return deployed;
            }

            bool ReadDeployState(void* object, int& state)
            {
                __try
                {
                    std::memcpy(&state, static_cast<const uint8_t*>(object) + kObjDeployState, sizeof(state));
                    return true;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return false;
                }
            }

            void ReadAiTeamSlot(uint32_t& direct, uint32_t& viaPointer)
            {
                __try
                {
                    direct = *reinterpret_cast<const uint32_t*>(g_AiTeamTable + g_Config.aiTeam * 4);
                    const uint32_t base = *reinterpret_cast<const uint32_t*>(g_AiTeamTable);
                    if (base)
                        viaPointer = *reinterpret_cast<const uint32_t*>(base + g_Config.aiTeam * 4);
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                }
            }

            // Every 30 s: what each side has, so a log shows whether the AI
            // plan is building (cockpit frames cannot).
            void LogStatus(ULONGLONG now)
            {
                static ULONGLONG s_Last = 0;
                if (now - s_Last < 30000)
                    return;
                s_Last = now;
                int playerCount = 0, aiCount = 0;
                std::string aiOdfs;
                ObjectView aiRecycler, playerRecycler;
                ObjectView geysers[64];
                size_t geyserCount = 0;
                ForEachObject([&](const ObjectView& v) {
                    if (std::strstr(v.odf, "geiz") || std::strstr(v.odf, "geys"))
                    {
                        if (geyserCount < 64)
                            geysers[geyserCount++] = v;
                    }
                    if (v.team == kPlayerTeam)
                    {
                        ++playerCount;
                        if (IsProducer(v) && !playerRecycler.object)
                            playerRecycler = v;
                    }
                    else if (v.team == g_Config.aiTeam)
                    {
                        ++aiCount;
                        if (IsProducer(v) && !aiRecycler.object)
                            aiRecycler = v;
                        if (aiOdfs.size() < 200)
                        {
                            aiOdfs += v.odf;
                            aiOdfs += ' ';
                        }
                    }
                });
                const auto deployState = [](const ObjectView& v) -> int {
                    if (!v.object)
                        return -1;
                    int state = -2;
                    __try { std::memcpy(&state, static_cast<const uint8_t*>(v.object) + kObjDeployState, sizeof(state)); }
                    __except (EXCEPTION_EXECUTE_HANDLER) { state = -3; }
                    return state;
                };
                double nearest = -1.0;
                for (size_t i = 0; aiRecycler.object && i < geyserCount; ++i)
                {
                    const double d = std::sqrt(DistanceSq(geysers[i].posit, aiRecycler.posit));
                    if (nearest < 0.0 || d < nearest)
                        nearest = d;
                }
                uint32_t direct = 0, viaPointer = 0;
                ReadAiTeamSlot(direct, viaPointer);
                LogShimA(LogLevel::Info, kComponent,
                         "status +%llus: team 1 objects %d (producer deploy %d), team %d objects %d (producer deploy %d, "
                         "nearest of %u geysers %.0f m, ai team direct 0x%08X via-pointer 0x%08X): %s",
                         (now - g_SpawnMs) / 1000, playerCount, deployState(playerRecycler), g_Config.aiTeam, aiCount,
                         deployState(aiRecycler), static_cast<unsigned>(geyserCount), nearest, direct, viaPointer,
                         aiOdfs.c_str());
            }

            // Live-test aid: OPENSHIM_SKIRMISH_TEST_KILL=player|ai damages that
            // side's producers to death, kTestKillMs after the spawn, so
            // win/loss can be checked without input. Unset: no-op.
            constexpr ULONGLONG kTestKillMs = 40000;
            int g_TestKillTeam = -1;  // -1 unread, 0 off, -2 "user" (kills the player's body)
            bool g_TestKillUser = false;
            ULONGLONG g_TestKillUserLastMs = 0;
            unsigned g_TestKillUserCount = 0;

            int TestKillTeam()
            {
                if (g_TestKillTeam < 0)
                {
                    char v[16] = {};
                    GetEnvironmentVariableA("OPENSHIM_SKIRMISH_TEST_KILL", v, sizeof(v));
                    g_TestKillUser = _stricmp(v, "user") == 0;
                    g_TestKillTeam = g_TestKillUser                 ? -2
                                   : _stricmp(v, "player") == 0 ? kPlayerTeam
                                   : _stricmp(v, "ai") == 0     ? g_Config.aiTeam
                                                                : 0;
                }
                return g_TestKillTeam;
            }

            void TestKill(void* producer)
            {
                bool ok = false;
                if (g_GetHandle && g_Damage)
                {
                    __try
                    {
                        const uint32_t handle = g_GetHandle(producer);
                        if (handle)
                        {
                            g_Damage(handle, 1.0e7f);
                            ok = true;
                        }
                    }
                    __except (EXCEPTION_EXECUTE_HANDLER)
                    {
                        ok = false;
                    }
                }
                LogShimA(LogLevel::Info, kComponent, "test kill: team %d producer %s", TestKillTeam(),
                         ok ? "damaged to death" : "FAILED");
            }

            // Frame thread, every skirmish tick while the game is on.
            void RespawnTick(ULONGLONG now)
            {
                if (!g_RespawnBound || !g_RespawnEnabled || g_RespawnFailures >= kMaxRespawnFailures)
                    return;
                bool alive = false;
                void* user = ReadUser(alive);
                if (user && alive)
                {
                    g_RespawnDueMs = 0;
                    NotePilotClass(user);
                    // Test only: kill whatever the player is in, every 12 s from
                    // kTestKillMs after the spawn, three times.
                    if (TestKillTeam() == -2 && g_TestKillUserCount < 3 && now - g_SpawnMs >= kTestKillMs &&
                        now - g_TestKillUserLastMs >= 12000)
                    {
                        g_TestKillUserLastMs = now;
                        ++g_TestKillUserCount;
                        TestKill(user);
                    }
                    return;
                }
                if (g_PlayerProducersNow <= 0)
                    return;  // no base: CheckEnd ends the game as lost
                if (!g_RespawnDueMs)
                {
                    g_RespawnDueMs = now + kRespawnDelayMs;
                    LogShimA(LogLevel::Info, kComponent, "player died: respawn in %llu s", kRespawnDelayMs / 1000);
                    return;
                }
                if (now >= g_RespawnDueMs)
                {
                    g_RespawnDueMs = 0;
                    Respawn();
                }
            }

            // Redirect target of the IsNetGame call at 0x0045BFD1 (offline loss
            // test in the mission tick). "Network" only for an offline skirmish
            // in play whose player still has a producer; otherwise stock.
            int __cdecl LossCheckIsNetGame()
            {
                if (g_RespawnBound && g_RespawnEnabled && IsSinglePlayerNow())
                {
                    // A win already handed to the mission (SafeEnd) must not
                    // turn into a loss because the player is dead right then.
                    if (g_Phase == Phase::Ended && g_EndedWon)
                        return 1;
                    if (g_Phase == Phase::Spawned && g_PlayerProducersNow > 0 &&
                        g_RespawnFailures < kMaxRespawnFailures)
                        return 1;
                }
                return g_OrigLossIsNet();
            }

            const char* FactionName(const char* recycler)
            {
                if (std::tolower(static_cast<unsigned char>(recycler[1])) != 'v')
                    return nullptr;
                switch (std::tolower(static_cast<unsigned char>(recycler[0])))
                {
                case 'a': return "NSDF";
                case 's': return "CCA";
                case 'c': return "CRA";
                case 'b': return "Black Dogs";
                default: return nullptr;
                }
            }

            const char* AiModeLabel()
            {
                switch (g_Config.aiMode)
                {
                case Config::AiMode::Aip: return "Basic AI";
                case Config::AiMode::Full: return UsePlan() ? "Advanced AI (no Campaign Reimagined: build plan)" : "Advanced AI";
                default: return UsePlan() && !Hooks::AreSkirmishScriptsServed() ? "Dynamic AI (no Campaign Reimagined: build plan)"
                                                                                  : "Dynamic AI";
                }
            }

            // Rewrites skirmw.des / skirml.des in the served folder (they are
            // in the VFS index from the load's rebuild) and returns the name
            // to pass to the end call, or "" when it cannot.
            const char* DifficultyLabel(int d)
            {
                static const char* const kNames[] = { "Very Easy", "Easy", "Normal", "Hard", "Very Hard" };
                return (d >= 0 && d <= 4) ? kNames[d] : "game difficulty";
            }

            const char* WriteDebrief(bool won, float gameTime, int playerLeft, int aiLeft,
                                     const int (&extraLeft)[Config::kExtraAiSlots], bool aiNeverHad,
                                     bool playerNeverHad)
            {
                const std::string dir = Hooks::SkirmishServedDirNarrow();
                if (dir.empty())
                    return "";
                const char* name = won ? "skirmw.des" : "skirml.des";
                const char* you = FactionName(g_Config.playerRecycler);
                const char* ai = FactionName(g_Config.aiRecycler);
                char text[1024];
                int n = sprintf_s(text, "%s\r\n\r\n", won ? "SKIRMISH WON" : "SKIRMISH LOST");
                if (aiNeverHad)
                    n += sprintf_s(text + n, sizeof(text) - n,
                                   "The AI never had a Recycler or Factory: it failed to spawn on this map.\r\n\r\n");
                else if (playerNeverHad)
                    n += sprintf_s(text + n, sizeof(text) - n,
                                   "You never had a Recycler or Factory: it failed to spawn on this map.\r\n\r\n");
                else
                    n += sprintf_s(text + n, sizeof(text) - n, "%s\r\n\r\n",
                                   won ? "Every enemy Recycler and Factory has been destroyed."
                                       : "Your last Recycler and Factory have been destroyed.");
                if (g_MapStem[0])
                    n += sprintf_s(text + n, sizeof(text) - n, "Map: %s\r\n", g_MapStem);
                if (g_GetGameTime && gameTime > 0.0f)
                {
                    const unsigned total = static_cast<unsigned>(gameTime);
                    n += sprintf_s(text + n, sizeof(text) - n, "Time played: %u:%02u:%02u\r\n", total / 3600,
                                   (total / 60) % 60, total % 60);
                }
                n += sprintf_s(text + n, sizeof(text) - n, "You: %s. Units and buildings left: %d (peak %d)\r\n",
                               you ? you : g_Config.playerRecycler, playerLeft, g_PeakPlayer);
                bool anyExtraEnemy = false;
                for (int s = 0; s < Config::kExtraAiSlots; ++s)
                    anyExtraEnemy = anyExtraEnemy || (g_ExtraActive[s] && ExtraEnemy(s));
                const char* ai1Label =
                    g_Config.aiGroup == g_Config.playerGroup ? "Allied AI" : (anyExtraEnemy ? "Enemy AI" : "AI");
                n += sprintf_s(text + n, sizeof(text) - n, "%s: %s, %s, %s. Units and buildings left: %d (peak %d)\r\n",
                               ai1Label, ai ? ai : g_Config.aiRecycler, AiModeLabel(),
                               DifficultyLabel(g_Config.aiDifficulty), aiLeft, g_PeakAi);
                for (int s = 0; s < Config::kExtraAiSlots; ++s)
                {
                    if (!g_ExtraActive[s])
                        continue;
                    static const char* const kEnemyNames[Config::kExtraAiSlots] = { "Second enemy AI", "Third enemy AI", "Fourth enemy AI" };
                    static const char* const kAllyNames[Config::kExtraAiSlots] = { "Allied AI", "Allied third AI", "Allied fourth AI" };
                    const char* rec = FactionName(g_Config.extra[s].recycler);
                    n += sprintf_s(text + n, sizeof(text) - n, "%s: %s, %s, %s. Units and buildings left: %d (peak %d)\r\n",
                                   ExtraEnemy(s) ? kEnemyNames[s] : kAllyNames[s], rec ? rec : g_Config.extra[s].recycler,
                                   ExtraAiModeLabel(s), DifficultyLabel(g_Config.extra[s].difficulty), extraLeft[s],
                                   g_PeakExtra[s]);
                }
                if (g_RespawnBound)
                    n += sprintf_s(text + n, sizeof(text) - n, "Respawns: %u\r\n", g_Respawns);
                if (n <= 0)
                    return "";
                try
                {
                    std::ofstream out(dir + "\\" + name, std::ios::binary | std::ios::trunc);
                    if (!out.write(text, n))
                        return "";
                }
                catch (...)
                {
                    return "";
                }
                return name;
            }

            // 1.1.0.159: "Share resources" - team-mates (the player and any AIs
            // on the same team number) pool scrap and pilots. Engine facts
            // (Redux 2.2.301, team_regen.cpp): Team* [16] at TeamPointerTable;
            // Team+0x16C curScrap (XOR 0x33333333), +0x170 maxScrap, +0x174
            // curPilot, +0x178 maxPilot. The pool is the sum of the members'
            // holdings; each tick the change of every member's field since the
            // last tick moves the pool, then every member gets min(pool, cap).
            //
            // 1.1.0.191 (user): two separate switches ([Skirmish] ShareScrap /
            // SharePilots; legacy ShareResources stays the default for both) and
            // a SHARED CAP: the members' own caps (scrap: recycler + every silo;
            // pilots: barracks/recycler) are summed per group, each member's
            // engine cap field is written with the sum and every member may
            // hold min(pool, sharedCap). So every silo or barracks either
            // partner builds raises the cap for both. The engine adjusts a
            // cap additively (Team::AddMaxScrap +-scrapHold when a building
            // completes / dies), so a cap value that differs from the one we
            // wrote is applied as a delta to that member's own cap.
            struct ShareState
            {
                bool initScrap = false;
                bool initPilot = false;
                int poolScrap[16] = {};
                int poolPilot[16] = {};
                int seenScrap[16] = {};
                int seenPilot[16] = {};
                int ownCapScrap[16] = {};
                int ownCapPilot[16] = {};
                int wroteCapScrap[16] = {};
                int wroteCapPilot[16] = {};
                int sharedCapScrap[16] = {};
                int sharedCapPilot[16] = {};
                bool capInitScrap[16] = {};
                bool capInitPilot[16] = {};
            };
            ShareState g_Share;
            uint32_t g_ShareGen = 0;
            bool g_ShareGenSeen = false;
            ULONGLONG g_ShareLastMs = 0;
            bool g_ShareLogged = false;
            long g_ShareCapLogBudget = 24;

            bool ReadTeamResource(bool pilot, int team, int& cur, int& cap)
            {
                __try
                {
                    const uintptr_t table = EngineGlobals::TeamPointerTable();
                    if (table == 0 || team < 0 || team >= 16)
                        return false;
                    const uintptr_t teamPtr = *reinterpret_cast<const uint32_t*>(table + static_cast<size_t>(team) * 4);
                    if (teamPtr == 0)
                        return false;
                    if (pilot)
                    {
                        cur = *reinterpret_cast<const int*>(teamPtr + 0x174);
                        cap = *reinterpret_cast<const int*>(teamPtr + 0x178);
                    }
                    else
                    {
                        cur = static_cast<int>(*reinterpret_cast<const uint32_t*>(teamPtr + 0x16C)) ^
                              static_cast<int>(0x33333333u);
                        cap = *reinterpret_cast<const int*>(teamPtr + 0x170);
                    }
                    return true;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return false;
                }
            }

            bool WriteTeamCap(bool pilot, int team, int capValue)
            {
                __try
                {
                    const uintptr_t table = EngineGlobals::TeamPointerTable();
                    if (table == 0 || team < 0 || team >= 16)
                        return false;
                    const uintptr_t teamPtr = *reinterpret_cast<const uint32_t*>(table + static_cast<size_t>(team) * 4);
                    if (teamPtr == 0)
                        return false;
                    *reinterpret_cast<int*>(teamPtr + (pilot ? 0x178 : 0x170)) = capValue;
                    return true;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return false;
                }
            }

            void ShareResourcesTick(ULONGLONG now)
            {
                const bool shareScrap = g_Config.shareScrap;
                const bool sharePilots = g_Config.sharePilots;
                if ((!shareScrap && !sharePilots) || g_Phase != Phase::Spawned)
                    return;
                if (g_ShareLastMs != 0 && now - g_ShareLastMs < 250)
                    return;
                g_ShareLastMs = now;
                if (!g_ShareGenSeen || g_ShareGen != g_MissionGen)
                {
                    g_Share = ShareState();
                    g_ShareGen = g_MissionGen;
                    g_ShareGenSeen = true;
                    g_ShareLogged = false;
                }
                constexpr int kMembers = 2 + Config::kExtraAiSlots;
                const int memberTeam[kMembers] = { kPlayerTeam, g_Config.aiTeam, g_Config.extra[0].team,
                                                   g_Config.extra[1].team, g_Config.extra[2].team };
                const int memberGroup[kMembers] = { g_Config.playerGroup, g_Config.aiGroup,
                                                    g_ExtraActive[0] ? g_Config.extra[0].group : 0,
                                                    g_ExtraActive[1] ? g_Config.extra[1].group : 0,
                                                    g_ExtraActive[2] ? g_Config.extra[2].group : 0 };
                int count[16] = {};
                for (int i = 0; i < kMembers; ++i)
                    if (memberGroup[i] > 0 && memberGroup[i] < 16)
                        ++count[memberGroup[i]];

                // --- shared caps: learn each member's own cap, write the group SUM ---
                for (int i = 0; i < kMembers; ++i)
                {
                    const int g = memberGroup[i];
                    if (g <= 0 || g >= 16 || count[g] < 2)
                        continue;
                    const int t = memberTeam[i];
                    int cur = 0, cap = 0;
                    if (shareScrap && ReadTeamResource(false, t, cur, cap))
                    {
                        if (!g_Share.capInitScrap[t])
                        {
                            g_Share.ownCapScrap[t] = cap;
                            g_Share.wroteCapScrap[t] = cap;
                            g_Share.capInitScrap[t] = true;
                        }
                        else if (cap != g_Share.wroteCapScrap[t])
                        {
                            // Engine adjusted the cap: additive (AddMaxScrap +-build
                            // scrapHold) grows the own cap; a value that cannot be a
                            // delta is an absolute recalc -> take it as the own cap.
                            const int grew = g_Share.ownCapScrap[t] + (cap - g_Share.wroteCapScrap[t]);
                            g_Share.ownCapScrap[t] = grew >= 1 ? grew : cap;
                        }
                    }
                    if (sharePilots && ReadTeamResource(true, t, cur, cap))
                    {
                        if (!g_Share.capInitPilot[t])
                        {
                            g_Share.ownCapPilot[t] = cap;
                            g_Share.wroteCapPilot[t] = cap;
                            g_Share.capInitPilot[t] = true;
                        }
                        else if (cap != g_Share.wroteCapPilot[t])
                        {
                            const int grew = g_Share.ownCapPilot[t] + (cap - g_Share.wroteCapPilot[t]);
                            g_Share.ownCapPilot[t] = grew >= 1 ? grew : cap;
                        }
                    }
                }
                for (int g = 1; g < 16; ++g)
                {
                    if (count[g] < 2)
                        continue;
                    int sumScrap = 0, sumPilot = 0;
                    for (int i = 0; i < kMembers; ++i)
                    {
                        if (memberGroup[i] != g)
                            continue;
                        sumScrap += g_Share.ownCapScrap[memberTeam[i]];
                        sumPilot += g_Share.ownCapPilot[memberTeam[i]];
                    }
                    const bool changeS = shareScrap && g_Share.sharedCapScrap[g] != sumScrap;
                    const bool changeP = sharePilots && g_Share.sharedCapPilot[g] != sumPilot;
                    if (!changeS && !changeP)
                        continue;
                    g_Share.sharedCapScrap[g] = sumScrap;
                    g_Share.sharedCapPilot[g] = sumPilot;
                    for (int i = 0; i < kMembers; ++i)
                    {
                        if (memberGroup[i] != g)
                            continue;
                        const int t = memberTeam[i];
                        if (shareScrap && sumScrap > 0)
                        {
                            int cur = 0, cap = 0;
                            if (ReadTeamResource(false, t, cur, cap) && cap != sumScrap &&
                                WriteTeamCap(false, t, sumScrap))
                                g_Share.wroteCapScrap[t] = sumScrap;
                        }
                        if (sharePilots && sumPilot > 0)
                        {
                            int cur = 0, cap = 0;
                            if (ReadTeamResource(true, t, cur, cap) && cap != sumPilot &&
                                WriteTeamCap(true, t, sumPilot))
                                g_Share.wroteCapPilot[t] = sumPilot;
                        }
                    }
                    if (InterlockedDecrement(&g_ShareCapLogBudget) >= 0)
                        LogShimA(LogLevel::Info, kComponent,
                                 "share caps group %d: scrap %d, pilots %d (scrap shared=%d pilots shared=%d)",
                                 g, sumScrap, sumPilot, shareScrap ? 1 : 0, sharePilots ? 1 : 0);
                }

                // --- scrap pool ---
                if (shareScrap)
                {
                    if (!g_Share.initScrap)
                    {
                        for (int i = 0; i < kMembers; ++i)
                        {
                            const int g = memberGroup[i];
                            if (g <= 0 || g >= 16 || count[g] < 2)
                                continue;
                            int cur = 0, cap = 0;
                            if (ReadTeamResource(false, memberTeam[i], cur, cap))
                            {
                                g_Share.poolScrap[g] += cur;
                                g_Share.seenScrap[memberTeam[i]] = cur;
                            }
                        }
                        g_Share.initScrap = true;
                    }
                    for (int i = 0; i < kMembers; ++i)
                    {
                        const int g = memberGroup[i];
                        if (g <= 0 || g >= 16 || count[g] < 2)
                            continue;
                        const int t = memberTeam[i];
                        int cur = 0, cap = 0;
                        if (ReadTeamResource(false, t, cur, cap))
                        {
                            g_Share.poolScrap[g] += cur - g_Share.seenScrap[t];
                            g_Share.seenScrap[t] = cur;
                        }
                    }
                    for (int g = 1; g < 16; ++g)
                        if (g_Share.poolScrap[g] < 0)
                            g_Share.poolScrap[g] = 0;
                    for (int i = 0; i < kMembers; ++i)
                    {
                        const int g = memberGroup[i];
                        if (g <= 0 || g >= 16 || count[g] < 2)
                            continue;
                        const int t = memberTeam[i];
                        int cur = 0, cap = 0;
                        if (!ReadTeamResource(false, t, cur, cap))
                            continue;
                        const int limit = g_Share.sharedCapScrap[g] > 0 ? g_Share.sharedCapScrap[g] : cap;
                        const int target = g_Share.poolScrap[g] > limit ? limit : g_Share.poolScrap[g];
                        if (target != cur && SafeSetScrap(t, target))
                            g_Share.seenScrap[t] = target;
                    }
                }

                // --- pilot pool ---
                if (sharePilots)
                {
                    if (!g_Share.initPilot)
                    {
                        for (int i = 0; i < kMembers; ++i)
                        {
                            const int g = memberGroup[i];
                            if (g <= 0 || g >= 16 || count[g] < 2)
                                continue;
                            int cur = 0, cap = 0;
                            if (ReadTeamResource(true, memberTeam[i], cur, cap))
                            {
                                g_Share.poolPilot[g] += cur;
                                g_Share.seenPilot[memberTeam[i]] = cur;
                            }
                        }
                        g_Share.initPilot = true;
                    }
                    for (int i = 0; i < kMembers; ++i)
                    {
                        const int g = memberGroup[i];
                        if (g <= 0 || g >= 16 || count[g] < 2)
                            continue;
                        const int t = memberTeam[i];
                        int cur = 0, cap = 0;
                        if (ReadTeamResource(true, t, cur, cap))
                        {
                            g_Share.poolPilot[g] += cur - g_Share.seenPilot[t];
                            g_Share.seenPilot[t] = cur;
                        }
                    }
                    for (int g = 1; g < 16; ++g)
                        if (g_Share.poolPilot[g] < 0)
                            g_Share.poolPilot[g] = 0;
                    for (int i = 0; i < kMembers; ++i)
                    {
                        const int g = memberGroup[i];
                        if (g <= 0 || g >= 16 || count[g] < 2)
                            continue;
                        const int t = memberTeam[i];
                        int cur = 0, cap = 0;
                        if (!ReadTeamResource(true, t, cur, cap))
                            continue;
                        const int limit = g_Share.sharedCapPilot[g] > 0 ? g_Share.sharedCapPilot[g] : cap;
                        const int target = g_Share.poolPilot[g] > limit ? limit : g_Share.poolPilot[g];
                        if (target != cur && SafeSetPilot(t, target))
                            g_Share.seenPilot[t] = target;
                    }
                }

                if (!g_ShareLogged)
                {
                    g_ShareLogged = true;
                    LogShimA(LogLevel::Info, kComponent,
                             "share resources on: team %d (team no %d), AI %d (team no %d), extras %d/%d/%d - "
                             "share scrap=%d pilots=%d",
                             kPlayerTeam, g_Config.playerGroup, g_Config.aiTeam, g_Config.aiGroup,
                             g_Config.extra[0].group, g_Config.extra[1].group, g_Config.extra[2].group,
                             shareScrap ? 1 : 0, sharePilots ? 1 : 0);
                }
            }

            void CheckEnd(ULONGLONG now)
            {
                LogStatus(now);
                int playerProducers = 0, aiProducers = 0;
                int playerForces = 0, aiForces = 0;
                int extraProducers[Config::kExtraAiSlots] = {};
                int extraForces[Config::kExtraAiSlots] = {};
                void* killTargets[8] = {};
                size_t killCount = 0;
                const int killTeam = TestKillTeam();
                ForEachObject([&](const ObjectView& v) {
                    if (v.team == kPlayerTeam)
                        ++playerForces;
                    else if (v.team == g_Config.aiTeam)
                        ++aiForces;
                    else
                    {
                        for (int s = 0; s < Config::kExtraAiSlots; ++s)
                            if (v.team == g_Config.extra[s].team)
                                ++extraForces[s];
                    }
                    if (!IsProducer(v))
                        return;
                    if (v.team == kPlayerTeam)
                        ++playerProducers;
                    else if (v.team == g_Config.aiTeam)
                        ++aiProducers;
                    else
                    {
                        for (int s = 0; s < Config::kExtraAiSlots; ++s)
                            if (v.team == g_Config.extra[s].team)
                                ++extraProducers[s];
                    }
                    if (killTeam && v.team == killTeam && killCount < 8)
                        killTargets[killCount++] = v.object;
                });
                if (now - g_SpawnMs >= kTestKillMs)
                    for (size_t i = 0; i < killCount; ++i)
                        TestKill(killTargets[i]);
                if (playerForces > g_PeakPlayer)
                    g_PeakPlayer = playerForces;
                if (aiForces > g_PeakAi)
                    g_PeakAi = aiForces;
                for (int s = 0; s < Config::kExtraAiSlots; ++s)
                {
                    if (extraForces[s] > g_PeakExtra[s])
                        g_PeakExtra[s] = extraForces[s];
                    g_ExtraSeenProducer[s] = g_ExtraSeenProducer[s] || extraProducers[s] > 0;
                }
                g_SeenPlayerProducer = g_SeenPlayerProducer || playerProducers > 0;
                g_SeenAiProducer = g_SeenAiProducer || aiProducers > 0;
                g_PlayerProducersNow = playerProducers;
                const ULONGLONG sinceSpawn = now - g_SpawnMs;
                if (sinceSpawn < kEndGraceMs)
                    return;
                // Neither side ever seen: the class read is wrong, not the game
                // over. Never end on that.
                if (!g_SeenPlayerProducer && !g_SeenAiProducer)
                    return;
                const bool neverDeadline = sinceSpawn >= kNeverSeenMs;
                if ((!g_SeenPlayerProducer || !g_SeenAiProducer) && !neverDeadline)
                    return;
                // A second enemy counts toward the win; an allied AI does not
                // count either way (losing your own producers loses).
                int enemyProducers = g_Config.aiGroup != g_Config.playerGroup ? aiProducers : 0;
                for (int s = 0; s < Config::kExtraAiSlots; ++s)
                    if (g_ExtraActive[s] && ExtraEnemy(s))
                        enemyProducers += extraProducers[s];
                // 1.1.0.162 (user): with no enemy team at all (only allies on
                // the player's team - watching an ally build) the mission must
                // not complete by itself: there is no enemy to destroy. It only
                // ends once a real enemy exists and its producers are gone.
                bool anyEnemyConfigured = g_Config.aiGroup != g_Config.playerGroup;
                for (int s = 0; s < Config::kExtraAiSlots; ++s)
                    if (ExtraOn(s) && g_Config.extra[s].group != g_Config.playerGroup)
                        anyEnemyConfigured = true;
                if (!anyEnemyConfigured)
                    return;
                if (playerProducers > 0 && enemyProducers > 0)
                    return;
                const bool won = enemyProducers == 0 && playerProducers > 0;
                const float gameTime = SafeGameTime();
                const char* des = WriteDebrief(won, gameTime, playerForces, aiForces, extraForces, !g_SeenAiProducer,
                                               !g_SeenPlayerProducer);
                int extraProducersTotal = 0;
                for (int s = 0; s < Config::kExtraAiSlots; ++s)
                    extraProducersTotal += extraProducers[s];
                LogShimA(LogLevel::Info, kComponent,
                         "mission end: %s (player producers %d, team %d producers %d, extra AI producers %d%s; time %.0f s, debrief %s)",
                         won ? "won" : "lost", playerProducers, g_Config.aiTeam, aiProducers, extraProducersTotal,
                         (!g_SeenAiProducer || !g_SeenPlayerProducer) ? ", a side never had one" : "", gameTime,
                         des[0] ? des : "none");
                const bool endOk = SafeEnd(won, gameTime + kEndDelaySeconds, des);
                if (!endOk)
                    LogShimA(LogLevel::Warn, kComponent, "mission end call faulted");
                g_Phase = Phase::Ended;
                g_EndedWon = won && endOk;
            }

            void AddSkirmishObjective()
            {
                g_ObjectiveDone = true;
                if (!g_AddObjective)
                    return;
                bool ok = false;
                __try
                {
                    g_AddObjective("skirmish.otf", 0xFFFFFFFFu, 8.0f,
                                   "Destroy every enemy Recycler and Factory.\r\nKeep at least one of yours alive.");
                    ok = true;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    ok = false;
                }
                LogShimA(LogLevel::Info, kComponent, "objective %s", ok ? "added" : "FAULTED");
            }

            bool SafePilotsBoth()
            {
                return SafeSetPilot(kPlayerTeam, kStartPilots) && SafeSetPilot(g_Config.aiTeam, kStartPilots);
            }

            // MultSTMission vtable slot 1, after its constructor and before AI
            // init (RtimeClass::Load). The constructor cleared team 2's AI
            // control byte (SetAIControl(2,0)); without the byte DR_AI_Init
            // creates no AI team and SetAIP does nothing (RE note 0b Q2-Q3).
            // Must return the stock result unchanged: as a void hook it handed
            // back whatever EAX held last, so every non-skirmish MultSTMission
            // load (all Campaign Reimagined missions) read as failed (1.0.0.89).
            uint32_t __fastcall MissionLoadHook(void* self, void* /*edx*/, void* arg)
            {
                const uint32_t result = g_OrigMissionLoad(self, arg);
                if (!IsSinglePlayerNow() || !IsStrategyMap())
                    return result;
                __try
                {
                    g_SetAiControl(g_Config.aiTeam, true);
                    for (int s = 0; s < Config::kExtraAiSlots; ++s)
                        if (ExtraOn(s))
                            g_SetAiControl(g_Config.extra[s].team, true);
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    LogShimA(LogLevel::Warn, kComponent, "SetAIControl(%d) faulted", g_Config.aiTeam);
                    return result;
                }
                LogShimA(LogLevel::Info, kComponent, "AI control on for team %d before AI init", g_Config.aiTeam);
                return result;
            }

            // The AI unit-type registry is built once, in the AiMission
            // constructor, from world objects, hardcoded avrecy/svrecy, apcamr
            // and the mission's b_*.odf lists. A Recycler class it never saw
            // (cvrecy, bvrecy, any *remp) gets the placeholder type and its AI
            // builds nothing (RE note, Phase 0c). Register the configured AI
            // Recycler and its build tree after that, before type ids are
            // assigned. Gated like the rest: single player strategy maps only,
            // so network games keep the stock type ids.
            bool RegisterAiClass(const char* odf)
            {
                __try
                {
                    void* cls = g_FindClass(odf);
                    if (!cls)
                        return false;
                    g_AiAddObjectClass(cls, nullptr);
                    return true;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return false;
                }
            }

            void __cdecl AiInitTailHook()
            {
                ++g_MissionGen;
                if (IsStrategyMap())
                {
                    const unsigned net = NetworkSignals();
                    if (net != 0)
                    {
                        LogShimA(LogLevel::Info, kComponent,
                                 "strategy map in a network game (signals 0x%X): skirmish stays off, stock AI registry",
                                 net);
                    }
                    else
                    {
                        const bool ok = RegisterAiClass(g_Config.aiRecycler);
                        LogShimA(ok ? LogLevel::Info : LogLevel::Warn, kComponent, "AI registry: %s %s",
                                 g_Config.aiRecycler, ok ? "registered" : "NOT registered (class not found or faulted)");
                        for (int s = 0; s < Config::kExtraAiSlots; ++s)
                        {
                            if (!ExtraOn(s) || _stricmp(g_Config.extra[s].recycler, g_Config.aiRecycler) == 0)
                                continue;
                            bool dup = false;
                            for (int q = 0; q < s; ++q)
                                dup = dup || _stricmp(g_Config.extra[s].recycler, g_Config.extra[q].recycler) == 0;
                            if (dup)
                                continue;
                            const bool ok2 = RegisterAiClass(g_Config.extra[s].recycler);
                            LogShimA(ok2 ? LogLevel::Info : LogLevel::Warn, kComponent, "AI registry: %s %s",
                                     g_Config.extra[s].recycler, ok2 ? "registered" : "NOT registered (class not found or faulted)");
                        }
                    }
                }
                g_OrigAiInitTail();
            }

            // Points MultSTMission's slot 1 at MissionLoadHook, after checking
            // it still holds the stock function.
            bool InstallLoadHook(uint32_t slot, uint32_t stockLoad)
            {
                uint32_t current = 0;
                if (!HookEngine::ReadMemory(slot, &current, sizeof(current)) || current != stockLoad)
                {
                    LogShimA(LogLevel::Warn, kComponent, "MultSTMission load slot holds 0x%08X, not the stock function; off",
                             current);
                    return false;
                }
                g_OrigMissionLoad = reinterpret_cast<FnMissionLoad>(stockLoad);
                const uint32_t hook = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(&MissionLoadHook));
                HookEngine::PatchDef def;
                def.address = slot;
                def.type = HookEngine::PatchType::DWORD;
                def.name = "Skirmish MultSTMission Load Slot";
                def.verified = true;
                def.expected_original.assign(reinterpret_cast<const uint8_t*>(&current),
                                             reinterpret_cast<const uint8_t*>(&current) + sizeof(current));
                def.payload.assign(reinterpret_cast<const uint8_t*>(&hook),
                                   reinterpret_cast<const uint8_t*>(&hook) + sizeof(hook));
                return HookEngine::ApplyPatch(def);
            }

            void Step()
            {
                if (!g_Bound || !g_Config.enabled)
                    return;
                const ULONGLONG now = GetTickCount64();
                if (now - g_LastTickMs < kTickMs)
                    return;
                g_LastTickMs = now;

                void* mission = nullptr;
                __try { mission = g_GetMission(); }
                __except (EXCEPTION_EXECUTE_HANDLER) { return; }
                if (mission != g_Mission || g_MissionGen != g_SeenGen)
                {
                    // A new mission (or none): start over.
                    g_Mission = mission;
                    g_SeenGen = g_MissionGen;
                    g_PlanSet = g_SeenPlayerProducer = g_SeenAiProducer = g_AiDeployHandled = g_ObjectiveDone = false;
                    g_PeakPlayer = g_PeakAi = 0;
                    for (int s = 0; s < Config::kExtraAiSlots; ++s)
                    {
                        g_PeakExtra[s] = 0;
                        g_ExtraActive[s] = g_ExtraDeployHandled[s] = g_ExtraSeenProducer[s] = false;
                    }
                    g_PlayerProducersNow = 0;
                    g_RespawnDueMs = 0;
                    g_Respawns = 0;
                    g_RespawnFailures = 0;
                    g_EndedWon = false;
                    g_PilotClass = nullptr;
                    g_HasPlayerSpawn = false;
                    g_HasSpawnMatrix = false;
                    g_MapStem[0] = '\0';
                    g_Phase = Phase::Idle;
                    if (mission && IsSinglePlayerNow() && IsStrategyMap())
                    {
                        g_Phase = Phase::WaitWorld;
                        char queued[17];
                        if (ReadQueuedName(queued))
                        {
                            if (char* dot = std::strrchr(queued, '.'))
                                *dot = '\0';
                            strncpy_s(g_MapStem, queued, _TRUNCATE);
                        }
                        LogShimA(LogLevel::Info, kComponent, "strategy map in single player: skirmish armed (team %d, plan %s)",
                                 g_Config.aiTeam, ResolvedPlan());
                    }
                }
                if (!mission)
                    return;
                if (g_Phase != Phase::Idle && g_Phase != Phase::Off && !IsSinglePlayerNow())
                {
                    // Never act in a network game, whatever the state says.
                    g_Phase = Phase::Off;
                    LogShimA(LogLevel::Warn, kComponent, "network game detected: skirmish off for this mission");
                    return;
                }

                switch (g_Phase)
                {
                case Phase::WaitWorld:
                    Spawn();
                    break;
                case Phase::Spawned:
                    // AIP after the spawn, from a later frame, as stock inst01
                    // does from its first Execute (RE note Q2).
                    if (!g_ObjectiveDone)
                        AddSkirmishObjective();
                    if (!g_PlanSet)
                    {
                        g_PlanSet = true;
                        if (UsePlan())
                        {
                            const bool ok = SafeSetAip(ResolvedPlan(), g_Config.aiTeam);
                            LogShimA(LogLevel::Info, kComponent, "SetAIP(%s, %d) %s (AI mode %s)", ResolvedPlan(),
                                     g_Config.aiTeam, ok ? "called" : "faulted", AiModeName());
                            for (int s = 0; s < Config::kExtraAiSlots; ++s)
                            {
                                if (!g_ExtraActive[s])
                                    continue;
                                if (!UsePlanFor(s))
                                {
                                    LogShimA(LogLevel::Info, kComponent,
                                             "AI mode full for team %d: no plan (aiCore builds)", g_Config.extra[s].team);
                                    continue;
                                }
                                const bool ok2 = SafeSetAip(ResolvedExtraPlan(s), g_Config.extra[s].team);
                                LogShimA(LogLevel::Info, kComponent, "SetAIP(%s, %d) %s", ResolvedExtraPlan(s),
                                         g_Config.extra[s].team, ok2 ? "called" : "faulted");
                            }
                        }
                        else
                        {
                            LogShimA(LogLevel::Info, kComponent, "AI mode full: no plan for team %d (aiCore builds)",
                                     g_Config.aiTeam);
                        }
                    }
                    // The AI drives its Recycler to a geyser and deploys it
                    // (live, 2026-12-07). Scrap set before that is clamped to
                    // the undeployed max, and a plan set before it may be
                    // dropped: give both again once it is deployed.
                    for (int s = 0; s < Config::kExtraAiSlots; ++s)
                    {
                        const int team = g_Config.extra[s].team;
                        if (!g_ExtraActive[s] || g_ExtraDeployHandled[s] || !AiProducerDeployed(team))
                            continue;
                        g_ExtraDeployHandled[s] = true;
                        const bool usePlan = UsePlanFor(s);
                        const bool ok = SafeSetScrap(team, AiStartScrap(g_Config.extra[s].difficulty)) &&
                                        SafeSetPilot(team, kStartPilots) &&
                                        (!usePlan || SafeSetAip(ResolvedExtraPlan(s), team));
                        LogShimA(LogLevel::Info, kComponent, "team %d Recycler deployed: scrap, pilots%s%s re-applied (%s)",
                                 team, usePlan ? " and " : "", usePlan ? ResolvedExtraPlan(s) : "",
                                 ok ? "ok" : "faulted");
                    }
                    if (!g_AiDeployHandled && AiProducerDeployed(g_Config.aiTeam))
                    {
                        g_AiDeployHandled = true;
                        const bool usePlan = UsePlan();
                        const bool ok = SafeSetScrap(g_Config.aiTeam, AiStartScrap(g_Config.aiDifficulty)) &&
                                        SafeSetPilot(g_Config.aiTeam, kStartPilots) &&
                                        (!usePlan || SafeSetAip(ResolvedPlan(), g_Config.aiTeam));
                        LogShimA(LogLevel::Info, kComponent, "team %d Recycler deployed: scrap, pilots%s%s re-applied (%s)",
                                 g_Config.aiTeam, usePlan ? " and " : "", usePlan ? ResolvedPlan() : "",
                                 ok ? "ok" : "faulted");
                    }
                    ShareResourcesTick(now);
                    CheckEnd(now);
                    if (g_Phase == Phase::Spawned)
                        RespawnTick(now);
                    break;
                default:
                    break;
                }
            }
        }

        void InstallIfPossible()
        {
            if (g_Installed)
                return;
            g_Installed = true;
            LoadConfig();
            if (!g_Config.enabled)
                return;
            char env[8] = {};
            if (GetEnvironmentVariableA(kKillSwitch, env, sizeof(env)) && env[0] && env[0] != '0')
            {
                LogShimA(LogLevel::Info, kComponent, "off (%s set)", kKillSwitch);
                return;
            }
            uint32_t findClass = 0, getMission = 0, setScrap = 0, setAip = 0, succeed = 0, fail = 0, queuedName = 0;
            uint32_t setAiControl = 0, setPilot = 0, missionLoad = 0, loadSlot = 0, aiTeamTable = 0;
            uint32_t aiAddClass = 0, aiInitCall = 0, aiInitTail = 0, isNetGame = 0;
            const HookEngine::EngineRow rows[] = {
                { "GameObjectClassFindByName", &findClass },
                { "AiMissionGetCurrent", &getMission },
                { "SkirmishSetScrap", &setScrap },
                { "SkirmishSetAip", &setAip },
                { "SkirmishSucceedMission", &succeed },
                { "SkirmishFailMission", &fail },
                { "QueuedLoadNameBuffer", &queuedName },
                { "SkirmishSetAiControl", &setAiControl },
                { "SkirmishSetPilot", &setPilot },
                { "SkirmishMissionLoad", &missionLoad },
                { "SkirmishMultStLoadSlot", &loadSlot },
                { "SkirmishAiTeamTable", &aiTeamTable },
                { "SkirmishAiAddObjectClass", &aiAddClass },
                { "SkirmishAiInitCall", &aiInitCall },
                { "SkirmishAiInitTail", &aiInitTail },
                { "IsNetGameFlag", &isNetGame },
            };
            if (!HookEngine::BindEngineRows("Skirmish", rows))
            {
                LogShimA(LogLevel::Warn, kComponent, "off: an engine row did not bind");
                return;
            }
            const uintptr_t build = HookEngine::ResolveNamedAddress("GameObjectClass::Build");
            const uintptr_t objectList = HookEngine::ResolveNamedAddress("GameObject::objectList");
            if (!build || !objectList)
            {
                LogShimA(LogLevel::Warn, kComponent, "off: GameObjectClass::Build or GameObject::objectList unresolved");
                return;
            }
            g_FindClass = reinterpret_cast<FnFindClassByName>(findClass);
            g_GetMission = reinterpret_cast<FnAiMissionGetCurrent>(getMission);
            g_SetScrap = reinterpret_cast<FnSetScrap>(setScrap);
            g_SetAip = reinterpret_cast<FnSetAip>(setAip);
            g_Succeed = reinterpret_cast<FnEndMission>(succeed);
            g_Fail = reinterpret_cast<FnEndMission>(fail);
            {
                uint32_t gameTime = 0;
                const HookEngine::EngineRow timeRows[] = { { "GetGameTime", &gameTime } };
                g_FloorQuery = reinterpret_cast<FnFloorQuery>(
                    static_cast<uintptr_t>(HookEngine::ResolveNamedAddress("Terrain::FloorQuery")));
                if (!g_FloorQuery)
                    LogShimA(LogLevel::Warn, kComponent, "Terrain::FloorQuery unresolved: Recycler spots unchecked");
                uint32_t addObjective = 0;
                uint32_t ally = 0;
                const HookEngine::EngineRow allyRows[] = { { "SkirmishAlly", &ally } };
                if (HookEngine::BindEngineRows("SkirmishAlly", allyRows))
                    g_Ally = reinterpret_cast<FnAlly>(ally);
                else
                    LogShimA(LogLevel::Warn, kComponent, "Ally not bound: a second AI has no alliances");
                const HookEngine::EngineRow objectiveRows[] = { { "SkirmishAddObjective", &addObjective } };
                if (HookEngine::BindEngineRows("SkirmishObjective", objectiveRows))
                    g_AddObjective = reinterpret_cast<FnAddObjective>(addObjective);
                else
                    LogShimA(LogLevel::Warn, kComponent, "AddObjective not bound: no skirmish objective");
                if (g_RespawnEnabled)
                {
                    uint32_t lossCall = 0, camPop = 0, inputs = 0, setView = 0;
                    const HookEngine::EngineRow respawnRows[] = {
                        { "SkirmishLossIsNetCall", &lossCall },
                        { "SkirmishCameraPop", &camPop },
                        { "SkirmishEnableInputs", &inputs },
                        { "SkirmishSetView", &setView },
                    };
                    if (HookEngine::BindEngineRows("SkirmishRespawn", respawnRows))
                    {
                        // The call's stock target (IsNetGame), read from the E8
                        // rel32 the row's expected bytes pinned.
                        const uintptr_t kIsNetGame = lossCall + 5 +
                            static_cast<uintptr_t>(*reinterpret_cast<const int32_t*>(static_cast<uintptr_t>(lossCall) + 1));
                        g_CameraPop = reinterpret_cast<FnIntVoid>(camPop);
                        g_EnableInputs = reinterpret_cast<FnVoidVoid>(inputs);
                        g_SetView = reinterpret_cast<void*>(setView);
                        g_OrigLossIsNet = reinterpret_cast<FnIntVoid>(kIsNetGame);
                        g_LossCheckCall = lossCall;
                        g_RespawnBound = Hooks::RedirectCallTarget(lossCall, kIsNetGame,
                                                                   reinterpret_cast<uintptr_t>(&LossCheckIsNetGame));
                    }
                    LogShimA(LogLevel::Info, kComponent, "offline respawn %s", g_RespawnBound ? "on" : "NOT bound (death ends the game)");
                }
                if (HookEngine::BindEngineRows("SkirmishGameTime", timeRows))
                    g_GetGameTime = reinterpret_cast<FnGetGameTime>(gameTime);
                else
                    LogShimA(LogLevel::Warn, kComponent, "GetGameTime not bound: no end delay, no time in the debrief");
            }
            g_Build = reinterpret_cast<FnBuild>(build);
            g_ObjectList = objectList;
            g_QueuedName = queuedName;
            g_SetAiControl = reinterpret_cast<FnSetAiControl>(setAiControl);
            g_SetPilot = reinterpret_cast<FnSetPilot>(setPilot);
            g_AiTeamTable = aiTeamTable;
            g_IsNetGameFlag = isNetGame;
            g_NetSession = HookEngine::ResolveNamedAddress("Net::Session");
            if (!g_NetSession)
            {
                LogShimA(LogLevel::Warn, kComponent, "off: Net::Session unresolved, cannot prove offline");
                return;
            }
            if (TestKillTeam())
            {
                uint32_t damage = 0;
                const HookEngine::EngineRow testRows[] = { { "SkirmishTestDamage", &damage } };
                if (HookEngine::BindEngineRows("SkirmishTestKill", testRows))
                {
                    g_GetHandle = reinterpret_cast<FnGetHandle>(HookEngine::ResolveNamedAddress("GameObject::GetHandle"));
                    g_Damage = reinterpret_cast<FnDamage>(damage);
                }
                LogShimA(LogLevel::Info, kComponent, "test kill armed for team %d (%s)", TestKillTeam(),
                         g_GetHandle && g_Damage ? "bound" : "NOT bound");
            }
            {
                // Bound whether or not a ship is set now: the Skirmish screen
                // can pick one later (ReloadConfig). A failed bind keeps the
                // map's craft and leaves the rest of skirmish on.
                uint32_t setAsUser = 0, removeObject = 0;
                const HookEngine::EngineRow shipRows[] = {
                    { "SkirmishSetAsUser", &setAsUser },
                    { "SkirmishRemoveObject", &removeObject },
                };
                const uintptr_t getHandle = HookEngine::ResolveNamedAddress("GameObject::GetHandle");
                if (HookEngine::BindEngineRows("SkirmishPlayerShip", shipRows) && getHandle)
                {
                    g_SetAsUser = reinterpret_cast<FnSetAsUser>(setAsUser);
                    g_RemoveObject = reinterpret_cast<FnRemoveObject>(removeObject);
                    g_GetHandle = reinterpret_cast<FnGetHandle>(getHandle);
                }
                LogShimA(LogLevel::Info, kComponent, "player ship swap %s (ship now: %s)",
                         g_SetAsUser ? "bound" : "NOT bound (keeps the map craft)",
                         g_Config.playerShip[0] ? g_Config.playerShip : "map craft");
            }
            g_AiAddObjectClass = reinterpret_cast<FnAiAddObjectClass>(aiAddClass);
            g_OrigAiInitTail = reinterpret_cast<FnAiInitTail>(aiInitTail);
            if (!Hooks::RedirectCallTarget(aiInitCall, aiInitTail,
                                           reinterpret_cast<uintptr_t>(&AiInitTailHook)))
            {
                LogShimA(LogLevel::Warn, kComponent, "off: AI init call at 0x%08X is not the stock call", aiInitCall);
                return;
            }
            if (!InstallLoadHook(loadSlot, missionLoad))
            {
                Hooks::RedirectCallTarget(aiInitCall, reinterpret_cast<uintptr_t>(&AiInitTailHook), aiInitTail);
                return;
            }
            g_Bound = true;
            LogShimA(LogLevel::Info, kComponent, "installed: player %s, team %d %s with %s, scrap %d, AI mode %s",
                     g_Config.playerRecycler, g_Config.aiTeam, g_Config.aiRecycler, ResolvedPlan(), g_Config.startScrap,
                     g_Config.aiMode == Config::AiMode::Aip ? "aip" : g_Config.aiMode == Config::AiMode::Full ? "full" : "units");
        }

        bool IsActive()
        {
            return g_Bound;
        }

        int AiBuildDelaySeconds()
        {
            return g_Config.aiBuildDelay;
        }

        bool IsAiTeamNumber(int teamNumber)
        {
            // 1.1.0.166: the player's team is kPlayerTeam (1); every other
            // engine team number is an AI.
            return teamNumber != kPlayerTeam;
        }

        int AiDifficultyForTeam(int team)
        {
            if (!g_Bound)
                return -1;
            for (int s = 0; s < Config::kExtraAiSlots; ++s)
                if (team == g_Config.extra[s].team)
                    return g_Config.extra[s].difficulty;
            if (team == g_Config.aiTeam)
                return g_Config.aiDifficulty;
            return -1;
        }

        void NoteSkirmishLaunched()
        {
            g_LaunchedSkirmish = true;
        }

        void SetLaunchedMap(const char* stem)
        {
            char next[sizeof(g_LaunchedMap)] = {};
            if (stem && std::strlen(stem) <= kMaxLaunchedStem)
                for (size_t i = 0; stem[i]; ++i)
                    next[i] = static_cast<char>(std::tolower(static_cast<unsigned char>(stem[i])));
            if (std::strcmp(next, g_LaunchedMap) != 0)
                LogShimA(LogLevel::Info, kComponent, "launched map %s", next[0] ? next : "(cleared)");
            std::memcpy(g_LaunchedMap, next, sizeof(next));
            g_LaunchedMapUsed = false;
        }

        void OnMainMenuBuilt()
        {
            if (g_LaunchedMapUsed)
                SetLaunchedMap("");
        }

        bool CanMountWorkshopMaps()
        {
            return BindMountRows();
        }

        const char* LaunchedMap()
        {
            return CurrentLaunchedMap();
        }

        namespace
        {
            // cWorkshop ([MapManagerSlot]) keeps its map lists as
            // std::deque<MapItem> (MSVC120: block map +0x04, map size +0x08,
            // first offset +0x0C, size +0x10; one item per block, so element
            // i is map[(offset + i) % mapSize]): Instant Action maps at +0x04,
            // multiplayer maps at +0x18 (live 2026-12-08: 167 and 209 items).
            // MapItem: .bzn name std::string at +0x00, display name at +0x20;
            // mount part at +0x6C with folder at +0x18 and key at +0x30, which
            // buildSingleIAResource reads (0x0076A600; it reads nothing else
            // of it). The mount part's own name is empty in multiplayer items.
            constexpr uint32_t kWorkshopMpList = 0x18;
            constexpr uint32_t kMapItemMount = 0x6C;

            const char* MsvcCStr(const uint8_t* s)
            {
                // MSVC120 std::string: inline buffer while capacity < 16.
                return *reinterpret_cast<const uint32_t*>(s + 0x14) >= 16
                           ? *reinterpret_cast<const char* const*>(s)
                           : reinterpret_cast<const char*>(s);
            }

            constexpr uint32_t kWorkshopIaList = 0x04;

            // The mount part of the entry named "<stem>" or "<stem>.<ext>" in
            // the list at `listOffset`, or null; `folder` gets its folder.
            uint8_t* FindMapItem(void* workshop, uint32_t listOffset, const char* stem, char (&folder)[MAX_PATH])
            {
                folder[0] = '\0';
                const size_t n = std::strlen(stem);
                __try
                {
                    const uint8_t* dq = static_cast<const uint8_t*>(workshop) + listOffset;
                    uint8_t** map = *reinterpret_cast<uint8_t** const*>(dq + 0x04);
                    const uint32_t mapSize = *reinterpret_cast<const uint32_t*>(dq + 0x08);
                    const uint32_t off = *reinterpret_cast<const uint32_t*>(dq + 0x0C);
                    const uint32_t size = *reinterpret_cast<const uint32_t*>(dq + 0x10);
                    if (!map || mapSize == 0 || size > mapSize)
                        return nullptr;
                    for (uint32_t i = 0; i < size; ++i)
                    {
                        uint8_t* entry = map[(off + i) % mapSize];
                        if (!entry)
                            continue;
                        const char* name = MsvcCStr(entry);
                        if (*reinterpret_cast<const uint32_t*>(entry + 0x10) < n || _strnicmp(name, stem, n) != 0 ||
                            (name[n] != '\0' && name[n] != '.'))
                            continue;
                        uint8_t* item = entry + kMapItemMount;
                        strncpy_s(folder, MsvcCStr(item + 0x18), _TRUNCATE);
                        return item;
                    }
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                }
                return nullptr;
            }

            // "<stem>.bzn" (or a bare stem) -> lowercase stem of at most
            // kMaxLaunchedStem characters.
            bool StemOfMountName(const char* name, char (&stem)[16])
            {
                std::memset(stem, 0, sizeof(stem));
                char raw[32] = {};
                size_t n = 0;
                __try
                {
                    // Byte by byte: a short name near a page end must not fault.
                    while (n < sizeof(raw) - 1 && name[n] != '\0')
                    {
                        raw[n] = name[n];
                        ++n;
                    }
                    if (name[n] != '\0')
                        return false; // longer than any stem we accept
                }
                __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
                if (n > 4 && _stricmp(raw + n - 4, ".bzn") == 0)
                    n -= 4;
                if (n == 0 || n > kMaxLaunchedStem || std::memchr(raw, '.', n) || std::memchr(raw, '\\', n))
                    return false;
                for (size_t i = 0; i < n; ++i)
                    stem[i] = static_cast<char>(std::tolower(static_cast<unsigned char>(raw[i])));
                return true;
            }
        }

        void MountLaunchedMap(void* workshop, int mode, const char* name)
        {
            if (!g_Bound || !g_Config.enabled || mode != 0 || !workshop)
                return;
            // A Skirmish-screen launch: only a load of exactly the latched
            // map (a stock multst load with a stale latch must not mount the
            // workshop folder).
            const bool latchedLoad = CurrentLaunchedMap()[0] && QueuedIsLaunchedMap();
            char stem[16];
            if (latchedLoad)
                strncpy_s(stem, CurrentLaunchedMap(), _TRUNCATE);
            else if (!name || !StemOfMountName(name, stem))
                return;
            if (!IsSinglePlayerNow())
            {
                if (latchedLoad)
                    LogShimA(LogLevel::Info, kComponent, "map %s not mounted: not an offline load", stem);
                return;
            }
            if (_strnicmp(stem, "multst", 6) == 0)
            {
                // An Instant Action item of that name was mounted by stock
                // (its own folder); keep it.
                char iaFolder[MAX_PATH];
                if (!FindMapItem(workshop, kWorkshopIaList, stem, iaFolder))
                    MountStockStrategyMap(workshop, stem);
                return;
            }
            if (!BindMountRows())
            {
                LogShimA(LogLevel::Warn, kComponent, "map %s not mounted: mount rows unbound", stem);
                return;
            }
            char folder[MAX_PATH];
            if (!latchedLoad)
            {
                // No Skirmish-screen latch: a saved workshop skirmish loaded
                // later (Load Game, a new session). Stock cannot load a
                // multiplayer-only map in single player at all, so such a
                // load is resumed as skirmish, when CR's scripts can stand in
                // for the map's own Lua. A map in the Instant Action list was
                // mounted by stock and is left alone. Latch only once the
                // mount is certain to run, so a latch never outlives a load
                // whose map Lua went unfiltered.
                // Only a map the Skirmish screen offers: a co-op or scripted
                // mission's save must not lose its own Lua to the stub.
                if (FindMapItem(workshop, kWorkshopIaList, stem, folder) || !Hooks::AreSkirmishScriptsServed() ||
                    !Hooks::IsSkirmishWorkshopMap(stem))
                    return;
                uint8_t* resumeItem = FindMapItem(workshop, kWorkshopMpList, stem, folder);
                if (!resumeItem || !folder[0] || *reinterpret_cast<const volatile int*>(g_MountSkipFlag) != 0)
                    return;
                SetLaunchedMap(stem);
                LogShimA(LogLevel::Info, kComponent, "map %s: multiplayer-only map loaded offline; resumed as skirmish", stem);
                g_BuildSingleIa(workshop, resumeItem);
                g_LaunchedMapUsed = true;
                LogShimA(LogLevel::Info, kComponent, "mounted map %s from %s", stem, folder);
                return;
            }
            if (*reinterpret_cast<const volatile int*>(g_MountSkipFlag) != 0)
            {
                LogShimA(LogLevel::Warn, kComponent, "map %s not mounted: engine mount skip flag set", stem);
                return;
            }
            uint8_t* item = FindMapItem(workshop, kWorkshopMpList, stem, folder);
            if (!item)
            {
                LogShimA(LogLevel::Warn, kComponent, "map %s not mounted: not in the multiplayer map list", stem);
                return;
            }
            if (!folder[0])
            {
                LogShimA(LogLevel::Warn, kComponent, "map %s not mounted: its list entry has no folder", stem);
                return;
            }
            g_BuildSingleIa(workshop, item);
            g_LaunchedMapUsed = true;
            LogShimA(LogLevel::Info, kComponent, "mounted map %s from %s", stem, folder);
        }

        void ReloadConfig()
        {
            if (!g_Bound)
                return;
            // Enabled and the bound rows stay as installed; the picks change.
            const bool enabled = g_Config.enabled;
            LoadConfig();
            g_Config.enabled = enabled;
            LogShimA(LogLevel::Info, kComponent, "config reloaded: player %s ship %s, team %d %s with %s, scrap %d, AI mode %s",
                     g_Config.playerRecycler, g_Config.playerShip[0] ? g_Config.playerShip : "map craft",
                     g_Config.aiTeam, g_Config.aiRecycler, ResolvedPlan(), g_Config.startScrap,
                     g_Config.aiMode == Config::AiMode::Aip ? "aip" : g_Config.aiMode == Config::AiMode::Full ? "full" : "units");
        }

        void Tick()
        {
            if (!g_Bound)
                return;
            if (!Hooks::InsideRenderQueueHookWithDeferral())
                Step();
        }

        void RunDeferred()
        {
            Step();
        }
    }

    namespace Hooks
    {
        bool SkirmishTeamUsesAiCore(int team)
        {
            if (Skirmish::g_Phase != Skirmish::Phase::Spawned)
                return false;
            if (!AreSkirmishScriptsServed())
                return false;
            if (team == Skirmish::kPlayerTeam)
                return false;
            if (team == Skirmish::g_Config.aiTeam)
                return Skirmish::g_Config.aiMode == Skirmish::Config::AiMode::Full;
            for (int s = 0; s < Skirmish::Config::kExtraAiSlots; ++s)
            {
                if (!Skirmish::g_ExtraActive[s] || team != Skirmish::g_Config.extra[s].team)
                    continue;
                return Skirmish::g_Config.extra[s].aiMode == Skirmish::Config::AiMode::Full;
            }
            return false;
        }

        // 1.1.0.278 (user 2026-12-27: "for dynamic change it to 1 and 3 but they
        // can build forces and defences, then they do 2"): Dynamic (Units) teams
        // keep the native .aip plan for their buildings but CR's aiCore runs
        // their units - the shim's AI helpers (force production, gun towers,
        // defence priority, line defence, wave attack) now serve them too.
        // Only Basic (Aip) teams stay untouched.
        bool SkirmishTeamUsesAiHelpers(int team)
        {
            if (Skirmish::g_Phase != Skirmish::Phase::Spawned)
                return false;
            if (!AreSkirmishScriptsServed())
                return false;
            if (team == Skirmish::kPlayerTeam)
                return false;
            if (team == Skirmish::g_Config.aiTeam)
                return Skirmish::g_Config.aiMode != Skirmish::Config::AiMode::Aip;
            for (int s = 0; s < Skirmish::Config::kExtraAiSlots; ++s)
            {
                if (!Skirmish::g_ExtraActive[s] || team != Skirmish::g_Config.extra[s].team)
                    continue;
                return Skirmish::g_Config.extra[s].aiMode != Skirmish::Config::AiMode::Aip;
            }
            return false;
        }
    }
}
