// skirmish_screen.cpp
// BZR Open Shim - the Skirmish setup screen (issue #1227, phase 1).
//
// A SKIRMISH button on the stock Instant Action screen opens a screen with one
// row per setting (map, factions, AI mode, AI plan, start scrap, starting
// ship), each cycled with < / > buttons. LAUNCH writes the picks to the
// [Skirmish] section of openshim.ini, tells the native skirmish to re-read
// them, and starts the map as Instant Action (IaLaunch). The native skirmish
// (skirmish.cpp) then sets up both bases when the map loads.
//
// No engine addresses of its own: shell screens, IaLaunch and the ini helpers.

#include <cctype>
#include <Windows.h>
#include "bzn_load_trace.h"
#include "bzr_hooks_internal.h"
#include "bzr_options_ui.h"
#include "deferred_modable_rebuild.h"
#include "des_reader.h"
#include "global_cr_assets.h"
#include "hook_engine.h"
#include "openshim_assets.h"
#include "ia_launch.h"
#include "openshim_l10n_text.h"
#include "patcher.h"
#include "shell_screens.h"
#include "skirmish.h"
#include "skirmish_map_info.h"
#include "skirmish_ship_info.h"
#include "vehicle_preview.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <set>
#include <string>
#include <vector>

using BZROpenShim::L10n::ShimText;

namespace BZROpenShim
{
    namespace Hooks
    {
        namespace
        {
            namespace Shell = ShellScreens;

            // Stock Instant Action screen (shell type 0x1B, cUI_InstantAction, built by
            // FUN_00789c20). Its Middle_Overlay (0,0,1440,1080, flags 0x60) is stored at
            // +0x148 (`param_1[0x52] = local_30` after the "Middle_Overlay" ctor); +0x14C
            // is its Launch button. The RTTI name is checked on the live object.
            constexpr uint32_t kInstantActionScreenId = 0x1B;
            constexpr uint32_t kMainMenuScreenId = 0x01;
            constexpr char kInstantActionRtti[] = ".?AVcUI_InstantAction@@";
            constexpr size_t kIaMiddleOverlay = 0x148;

            // SKIRMISH button on Instant Action: top centre, between the corner Back and
            // Launch buttons (342 wide each), where DATABASE sits on Single Player. The
            // screen's own widgets start at y 124 (Select title).
            const Shell::Rect kButtonRect{ 535.5f, 4.0f, 369.0f, 68.0f };

            // ---- screen layout: SKIRMISH_LAYOUT in resources/ui/custom_widgets/mkscreens.py,
            // which paints osh_skirmish_center.png (1440x1080 design space). Keep in step.
            constexpr char kPanelTexture[] = "osh_skirmish_center.png";
            const Shell::Rect kTitleRect{ 470.0f, 132.0f, 500.0f, 56.0f };
            const Shell::Rect kSettingsBox{ 168.0f, 228.0f, 600.0f, 600.0f };
            // 2026-12-24: the map box grew 52 px for the map info lines the
            // stock multiplayer map screen shows (WORLD / SIZE / POWERUPS /
            // GEYSERS / SCRAP, from the map's own .des); the ship box shrank to
            // match and its preview square is 160x160.
            const Shell::Rect kMapBox{ 800.0f, 228.0f, 472.0f, 296.0f };
            const Shell::Rect kThumbRect{ 950.0f, 284.0f, 174.0f, 143.0f };  // <map>.bmp (108x89), ~1.6x
            const Shell::Rect kMapInfo1Rect{ 824.0f, 431.0f, 424.0f, 26.0f };  // "WORLD: ..  SIZE: .."
            const Shell::Rect kMapInfo2Rect{ 824.0f, 457.0f, 424.0f, 26.0f };  // "POWERUPS: ..  GEYSERS: ..  SCRAP: .."
            const Shell::Rect kMapInfo3Rect{ 824.0f, 483.0f, 424.0f, 26.0f };  // "SPAWNS: .."
            const Shell::Rect kShipBox{ 800.0f, 544.0f, 472.0f, 284.0f };
            constexpr float kHeaderInset = 24.0f, kHeaderH = 44.0f;
            constexpr float kRowX = 184.0f, kRowY = 288.0f, kRowPitch = 58.0f, kRowH = 50.0f;
            constexpr float kLabelW = 236.0f, kArrowW = 56.0f, kValueW = 200.0f, kGap = 8.0f;
            constexpr float kPrevX = kRowX + kLabelW + kGap;
            constexpr float kValueX = kPrevX + kArrowW + kGap;
            constexpr float kNextX = kValueX + kValueW + kGap;
            constexpr float kTextInset = 12.0f;  // captions start inside their wells
            constexpr float kTextTop = 13.0f;    // labels draw from the top: centre one line in a 50 slot
            const Shell::Rect kNoteRect{ 184.0f, 752.0f, 568.0f, 56.0f };
            // The map picker: arrows either side of the thumbnail, the map name
            // in the box header.
            const Shell::Rect kMapPrevRect{ 856.0f, 328.0f, 56.0f, 56.0f };
            const Shell::Rect kMapNextRect{ 1160.0f, 328.0f, 56.0f, 56.0f };
            // 2026-12-24: the 3D ship preview moved left inside the ship box so
            // the stock lobby's DESCRIPTION column (the ODF's <odf>.des lines:
            // HULL, AMMO, weapons) sits beside it.
            constexpr int kShipInfoLines = 6;
            const Shell::Rect kPreviewRect{ 840.0f, 592.0f, 160.0f, 160.0f };
            // 2026-12-24: the description column starts 14 px further left and
            // runs to the box edge (246 wide) so the longest weapon names
            // (CUPAC PLASMA STABBER) are not clipped.
            constexpr float kShipInfoX = 1002.0f, kShipInfoY = 592.0f, kShipInfoW = 246.0f, kShipInfoLineH = 26.0f;
            const Shell::Rect kShipPrevRect{ 856.0f, 764.0f, 56.0f, 56.0f };
            const Shell::Rect kShipNameRect{ 920.0f, 764.0f, 232.0f, 56.0f };
            const Shell::Rect kShipNextRect{ 1160.0f, 764.0f, 56.0f, 56.0f };
            const Shell::Rect kLaunchRect{ 535.0f, 856.0f, 370.0f, 68.0f };
            const Shell::Rect kStatusRect{ 280.0f, 936.0f, 880.0f, 40.0f };
            const Shell::Rect kBackRect{ 0.0f, 0.0f, 342.0f, 77.0f };
            constexpr float kBackTextOffset = 28.0f;
            // Over painted slots: flat hover / press fills only (database_screen.cpp kToolSkin).
            const Shell::ButtonSkin kToolSkin{ nullptr, "osh_tool_hv.png", "osh_tool_ck.png" };
            // Without the painted panel: the stock tab skin. The to-main-menu skin neither
            // draws nor takes clicks on a custom screen.
            const Shell::ButtonSkin kScreenSkin{ "MultiplayerModeButton_off.png", "MultiplayerModeButton_over.png",
                                                 "MultiplayerModeButton_on.png" };

            struct Faction
            {
                const char* name;
                const char* recycler;
            };
            const Faction kFactions[] = { { "NSDF", "avrecy" }, { "CCA", "svrecy" }, { "CRA", "cvrecy" },
                                          { "Black Dogs", "bvrecy" } };
            constexpr int kFactionCount = 4;

            // Stock strategy maps with at least two pspwn_1 spawn points.
            // multst24 has one (live: "map has 1 spawn point(s)"), so skirmish
            // would stay off there: not offered.
            const char* const kStockMaps[] = { "multst01", "multst02", "multst03", "multst04", "multst11", "multst12",
                                               "multst25", "multst26", "multst28", "multst29", "multst31",
                                               "multst32", "multst33", "multst34", "multst35" };
            constexpr int kStockMapCount = 15;
            // pspwn_1 spawn points per stock map (counted in the bzn files); a
            // second AI needs 3.
            const unsigned kStockSpawns[] = { 4, 2, 4, 2, 2, 4, 2, 4, 3, 3, 3, 2, 2, 4, 4 };

            struct Mode
            {
                const char* key;
                const char* label;
            };
            const Mode kModes[] = { { "aip", "Basic" }, { "units", "Dynamic" }, { "full", "Advanced" } };
            constexpr int kModeCount = 3;

            const int kScraps[] = { 20, 40, 60, 100 };
            constexpr int kScrapCount = 4;

            struct Ship
            {
                const char* odf;
                const char* name;
            };
            // Stock netveh.odf, by display name.
            const Ship kShips[] = {
                { "cvturr", "Adder" }, { "avtump", "Badger" }, { "bvtump", "BDog Badger" },
                { "bvltnk", "BDog Bobcat" }, { "bvhraz", "BDog Bomber" }, { "bvtank", "BDog Grizzly" },
                { "bsuser", "BDog Pilot" }, { "bvraz", "BDog Razor" }, { "avltnk", "Bobcat" },
                { "avltmp", "Bobcat EX" }, { "ssuser", "CCA Pilot" }, { "cvhmpa", "Chancellor" },
                { "csuser", "Chinese Pilot" }, { "bvrmpa", "Crimson Bastard" }, { "svtank", "Czar" },
                { "cvrckt", "Dragon" }, { "avlamp", "Eagle Lander" }, { "cvhtnk", "Emperor" },
                { "svfimp", "Flanker" }, { "svwamp", "Golem" }, { "svhraz", "Grendel" },
                { "avtank", "Grizzly" }, { "cvtmpa", "Kaksha" }, { "cvfigh", "Mongoose" },
                { "cvltnk", "Naga" }, { "asuser", "NSDF Pilot" }, { "svtump", "Pak" },
                { "cvhraz", "Phoenix" }, { "avfimp", "Razor" }, { "bvrdev", "Red Devil" },
                { "cvhmpb", "Regent" }, { "avwalk", "Sasquatch" }, { "avwamp", "Sasquatch AG" },
                { "bvrmpb", "Scarlet Git" }, { "avtamp", "Stealth Tank" }, { "svltnk", "Stoli" },
                { "avhrmp", "Thunderbolt" }, { "svrckt", "Tusker" }, { "cvhzmp", "Unix" },
                { "cvfimp", "Weasel" }, { "avrckt", "Wolverine" }, { "cvwamp", "Yeren" }, { "cvtnk", "Yeti" },
            };

            // The settings box rows first (BuildRow places row R at slot R),
            // then the map and ship pickers in their own boxes.
            enum Row
            {
                RowPlayer,
                RowPlayerTeam,
                RowAiRel,
                RowAi,
                RowAiDiff,
                RowMode,
                RowScrap,
                RowShareScrap,
                RowSharePilots,
                RowAiDelay,  // 1.1.0.166: AI build delay seconds (user)
                RowAi2,
                RowAi2Faction,
                RowAi2Diff,
                RowAi2Mode,
                RowAi3,
                RowAi3Faction,
                RowAi3Diff,
                RowAi3Mode,
                RowAi4,
                RowAi4Faction,
                RowAi4Diff,
                RowAi4Mode,
                RowMap,
                RowShip,
                RowCount
            };
            // 1.1.0.150: the settings box is a scrolling list. 8 slots (the
            // rows that fit above the note) show a window of g_State.order,
            // which RebuildOrder() builds from the picked map's spawn points
            // (1.1.0.151): the original 8 rows (with the second AI, as the
            // stock screen always showed it), plus the third AI rows on a
            // map with 4 spawns and the fourth AI rows on one with 5. The
            // scroll buttons in the box header move the window; the note
            // (the option explanation) stays where it is.
            constexpr int kSkirmishSlots = 8;


            // Difficulty choices: 0 = the game's own setting (key left out),
            // then Very Easy..Very Hard (ini 0..4).
            constexpr int kDiffCount = 6;
            const char* DiffLabel(int i);
            // Second AI: Off, Ally (with you), Enemy (with the first AI).
            constexpr int kAi2Count = 3;
            const char* const kAi2Keys[] = { "off", "ally", "enemy" };

            struct State
            {
                int map = 0;
                int player = 0;
                int playerTeam = 1;  // 1.1.0.158: the player's team number (1..N)
                int ai = 1;
                int aiDiff = 0;
                int ai1Team = 2;  // 1.1.0.156: team numbers - player is team 1; AIs pick 1..N (N = map spawns)
                int ai2 = 0;
                int ai2Faction = 2;
                int ai2Diff = 0;
                int ai3 = 0;
                int ai3Faction = 2;
                int ai3Diff = 0;
                int ai4 = 0;
                int ai4Faction = 2;
                int ai4Diff = 0;
                int ai2Mode = 1;  // 1.1.0.154: each extra AI's own AI mode (0 basic, 1 dynamic, 2 advanced)
                int ai3Mode = 1;
                int ai4Mode = 1;
                int scroll = 0;  // first visible entry of `order`
                std::vector<int> order;  // settings rows this map offers
                int mode = 1;
                int plan = 0;
                int scrap = 1;
                int shareScrap = 1;   // 1.1.0.191: team-mates pool scrap (ShareScrap; legacy ShareResources)
                int sharePilots = 1;  // 1.1.0.191: team-mates pool pilots (SharePilots)
                int aiDelay = 0;  // 1.1.0.166: AI build delay in seconds, 0 = off, steps of 10
                int ship = 0;                 // 0 = map default, else index into `ships` + 1
                std::vector<std::string> plans;
                // Stock lists plus any ini value they do not hold, kept as an
                // extra choice so LAUNCH never rewrites a value the player left.
                std::vector<Faction> factions;
                std::vector<int> scraps;
                std::vector<const Ship*> ships;  // for the player's faction
                std::deque<std::string> owned;   // text of the extra choices (stable addresses)
                std::deque<Ship> extraShips;
                void* values[RowCount] = {};
                void* slotLabel[kSkirmishSlots] = {};
                void* slotValue[kSkirmishSlots] = {};
                int slotRow[kSkirmishSlots] = { -1, -1, -1, -1, -1, -1, -1, -1 };
                void* status = nullptr;
                void* thumb = nullptr;
                std::string thumbTexture;  // what `thumb` shows now
                void* mapInfo1 = nullptr;  // map .des header line 1: WORLD, SIZE
                void* mapInfo2 = nullptr;  // map .des header line 2: POWERUPS, GEYSERS, SCRAP
                void* mapInfo3 = nullptr;  // spawn points (players the map holds)
                std::string mapInfoStem;   // stem the info lines were filled for
                void* shipInfo[kShipInfoLines] = {};  // the ship ODF's <odf>.des lines (lobby DESCRIPTION)
                std::string shipInfoOdf;   // ODF the ship info lines were filled for
                void* note = nullptr;
                bool previewOpen = false;
            };
            State g_State;
            void RebuildOrder();
            void* g_IaScreen = nullptr;
            bool g_Active = false;
            bool g_GaveUp = false;
            bool g_Launching = false;  // one LAUNCH per screen

            bool ReadPointerSeh(const void* object, size_t offset, void*& out)
            {
                out = nullptr;
                __try
                {
                    out = *reinterpret_cast<void* const*>(static_cast<const uint8_t*>(object) + offset);
                    return true;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return false;
                }
            }

            // ---- maps: the stock strategy maps, then workshop/addon ones ----
            struct MapChoice
            {
                std::string stem;   // lowercase, also the ini LastMap value
                std::string label;  // shown in the Map row
                bool stock;
                bool noScrap = false;  // no scrap pools found in the bzn
                unsigned spawns = 2;   // pspwn_1 spawn points
            };
            std::vector<MapChoice> g_Maps;

            std::string LowerAscii(std::string s)
            {
                for (char& ch : s)
                    ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
                return s;
            }

            // `key = "value"` from an addon ini (first match, any section).
            std::string IniField(const std::string& text, const char* key)
            {
                const std::string lower = LowerAscii(text);
                const std::string want = LowerAscii(key);
                for (size_t at = lower.find(want); at != std::string::npos; at = lower.find(want, at + 1))
                {
                    if (at > 0 && lower[at - 1] != '\n' && lower[at - 1] != ' ' && lower[at - 1] != '\t')
                        continue;
                    size_t p = at + want.size();
                    while (p < text.size() && (text[p] == ' ' || text[p] == '\t'))
                        ++p;
                    if (p >= text.size() || text[p] != '=')
                        continue;
                    ++p;
                    const size_t end = text.find_first_of("\r\n", p);
                    std::string v = text.substr(p, end == std::string::npos ? std::string::npos : end - p);
                    const size_t a = v.find_first_not_of(" \t\"");
                    const size_t b = v.find_last_not_of(" \t\"");
                    return a == std::string::npos ? std::string() : v.substr(a, b - a + 1);
                }
                return std::string();
            }

            bool ReadSmallFile(const std::filesystem::path& path, std::string& out, size_t cap)
            {
                std::ifstream in(path, std::ios::binary);
                if (!in)
                    return false;
                out.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
                if (out.size() > cap)
                    out.resize(cap);
                return true;
            }

            // A strategy map: <stem>.bzn whose mission class is MultSTMission,
            // beside a map ini that is not a "mod". Scripted maps (LuaMission
            // and others) are left out; their own Lua never runs here anyway.
            void AddWorkshopMapsIn(const std::filesystem::path& folder, std::set<std::string>& seen)
            {
                std::error_code ec;
                for (std::filesystem::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec))
                {
                    const std::filesystem::path& ini = it->path();
                    if (_wcsicmp(ini.extension().c_str(), L".ini") != 0)
                        continue;
                    const std::string stem = LowerAscii(ini.stem().string());
                    // Queued names and VFS records hold 16 bytes: "<stem>.lua" + NUL.
                    if (stem.empty() || stem.size() > 11 || seen.count(stem))
                        continue;
                    const std::filesystem::path bzn = folder / (stem + ".bzn");
                    if (!std::filesystem::is_regular_file(bzn, ec))
                        continue;
                    std::string iniText, bznText;
                    if (!ReadSmallFile(ini, iniText, 64 * 1024) || !ReadSmallFile(bzn, bznText, 8u * 1024 * 1024))
                        continue;
                    if (_stricmp(IniField(iniText, "mapType").c_str(), "mod") == 0)
                        continue;
                    // Co-op missions (CR's campaign ports and others) are also
                    // MultSTMission maps; their tag is the only difference.
                    const std::string tags = LowerAscii(IniField(iniText, "customtags"));
                    if (tags.find("coop") != std::string::npos || tags.find("co-op") != std::string::npos)
                        continue;
                    if (bznText.find("MultSTMission") == std::string::npos)
                        continue;
                    // Object ODF names are plain text in the bzn. Skirmish needs
                    // two pspwn_1 spawn points (checked again at load) and a
                    // geyser for each Recycler; custom geyser/scrap ODFs usually
                    // carry the word in their name or label.
                    const std::string lowerBzn = LowerAscii(bznText);
                    const auto has = [&](const char* token) { return lowerBzn.find(token) != std::string::npos; };
                    // A spawn point's ODF name stands alone; its label starts with
                    // the same text but goes on (binary: "pspwn_18_spawnpnt"), and
                    // a script string would continue with a quote. Only the
                    // NUL-terminated ODF name in the object stream counts (every
                    // stock map's pspwn_1 is followed by NUL: audit 2026-12-24).
                    unsigned spawns = 0;
                    for (size_t at = lowerBzn.find("pspwn_1"); at != std::string::npos;
                         at = lowerBzn.find("pspwn_1", at + 7))
                    {
                        const char next = at + 7 < lowerBzn.size() ? lowerBzn[at + 7] : '\0';
                        if (next == '\0')
                            ++spawns;
                    }
                    if (spawns < 2 || !(has("geiz") || has("geyser")))
                    {
                        Log(L"[SKIRMISHUI] map %hs left out: %hs (%u spawn point(s))\n", stem.c_str(),
                            spawns < 2 ? "fewer than 2 pspwn_1 spawn points" : "no geysers", spawns);
                        continue;
                    }
                    const bool noScrap = !(has("npscr") || has("scrap"));
                    std::string label = IniField(iniText, "missionName");
                    if (label.empty())
                        label = stem;
                    if (label.size() > 18)
                        label = label.substr(0, 16) + "..";
                    seen.insert(stem);
                    g_Maps.push_back({ stem, label, false, noScrap, spawns });
                }
            }

            void BuildMapList()
            {
                if (!g_Maps.empty())
                    return;
                std::set<std::string> seen;
                for (int i = 0; i < kStockMapCount; ++i)
                {
                    g_Maps.push_back({ kStockMaps[i], kStockMaps[i], true, false, kStockSpawns[i] });
                    seen.insert(kStockMaps[i]);
                }
                // Without CR's skirmish scripts a workshop map's own Lua would
                // run; offer workshop maps only when it can be replaced.
                if (!Hooks::AreSkirmishScriptsServed())
                {
                    Log(L"[SKIRMISHUI] workshop maps not offered: Campaign Reimagined's skirmish scripts are not served\n");
                    return;
                }
                // A single-player mount never finds a multiplayer map; the
                // mission mount bridge mounts it (Skirmish::MountLaunchedMap).
                if (!DeferredModableRebuild::MissionMountArmed() || !Skirmish::CanMountWorkshopMaps())
                {
                    Log(L"[SKIRMISHUI] workshop maps not offered: the mission mount bridge or its rows are unavailable\n");
                    return;
                }
                try
                {
                    // Not mission loads: keep them out of the BZN load trace.
                    const BznLoadTraceQuietScope quiet;
                    const auto gameDir = Assets::ResolveAssetRuntimeEnvironment().gameDir;
                    std::vector<std::filesystem::path> roots{ gameDir / "addon" };
                    for (auto& root : Assets::GetContentRootCandidates(gameDir))
                        roots.push_back(std::move(root));
                    std::error_code ec;
                    for (const auto& root : roots)
                    {
                        AddWorkshopMapsIn(root, seen);
                        for (std::filesystem::directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec))
                            if (it->is_directory(ec))
                                AddWorkshopMapsIn(it->path(), seen);
                    }
                }
                catch (...)
                {
                }
                Log(L"[SKIRMISHUI] maps: %u stock, %u workshop/addon\n", static_cast<unsigned>(kStockMapCount),
                    static_cast<unsigned>(g_Maps.size() - kStockMapCount));
            }

            std::string IniString(const char* key)
            {
                std::string value;
                if (!TryGetUserConfigString("Skirmish", key, value))
                    return std::string();
                return TrimAsciiCopy(value);
            }

            int FactionOf(const std::string& recycler, int fallback)
            {
                State& s = g_State;
                if (recycler.empty())
                    return fallback;
                for (size_t i = 0; i < s.factions.size(); ++i)
                    if (_stricmp(recycler.c_str(), s.factions[i].recycler) == 0)
                        return static_cast<int>(i);
                const char* text = s.owned.emplace_back(recycler).c_str();
                s.factions.push_back({ text, text });
                return static_cast<int>(s.factions.size()) - 1;
            }

            void RebuildShips()
            {
                State& s = g_State;
                s.ships.clear();
                const char letter = s.factions[s.player].recycler[0];
                for (const Ship& ship : kShips)
                    if (ship.odf[0] == letter)
                        s.ships.push_back(&ship);
            }

            void LoadState()
            {
                g_State = State();
                State& s = g_State;
                s.factions.assign(kFactions, kFactions + kFactionCount);
                s.scraps.assign(kScraps, kScraps + kScrapCount);
                BuildMapList();
                const std::string map = IniString("LastMap");
                for (size_t i = 0; i < g_Maps.size(); ++i)
                    if (_stricmp(map.c_str(), g_Maps[i].stem.c_str()) == 0)
                        s.map = static_cast<int>(i);
                RebuildOrder();
                s.player = FactionOf(IniString("PlayerRecycler"), 0);
                s.ai = FactionOf(IniString("AiRecycler"), 1);
                s.ai2Faction = FactionOf(IniString("Ai2Recycler"), 2);
                const auto diffOf = [](const std::string& v) {
                    if (v.empty())
                        return 0;
                    const int d = atoi(v.c_str());
                    return (d >= 0 && d <= 4 && v.find_first_not_of("0123456789") == std::string::npos) ? d + 1 : 0;
                };
                s.aiDiff = diffOf(IniString("AiDifficulty"));
                // 1.1.0.156: team numbers (0 = off for the extra AIs, 1 = the
                // player's team = ally). Legacy ally/enemy/off values still read.
                const auto teamOf = [](const std::string& v, int fallback) {
                    if (v.empty())
                        return fallback;
                    if (_stricmp(v.c_str(), "off") == 0)
                        return 0;
                    if (_stricmp(v.c_str(), "ally") == 0)
                        return 1;
                    if (_stricmp(v.c_str(), "enemy") == 0)
                        return 2;
                    if (v.find_first_not_of("0123456789") == std::string::npos)
                        return atoi(v.c_str());
                    return fallback;
                };
                s.playerTeam = teamOf(IniString("PlayerTeam"), 1);
                if (s.playerTeam < 1)
                    s.playerTeam = 1;
                s.ai1Team = teamOf(IniString("Ai1"), 2);
                if (s.ai1Team < 1)
                    s.ai1Team = 2;
                s.ai2Diff = diffOf(IniString("Ai2Difficulty"));
                s.ai2 = teamOf(IniString("Ai2"), 0);
                s.ai3Faction = FactionOf(IniString("Ai3Recycler"), 2);
                s.ai4Faction = FactionOf(IniString("Ai4Recycler"), 2);
                s.ai3Diff = diffOf(IniString("Ai3Difficulty"));
                s.ai4Diff = diffOf(IniString("Ai4Difficulty"));
                s.ai3 = teamOf(IniString("Ai3"), 0);
                s.ai4 = teamOf(IniString("Ai4"), 0);
                const auto aiModeOf = [&](const std::string& v) {
                    for (int i = 0; i < kModeCount; ++i)
                        if (_stricmp(v.c_str(), kModes[i].key) == 0)
                            return i;
                    return s.mode;  // first time: follow the first AI's mode
                };
                s.ai2Mode = aiModeOf(IniString("Ai2Mode"));
                s.ai3Mode = aiModeOf(IniString("Ai3Mode"));
                s.ai4Mode = aiModeOf(IniString("Ai4Mode"));
                const std::string mode = IniString("AiMode");
                for (int i = 0; i < kModeCount; ++i)
                    if (_stricmp(mode.c_str(), kModes[i].key) == 0)
                        s.mode = i;
                // "auto": the AI faction's own plan (skirm_<xx>.aip). The old
                // default inst01.aip builds CCA units only, so it reads as auto.
                s.plans.push_back("auto");
                const std::string plan = IniString("AiPlan");
                if (!plan.empty() && _stricmp(plan.c_str(), "inst01.aip") != 0 && _stricmp(plan.c_str(), "auto") != 0)
                {
                    s.plans.push_back(plan);
                    s.plan = 1;
                }
                {
                    const std::string legacyShare = IniString("ShareResources");
                    const std::string scrapIni = IniString("ShareScrap");
                    const std::string pilotsIni = IniString("SharePilots");
                    s.shareScrap = _stricmp((scrapIni.empty() ? legacyShare : scrapIni).c_str(), "0") == 0 ? 0 : 1;
                    s.sharePilots = _stricmp((pilotsIni.empty() ? legacyShare : pilotsIni).c_str(), "0") == 0 ? 0 : 1;
                }
                {
                    int d = atoi(IniString("AiBuildDelay").c_str());
                    if (d < 0)
                        d = 0;
                    if (d > 120)
                        d = 120;
                    s.aiDelay = (d / 10) * 10;
                }
                const int scrap = atoi(IniString("StartScrap").c_str());
                if (scrap > 0)
                {
                    bool known = false;
                    for (int i = 0; i < kScrapCount; ++i)
                        if (kScraps[i] == scrap)
                        {
                            s.scrap = i;
                            known = true;
                        }
                    if (!known)
                    {
                        s.scraps.push_back(scrap);
                        s.scrap = kScrapCount;
                    }
                }
                RebuildShips();
                const std::string ship = IniString("PlayerShip");
                for (size_t i = 0; i < s.ships.size(); ++i)
                    if (_stricmp(ship.c_str(), s.ships[i]->odf) == 0)
                        s.ship = static_cast<int>(i) + 1;
                if (!ship.empty() && s.ship == 0)
                {
                    const char* text = s.owned.emplace_back(ship).c_str();
                    s.ships.push_back(&s.extraShips.emplace_back(Ship{ text, text }));
                    s.ship = static_cast<int>(s.ships.size());
                }
            }

            // aiCore runs only from Campaign Reimagined's scripts; without them
            // every mode plays the build plan (Skirmish falls back on its own).
            bool AiCoreAvailable() { return Hooks::AreSkirmishScriptsServed(); }

            const char* ModeNote()
            {
                if (g_State.mode != 0 && !AiCoreAvailable())
                    return ShimText("openshim_ui:skirmish_note_nocr", "Needs Campaign Reimagined: plan used.");
                switch (g_State.mode)
                {
                case 0: return ShimText("openshim_ui:skirmish_note_basic", "Classic AI that follows its build plan.");
                case 1: return ShimText("openshim_ui:skirmish_note_dynamic", "Plan builds the base; aiCore leads units.");
                default: return ShimText("openshim_ui:skirmish_note_advanced", "aiCore builds, expands and attacks.");
                }
            }

            const char* DiffLabel(int i)
            {
                switch (i)
                {
                case 1: return ShimText("openshim_ui:skirmish_diff_0", "Very Easy");
                case 2: return ShimText("openshim_ui:skirmish_diff_1", "Easy");
                case 3: return ShimText("openshim_ui:skirmish_diff_2", "Normal");
                case 4: return ShimText("openshim_ui:skirmish_diff_3", "Hard");
                case 5: return ShimText("openshim_ui:skirmish_diff_4", "Very Hard");
                default: return ShimText("openshim_ui:skirmish_diff_game", "Game setting");
                }
            }

            // The note under the rows: the mode note, unless a second AI is
            // picked on a map with too few spawn points for it.
            const char* NoteText()
            {
                // 1.1.0.157: every AI row the map can host is offered, so the
                // note is the mode note again (no spawn-count warnings).
                return ModeNote();
            }

            std::string ValueText(int row)
            {
                const State& s = g_State;
                switch (row)
                {
                case RowMap: return g_Maps[s.map].label;
                case RowPlayer: return s.factions[s.player].name;
                case RowPlayerTeam: return std::string("Team ") + std::to_string(s.playerTeam);
                case RowAiRel: return std::string("Team ") + std::to_string(s.ai1Team);
                case RowAi: return s.factions[s.ai].name;
                case RowMode: return kModes[s.mode].label;
                case RowAiDiff: return DiffLabel(s.aiDiff);
                case RowAi2:
                    return s.ai2 == 0 ? std::string(ShimText("openshim_ui:skirmish_ai2_off", "Off"))
                                      : std::string("Team ") + std::to_string(s.ai2);
                case RowAi2Faction: return s.ai2 == 0 ? std::string("-") : std::string(s.factions[s.ai2Faction].name);
                case RowAi2Diff: return s.ai2 == 0 ? std::string("-") : std::string(DiffLabel(s.ai2Diff));
                case RowAi3:
                    return s.ai3 == 0 ? std::string(ShimText("openshim_ui:skirmish_ai2_off", "Off"))
                                      : std::string("Team ") + std::to_string(s.ai3);
                case RowAi3Faction: return s.ai3 == 0 ? std::string("-") : std::string(s.factions[s.ai3Faction].name);
                case RowAi3Diff: return s.ai3 == 0 ? std::string("-") : std::string(DiffLabel(s.ai3Diff));
                case RowAi4:
                    return s.ai4 == 0 ? std::string(ShimText("openshim_ui:skirmish_ai2_off", "Off"))
                                      : std::string("Team ") + std::to_string(s.ai4);
                case RowAi4Faction: return s.ai4 == 0 ? std::string("-") : std::string(s.factions[s.ai4Faction].name);
                case RowAi4Diff: return s.ai4 == 0 ? std::string("-") : std::string(DiffLabel(s.ai4Diff));
                case RowAi2Mode: return kModes[s.ai2Mode].label;
                case RowAi3Mode: return kModes[s.ai3Mode].label;
                case RowAi4Mode: return kModes[s.ai4Mode].label;
                case RowScrap: return std::to_string(s.scraps[s.scrap]);
                case RowShareScrap: return s.shareScrap ? std::string("Yes") : std::string("No");
                case RowSharePilots: return s.sharePilots ? std::string("Yes") : std::string("No");
                case RowAiDelay:
                    return s.aiDelay == 0 ? std::string("Off") : (std::to_string(s.aiDelay) + " s");
                case RowShip:
                    return s.ship == 0 ? std::string(ShimText("openshim_ui:skirmish_ship_default", "Map default"))
                                       : std::string(s.ships[s.ship - 1]->name);
                }
                return std::string();
            }

            // The ship box: the 3D model of the picked ship, or nothing for the map's own.
            // The stock lobby's DESCRIPTION column beside the preview: the lines of
            // the ship ODF's <odf>.des (HULL: .. / AMMO: .. / weapon names).
            void RefreshShipInfo()
            {
                State& s = g_State;
                if (s.shipInfo[0] == nullptr)
                    return;
                const std::string odf = s.ship != 0 ? std::string(s.ships[s.ship - 1]->odf) : std::string();
                if (odf == s.shipInfoOdf)
                    return;
                s.shipInfoOdf = odf;
                std::vector<std::string> lines;
                // The game's description loader cuts names at 15 chars. The
                // three pilots have no <odf>.des (asuser / ssuser / bsuser):
                // the game names their description after the pilot mesh
                // (aspilo / sspilo / bspilo - netveh.odf), so fall back to the
                // ship's mesh stem there (audit 2026-12-24: 40 of 43 ships have
                // <odf>.des, only the pilots do not).
                if (!odf.empty() && odf.size() + 4 <= 15 && DesReader::Bind())
                {
                    if (DesReader::ResourceExists(odf + ".des"))
                        lines = SkirmishShipInfo::Lines(DesReader::LoadPage(odf + ".des"), kShipInfoLines);
                    else
                    {
                        const std::string stem = VehiclePreview::MeshStemForOdf(s.ships[s.ship - 1]->odf);
                        if (!stem.empty() && stem != odf && stem.size() + 4 <= 15 &&
                            DesReader::ResourceExists(stem + ".des"))
                            lines = SkirmishShipInfo::Lines(DesReader::LoadPage(stem + ".des"), kShipInfoLines);
                    }
                }
                for (int i = 0; i < kShipInfoLines; ++i)
                    if (s.shipInfo[i])
                        Shell::SetLabelText(s.shipInfo[i],
                                            i < static_cast<int>(lines.size()) ? lines[i].c_str() : "");
            }

            void RefreshShip()
            {
                State& s = g_State;
                const bool picked = s.ship != 0;
                RefreshShipInfo();
                if (!s.previewOpen)
                    return;
                if (!picked || !VehiclePreview::Show(VehiclePreview::MeshStemForOdf(s.ships[s.ship - 1]->odf)))
                    VehiclePreview::Hide();
            }

            // The MP lobby's map picture: the stock <map>.bmp each map ships
            // (the /shellmap render). Hidden when the map has none.
            bool g_StatusIsScrapNote = false;
            bool g_StatusHasMessage = false;  // SetStatus text the note must not replace

            void RefreshThumb()
            {
                State& s = g_State;
                if (!s.thumb)
                    return;
                const std::string name = g_Maps[s.map].stem + ".bmp";
                const bool have = g_BzrFn_SetTextureOff && DesReader::ImageExists(name);
                if (have && s.thumbTexture != name)
                {
                    g_BzrFn_SetTextureOff(s.thumb, name.c_str());
                    s.thumbTexture = name;
                }
                if (g_BzrFn_UiSetActive)
                    g_BzrFn_UiSetActive(s.thumb, have ? 1 : 0);
                // The note owns the status line only while it shows; other
                // messages (off, single player only, write failed) stay.
                if (!s.status)
                    return;
                if (g_StatusHasMessage)
                    return;
                if (g_Maps[s.map].noScrap)
                {
                    Shell::SetLabelText(s.status, ShimText("openshim_ui:skirmish_map_no_scrap",
                                                           "No scrap pools on this map: slow economy."));
                    g_StatusIsScrapNote = true;
                }
                else if (g_StatusIsScrapNote)
                {
                    Shell::SetLabelText(s.status, "");
                    g_StatusIsScrapNote = false;
                }
            }

            // The map info lines under the thumbnail: the WORLD / SIZE / POWERUPS /
            // GEYSERS / SCRAP header the stock multiplayer map screen shows, read
            // from the map's own <stem>.des (the lobby briefing's reader).
            void RefreshMapInfo()
            {
                State& s = g_State;
                if ((!s.mapInfo1 && !s.mapInfo2 && !s.mapInfo3) || g_Maps.empty())
                    return;
                const std::string stem = g_Maps[s.map].stem;
                if (stem == s.mapInfoStem)
                    return;
                s.mapInfoStem = stem;
                SkirmishMapInfo::Info info;
                // The game's description loader cuts names at 15 chars
                // (BriefingPagesPolicy::kMaxNameLength).
                const std::string file = stem + ".des";
                if (file.size() <= 15 && DesReader::Bind() && DesReader::ResourceExists(file))
                    info = SkirmishMapInfo::ParseHeader(DesReader::LoadPage(file));
                SkirmishMapInfo::FillPlaceholders(stem, info);
                if (s.mapInfo1)
                    Shell::SetLabelText(s.mapInfo1, SkirmishMapInfo::Compose(info, 1).c_str());
                if (s.mapInfo2)
                    Shell::SetLabelText(s.mapInfo2, SkirmishMapInfo::Compose(info, 2).c_str());
                if (s.mapInfo3)
                {
                    char text[32] = {};
                    _snprintf_s(text, _TRUNCATE, "SPAWNS: %u", g_Maps[s.map].spawns);
                    Shell::SetLabelText(s.mapInfo3, text);
                }
            }

            void RefreshSlots();  // 1.1.0.150 (defined with the scrolling list below)

            void RefreshRow(int row)
            {
                // Instrumentation (2026-12-24): log any row refresh that takes
                // 100 ms or more (label set, thumbnail, ship preview, notes).
                LARGE_INTEGER t0, t1;
                QueryPerformanceCounter(&t0);
                if (row == RowMap)
                {
                    RefreshThumb();
                    RefreshMapInfo();
                }
                if (g_State.values[row])
                    Shell::SetLabelText(g_State.values[row], ValueText(row).c_str());
                if (row == RowShip)
                    RefreshShip();
                // 1.1.0.152: every refresh re-fills the scrolling slots, so a
                // map change (which rebuilds the row order) updates the rows on
                // screen at once instead of leaving the previous map's list.
                RefreshSlots();
                QueryPerformanceCounter(&t1);
                static LARGE_INTEGER rFreq = {};
                if (!rFreq.QuadPart)
                    QueryPerformanceFrequency(&rFreq);
                const double ms = 1000.0 * static_cast<double>(t1.QuadPart - t0.QuadPart) /
                                  static_cast<double>(rFreq.QuadPart);
                if (ms >= 100.0)
                    Log(L"[SKIRMISHUI] SLOW RefreshRow %d %.0f ms\n", row, ms);
            }

            void RefreshAll()
            {
                for (int r = 0; r < RowCount; ++r)
                    RefreshRow(r);
            }

            int Wrap(int value, int step, int count)
            {
                return ((value + step) % count + count) % count;
            }

            // 1.1.0.156: how many teams the picked map holds (its spawn points;
            // a 4-spawn map offers teams 1-4, a 3-spawn map 1-3).
            int TeamCount()
            {
                const unsigned spawns = g_Maps.empty() ? 0u : g_Maps[g_State.map].spawns;
                return spawns >= 1 ? static_cast<int>(spawns) : 2;
            }

            void CycleRow(int R, int step)
            {
                State& s = g_State;
                switch (R)
                {
                case RowMap:
                    s.map = Wrap(s.map, step, static_cast<int>(g_Maps.size()));
                    RebuildOrder();
                    break;
                case RowPlayer:
                    s.player = Wrap(s.player, step, static_cast<int>(s.factions.size()));
                    RebuildShips();
                    s.ship = 0;  // ships are per faction
                    RefreshRow(RowShip);
                    break;
                case RowPlayerTeam:
                {
                    const int n = TeamCount();
                    s.playerTeam = ((s.playerTeam - 1 + step) % n + n) % n + 1;
                    break;
                }
                case RowAiRel:
                {
                    const int n = TeamCount();
                    s.ai1Team = ((s.ai1Team - 1 + step) % n + n) % n + 1;
                    break;
                }
                case RowAi: s.ai = Wrap(s.ai, step, static_cast<int>(s.factions.size())); break;
                case RowMode: s.mode = Wrap(s.mode, step, kModeCount); break;
                case RowAiDiff: s.aiDiff = Wrap(s.aiDiff, step, kDiffCount); break;
                case RowAi2:
                    s.ai2 = Wrap(s.ai2, step, TeamCount() + 1);
                    RefreshRow(RowAi2Faction);
                    RefreshRow(RowAi2Diff);
                    break;
                case RowAi2Faction:
                    if (s.ai2 != 0)
                        s.ai2Faction = Wrap(s.ai2Faction, step, static_cast<int>(s.factions.size()));
                    break;
                case RowAi2Diff:
                    if (s.ai2 != 0)
                        s.ai2Diff = Wrap(s.ai2Diff, step, kDiffCount);
                    break;
                case RowAi3:
                    s.ai3 = Wrap(s.ai3, step, TeamCount() + 1);
                    RefreshRow(RowAi3Faction);
                    RefreshRow(RowAi3Diff);
                    break;
                case RowAi3Faction:
                    if (s.ai3 != 0)
                        s.ai3Faction = Wrap(s.ai3Faction, step, static_cast<int>(s.factions.size()));
                    break;
                case RowAi3Diff:
                    if (s.ai3 != 0)
                        s.ai3Diff = Wrap(s.ai3Diff, step, kDiffCount);
                    break;
                case RowAi4:
                    s.ai4 = Wrap(s.ai4, step, TeamCount() + 1);
                    RefreshRow(RowAi4Faction);
                    RefreshRow(RowAi4Diff);
                    break;
                case RowAi4Faction:
                    if (s.ai4 != 0)
                        s.ai4Faction = Wrap(s.ai4Faction, step, static_cast<int>(s.factions.size()));
                    break;
                case RowAi4Diff:
                    if (s.ai4 != 0)
                        s.ai4Diff = Wrap(s.ai4Diff, step, kDiffCount);
                    break;
                case RowAi2Mode: s.ai2Mode = Wrap(s.ai2Mode, step, kModeCount); break;
                case RowAi3Mode: s.ai3Mode = Wrap(s.ai3Mode, step, kModeCount); break;
                case RowAi4Mode: s.ai4Mode = Wrap(s.ai4Mode, step, kModeCount); break;
                case RowScrap: s.scrap = Wrap(s.scrap, step, static_cast<int>(s.scraps.size())); break;
                case RowShareScrap: s.shareScrap = 1 - s.shareScrap; break;
                case RowSharePilots: s.sharePilots = 1 - s.sharePilots; break;
                // 1.1.0.184: both arrows cycle the 13 values (Off, 10 .. 120 s) like every
                // other row; the old code ignored `step` and only ever added 10.
                case RowAiDelay: s.aiDelay = Wrap(s.aiDelay / 10, step, 13) * 10; break;
                case RowShip: s.ship = Wrap(s.ship, step, static_cast<int>(s.ships.size()) + 1); break;
                }
                RefreshRow(R);
            }

            // A settings slot (0..7) holds the row at scroll + slot; its arrows
            // cycle whatever row is in the slot now.
            void CycleSlot(int slot, int step)
            {
                const int row = g_State.slotRow[slot];
                if (row >= 0)
                    CycleRow(row, step);
            }

            template <int K>
            void __cdecl OnSlotPrev()
            {
                CycleSlot(K, -1);
            }

            template <int K>
            void __cdecl OnSlotNext()
            {
                CycleSlot(K, 1);
            }

            template <int R>
            void __cdecl OnCycle(int step)
            {
                // Instrumentation (2026-12-24): the whole click handler timed.
                LARGE_INTEGER c0, c1;
                QueryPerformanceCounter(&c0);
                State& s = g_State;
                CycleRow(R, step);
                QueryPerformanceCounter(&c1);
                static LARGE_INTEGER cFreq = {};
                if (!cFreq.QuadPart)
                    QueryPerformanceFrequency(&cFreq);
                const double ms = 1000.0 * static_cast<double>(c1.QuadPart - c0.QuadPart) /
                                  static_cast<double>(cFreq.QuadPart);
                if (ms >= 100.0)
                    Log(L"[SKIRMISHUI] SLOW cycle row %d step %d %.0f ms (ship %d of %u)\n", static_cast<int>(R), step,
                        ms, s.ship, static_cast<unsigned>(s.ships.size()));
            }

            template <int R>
            void __cdecl OnPrev()
            {
                OnCycle<R>(-1);
            }

            template <int R>
            void __cdecl OnNext()
            {
                OnCycle<R>(1);
            }

            void SetStatus(const char* text)
            {
                if (g_State.status)
                    Shell::SetLabelText(g_State.status, text);
                g_StatusIsScrapNote = false;
                g_StatusHasMessage = text && *text;
            }

            void __cdecl OnBackClicked()
            {
                Shell::Back(Shell::LiveScreen(Shell::kSkirmishScreenId));
            }

            void __cdecl OnLaunchClicked()
            {
                const State& s = g_State;
                if (g_Launching)
                    return;
                if (!Skirmish::IsActive())
                {
                    SetStatus(ShimText("openshim_ui:skirmish_off", "Skirmish is off: set [Skirmish] Enabled = 1 and restart"));
                    return;
                }
                if (!IsSinglePlayerSession())
                {
                    SetStatus(ShimText("openshim_ui:skirmish_sp_only", "Skirmish is single player only."));
                    return;
                }
                const std::string scrap = std::to_string(s.scraps[s.scrap]);
                const std::string plan = s.plans[s.plan];
                const char* ship = s.ship == 0 ? "" : s.ships[s.ship - 1]->odf;
                // Difficulty "Game setting" writes -1 (an empty value would read
                // as 0, Very Easy): both sides then use the game's difficulty.
                const std::string aiDiff = std::to_string(s.aiDiff - 1);
                const std::string ai2Diff = std::to_string(s.ai2Diff - 1);
                const std::string ai3Diff = std::to_string(s.ai3Diff - 1);
                const std::string ai4Diff = std::to_string(s.ai4Diff - 1);
                const std::string playerTeamStr = std::to_string(s.playerTeam);
                const std::string ai1Team = std::to_string(s.ai1Team);
                const std::string ai2Team = std::to_string(s.ai2);
                const std::string ai3Team = std::to_string(s.ai3);
                const std::string ai4Team = std::to_string(s.ai4);
                const std::string aiDelayStr = std::to_string(s.aiDelay);
                const ShimConfigValue values[] = {
                    { "Skirmish", "PlayerRecycler", s.factions[s.player].recycler },
                    { "Skirmish", "PlayerTeam", playerTeamStr.c_str() },
                    { "Skirmish", "Ai1", ai1Team.c_str() },
                    { "Skirmish", "AiRecycler", s.factions[s.ai].recycler },
                    { "Skirmish", "AiDifficulty", aiDiff.c_str() },
                    { "Skirmish", "Ai2", ai2Team.c_str() },
                    { "Skirmish", "Ai2Recycler", s.factions[s.ai2Faction].recycler },
                    { "Skirmish", "Ai2Difficulty", ai2Diff.c_str() },
                    { "Skirmish", "Ai3", ai3Team.c_str() },
                    { "Skirmish", "Ai3Recycler", s.factions[s.ai3Faction].recycler },
                    { "Skirmish", "Ai3Difficulty", ai3Diff.c_str() },
                    { "Skirmish", "Ai4", ai4Team.c_str() },
                    { "Skirmish", "Ai4Recycler", s.factions[s.ai4Faction].recycler },
                    { "Skirmish", "Ai4Difficulty", ai4Diff.c_str() },
                    { "Skirmish", "Ai2Mode", kModes[s.ai2Mode].key },
                    { "Skirmish", "Ai3Mode", kModes[s.ai3Mode].key },
                    { "Skirmish", "Ai4Mode", kModes[s.ai4Mode].key },
                    { "Skirmish", "AiMode", kModes[s.mode].key },
                    { "Skirmish", "AiPlan", plan.c_str() },
                    { "Skirmish", "StartScrap", scrap.c_str() },
                    { "Skirmish", "ShareScrap", s.shareScrap ? "1" : "0" },
                    { "Skirmish", "SharePilots", s.sharePilots ? "1" : "0" },
                    { "Skirmish", "ShareResources", (s.shareScrap && s.sharePilots) ? "1" : "0" },
                    { "Skirmish", "AiBuildDelay", aiDelayStr.c_str() },
                    { "Skirmish", "PlayerShip", ship },
                    { "Skirmish", "LastMap", g_Maps[s.map].stem.c_str() },
                };
                if (!WriteShimUserConfigValues(values, sizeof(values) / sizeof(values[0])))
                {
                    SetStatus(ShimText("openshim_ui:skirmish_write_failed", "Could not save openshim.ini."));
                    return;
                }
                Skirmish::ReloadConfig();
                const MapChoice& map = g_Maps[s.map];
                Skirmish::SetLaunchedMap(map.stock ? "" : map.stem.c_str());
                const std::string bzn = map.stem + ".bzn";
                const char* why = nullptr;
                if (!IaLaunch::Launch(bzn.c_str(), &why))
                {
                    Skirmish::SetLaunchedMap("");
                    Log(L"[SKIRMISHUI] launch of %hs failed: %hs\n", bzn.c_str(), why ? why : "unknown");
                    SetStatus(why ? why : "Launch failed.");
                    return;
                }
                Skirmish::NoteSkirmishLaunched();  // 1.1.0.160: fresh skirmish, not a loaded save
                g_Launching = true;
                Log(L"[SKIRMISHUI] launched %hs\n", bzn.c_str());
            }

            // ---- build ----

            const char* RowLabel(int row)
            {
                switch (row)
                {
                case RowMap: return ShimText("openshim_ui:skirmish_row_map", "Map");
                case RowPlayer: return ShimText("openshim_ui:skirmish_row_player", "Your faction");
                case RowPlayerTeam: return ShimText("openshim_ui:skirmish_row_player_team", "Your team");
                case RowAiRel: return ShimText("openshim_ui:skirmish_row_ai_rel", "First AI team");
                case RowAi: return ShimText("openshim_ui:skirmish_row_ai", "First AI faction");
                case RowAiDiff: return ShimText("openshim_ui:skirmish_row_ai_diff", "First AI difficulty");
                case RowMode: return ShimText("openshim_ui:skirmish_row_mode", "First AI mode");
                case RowAi2: return ShimText("openshim_ui:skirmish_row_ai2", "Second AI team");
                case RowAi2Faction: return ShimText("openshim_ui:skirmish_row_ai2_faction", "Second AI faction");
                case RowAi2Diff: return ShimText("openshim_ui:skirmish_row_ai2_diff", "Second AI difficulty");
                case RowAi3: return ShimText("openshim_ui:skirmish_row_ai3", "Third AI team");
                case RowAi3Faction: return ShimText("openshim_ui:skirmish_row_ai3_faction", "Third AI faction");
                case RowAi3Diff: return ShimText("openshim_ui:skirmish_row_ai3_diff", "Third AI difficulty");
                case RowAi4: return ShimText("openshim_ui:skirmish_row_ai4", "Fourth AI team");
                case RowAi4Faction: return ShimText("openshim_ui:skirmish_row_ai4_faction", "Fourth AI faction");
                case RowAi4Diff: return ShimText("openshim_ui:skirmish_row_ai4_diff", "Fourth AI difficulty");
                case RowAi2Mode: return ShimText("openshim_ui:skirmish_row_ai2_mode", "Second AI mode");
                case RowAi3Mode: return ShimText("openshim_ui:skirmish_row_ai3_mode", "Third AI mode");
                case RowAi4Mode: return ShimText("openshim_ui:skirmish_row_ai4_mode", "Fourth AI mode");
                case RowScrap: return ShimText("openshim_ui:skirmish_row_scrap", "Start scrap");
                case RowShareScrap: return ShimText("openshim_ui:skirmish_row_share_scrap", "Share scrap");
                case RowSharePilots: return ShimText("openshim_ui:skirmish_row_share_pilots", "Share pilots");
                case RowAiDelay: return ShimText("openshim_ui:skirmish_row_ai_delay", "AI build delay");
                default: return ShimText("openshim_ui:skirmish_row_ship", "Starting ship");
                }
            }

            struct Containers
            {
                void* panel;     // the full-screen overlay: layout space for everything
                void* settings;  // parent of the settings box widgets
                void* map;       // parent of the map box widgets
                void* ship;      // parent of the ship box widgets
                const Shell::ButtonSkin* skin;
            };

            Shell::Rect Inset(const Shell::Rect& r)
            {
                return { r.x + kTextInset, r.y + kTextTop, r.w - 2.0f * kTextInset, r.h - kTextTop };
            }

            void AddArrows(const Containers& c, void* parent, int row, const Shell::Rect& prev, const Shell::Rect& next,
                           void(__cdecl* onPrev)(), void(__cdecl* onNext)())
            {
                char name[48] = {};
                _snprintf_s(name, _TRUNCATE, "OpenShimSkirmish_Prev%d", row);
                Shell::AddButton(parent, c.panel, name, prev, "<", *c.skin, 1.0f, 0.0f, onPrev);
                _snprintf_s(name, _TRUNCATE, "OpenShimSkirmish_Next%d", row);
                Shell::AddButton(parent, c.panel, name, next, ">", *c.skin, 1.0f, 0.0f, onNext);
            }

            template <int R>
            void BuildRow(const Containers& c)
            {
                const float y = kRowY + kRowPitch * static_cast<float>(R);
                char name[48] = {};
                _snprintf_s(name, _TRUNCATE, "OpenShimSkirmish_Label%d", R);
                Shell::AddLabel(c.settings, c.panel, name, Inset({ kRowX, y, kLabelW, kRowH }), RowLabel(R));
                _snprintf_s(name, _TRUNCATE, "OpenShimSkirmish_Value%d", R);
                g_State.values[R] =
                    Shell::AddLabel(c.settings, c.panel, name, Inset({ kValueX, y, kValueW, kRowH }), "");
                AddArrows(c, c.settings, R, { kPrevX, y, kArrowW, kRowH }, { kNextX, y, kArrowW, kRowH }, &OnPrev<R>,
                          &OnNext<R>);
            }

            void AddHeader(const Containers& c, void* parent, const char* name, const Shell::Rect& box, const char* text)
            {
                Shell::AddLabel(parent, c.panel, name, { box.x + kHeaderInset, box.y, box.w - 2.0f * kHeaderInset, kHeaderH },
                                text);
            }

            // Without the painted panel: a plate per box. A plate takes input before its
            // later siblings, so each box's widgets are its children (campaign_reset.cpp).
            void* BoxContainer(void* panel, const char* name, const Shell::Rect& box, bool painted)
            {
                if (painted || !Shell::IsTextureDeployed("uiplate.png"))
                    return panel;
                void* plate = Shell::AddPanel(panel, panel, name, box, "uiplate.png", Shell::kControlFlags);
                return plate ? plate : panel;
            }

            // 1.1.0.150: a scrolling settings slot (K = 0..7): label, value and
            // arrows at the row's fixed y; its text comes from RefreshSlots.
            template <int K>
            void BuildSlot(const Containers& c)
            {
                const float y = kRowY + kRowPitch * static_cast<float>(K);
                char name[48] = {};
                _snprintf_s(name, _TRUNCATE, "OpenShimSkirmish_Label%d", K);
                g_State.slotLabel[K] = Shell::AddLabel(c.settings, c.panel, name, Inset({ kRowX, y, kLabelW, kRowH }), "");
                _snprintf_s(name, _TRUNCATE, "OpenShimSkirmish_Value%d", K);
                g_State.slotValue[K] =
                    Shell::AddLabel(c.settings, c.panel, name, Inset({ kValueX, y, kValueW, kRowH }), "");
                AddArrows(c, c.settings, K, { kPrevX, y, kArrowW, kRowH }, { kNextX, y, kArrowW, kRowH }, &OnSlotPrev<K>,
                          &OnSlotNext<K>);
            }

            // 1.1.0.151: the rows the settings box offers for the picked map.
            // Two spawns: the original screen (its 8 rows, second AI included,
            // with the note when it does not fit). Four spawns add the third AI
            // rows; five add the fourth AI rows.
            void RebuildOrder()
            {
                State& s = g_State;
                const unsigned spawns = g_Maps.empty() ? 0u : g_Maps[s.map].spawns;
                // 1.1.0.153 (user): Start scrap first, then faction/AI/mode, and
                // AI mode before AI difficulty (difficulty only sets what things
                // cost; the mode is what the AI does).
                // 1.1.0.157 (user): the rows follow the teams the map's spawn
                // points hold. 2 spawns: the player and the first AI only.
                // 3 spawns add the second AI rows, 4 the third AI rows, 5+ the
                // fourth AI rows.
                static const int kBase[] = { RowScrap, RowShareScrap, RowSharePilots, RowAiDelay, RowPlayer,
                                             RowPlayerTeam, RowAiRel, RowAi, RowAiDiff, RowMode };
                static const int kSecond[] = { RowAi2, RowAi2Faction, RowAi2Diff, RowAi2Mode };
                static const int kThird[] = { RowAi3, RowAi3Faction, RowAi3Diff, RowAi3Mode };
                static const int kFourth[] = { RowAi4, RowAi4Faction, RowAi4Diff, RowAi4Mode };
                s.order.assign(kBase, kBase + 10);
                if (spawns >= 3)
                    s.order.insert(s.order.end(), kSecond, kSecond + 4);
                if (spawns >= 4)
                    s.order.insert(s.order.end(), kThird, kThird + 4);
                if (spawns >= 5)
                    s.order.insert(s.order.end(), kFourth, kFourth + 4);
                // 1.1.0.156: team numbers clamp to the map's team count (its
                // spawn points).
                const int teamCount = spawns >= 1 ? static_cast<int>(spawns) : 2;
                if (s.playerTeam < 1)
                    s.playerTeam = 1;
                if (s.playerTeam > teamCount)
                    s.playerTeam = teamCount;
                if (s.ai1Team < 1)
                    s.ai1Team = 1;
                if (s.ai1Team > teamCount)
                    s.ai1Team = teamCount;
                if (s.ai2 > teamCount)
                    s.ai2 = teamCount;
                if (s.ai3 > teamCount)
                    s.ai3 = teamCount;
                if (s.ai4 > teamCount)
                    s.ai4 = teamCount;
                const int maxScroll = static_cast<int>(s.order.size()) - kSkirmishSlots;
                if (s.scroll > maxScroll)
                    s.scroll = maxScroll;
                if (s.scroll < 0)
                    s.scroll = 0;
            }

            // Every slot's label + value from the window at g_State.scroll, and
            // the note (the option explanation) stays under the rows.
            void RefreshSlots()
            {
                State& s = g_State;
                const int count = static_cast<int>(s.order.size());
                for (int k = 0; k < kSkirmishSlots; ++k)
                {
                    const int idx = s.scroll + k;
                    const int row = idx < count ? s.order[idx] : -1;
                    s.slotRow[k] = row;
                    if (s.slotLabel[k])
                        Shell::SetLabelText(s.slotLabel[k], row < 0 ? "" : RowLabel(row));
                    if (s.slotValue[k])
                        Shell::SetLabelText(s.slotValue[k], row < 0 ? "" : ValueText(row).c_str());
                }
                if (s.note)
                    Shell::SetLabelText(s.note, NoteText());
            }

            void __cdecl OnScrollUp()
            {
                if (g_State.scroll > 0)
                    --g_State.scroll;
                RefreshSlots();
            }

            void __cdecl OnScrollDown()
            {
                if (g_State.scroll < static_cast<int>(g_State.order.size()) - kSkirmishSlots)
                    ++g_State.scroll;
                RefreshSlots();
            }

            bool BuildSkirmishScreen(void* screen)
            {
                g_Launching = false;
                LoadState();
                const bool painted = Shell::IsTextureDeployed(kPanelTexture) &&
                                     Shell::IsTextureDeployed("osh_tool_hv.png") &&
                                     Shell::IsTextureDeployed("osh_tool_ck.png");
                if (!painted)
                    Log(L"[SKIRMISHUI] painted panel not deployed; plates and stock skins\n");
                void* panel = Shell::AddPanel(screen, nullptr, "OpenShimSkirmish_Overlay",
                                              { 0.0f, 0.0f, 1440.0f, 1080.0f }, painted ? kPanelTexture : nullptr);
                if (!panel)
                    return false;
                Containers c{ panel, nullptr, nullptr, nullptr, painted ? &kToolSkin : &kScreenSkin };
                c.settings = BoxContainer(panel, "OpenShimSkirmish_SettingsPlate", kSettingsBox, painted);
                c.map = BoxContainer(panel, "OpenShimSkirmish_MapPlate", kMapBox, painted);
                c.ship = BoxContainer(panel, "OpenShimSkirmish_ShipPlate", kShipBox, painted);
                Shell::AddLabel(panel, panel, "OpenShimSkirmish_Title", kTitleRect,
                                ShimText("openshim_ui:skirmish_title", "SKIRMISH"), Shell::kTitleLabelFlags);

                AddHeader(c, c.settings, "OpenShimSkirmish_SettingsHeader", kSettingsBox,
                          ShimText("openshim_ui:skirmish_settings", "BATTLE"));
                BuildSlot<0>(c);
                BuildSlot<1>(c);
                BuildSlot<2>(c);
                BuildSlot<3>(c);
                BuildSlot<4>(c);
                BuildSlot<5>(c);
                BuildSlot<6>(c);
                BuildSlot<7>(c);
                {
                    // The list scroll buttons in the BATTLE header (1.1.0.150).
                    const float sx = kSettingsBox.x + kSettingsBox.w - 2.0f * kArrowW - 24.0f;
                    Shell::AddButton(c.settings, c.panel, "OpenShimSkirmish_ScrollUp",
                                     { sx, kSettingsBox.y + 2.0f, kArrowW, kHeaderH - 6.0f }, "^", *c.skin, 1.0f, 0.0f,
                                     &OnScrollUp);
                    Shell::AddButton(c.settings, c.panel, "OpenShimSkirmish_ScrollDown",
                                     { sx + kArrowW + 8.0f, kSettingsBox.y + 2.0f, kArrowW, kHeaderH - 6.0f }, "v", *c.skin,
                                     1.0f, 0.0f, &OnScrollDown);
                }
                g_State.note = Shell::AddLabel(c.settings, panel, "OpenShimSkirmish_Note", Inset(kNoteRect), "");

                AddHeader(c, c.ship, "OpenShimSkirmish_ShipHeader", kShipBox,
                          ShimText("openshim_ui:skirmish_row_ship", "Starting ship"));
                // The 3D model sits in the preview square; before the ship labels so
                // they draw over nothing of it.
                g_State.previewOpen = false;
                VehiclePreview::Open(c.ship, kPreviewRect, "OpenShimSkirmish_Preview");
                g_State.previewOpen = true;
                g_State.values[RowShip] =
                    Shell::AddLabel(c.ship, panel, "OpenShimSkirmish_ValueShip", Inset(kShipNameRect), "");
                AddArrows(c, c.ship, RowShip, kShipPrevRect, kShipNextRect, &OnPrev<RowShip>, &OnNext<RowShip>);
                // The vehicle description beside the preview (2026-12-24): the
                // lobby's DESCRIPTION column, the ship ODF's <odf>.des lines.
                for (int i = 0; i < kShipInfoLines; ++i)
                {
                    char name[48] = {};
                    _snprintf_s(name, _TRUNCATE, "OpenShimSkirmish_ShipInfo%d", i);
                    g_State.shipInfo[i] = Shell::AddLabel(
                        c.ship, panel, name,
                        { kShipInfoX, kShipInfoY + kShipInfoLineH * static_cast<float>(i), kShipInfoW, kShipInfoLineH },
                        "");
                }
                g_State.shipInfoOdf.clear();

                // The map box header is the picked map's name.
                g_State.values[RowMap] = Shell::AddLabel(
                    c.map, panel, "OpenShimSkirmish_ValueMap",
                    { kMapBox.x + kHeaderInset, kMapBox.y, kMapBox.w - 2.0f * kHeaderInset, kHeaderH }, "");
                g_State.thumb = Shell::AddPanel(c.map, panel, "OpenShimSkirmish_Thumb", kThumbRect, nullptr,
                                               Shell::kControlFlags);
                AddArrows(c, c.map, RowMap, kMapPrevRect, kMapNextRect, &OnPrev<RowMap>, &OnNext<RowMap>);
                // Map info under the thumbnail (2026-12-24): the stock MP screen's
                // WORLD / SIZE / POWERUPS / GEYSERS / SCRAP lines from the map .des.
                g_State.mapInfo1 = Shell::AddLabel(c.map, panel, "OpenShimSkirmish_MapInfo1", kMapInfo1Rect, "");
                g_State.mapInfo2 = Shell::AddLabel(c.map, panel, "OpenShimSkirmish_MapInfo2", kMapInfo2Rect, "");
                g_State.mapInfo3 = Shell::AddLabel(c.map, panel, "OpenShimSkirmish_MapInfo3", kMapInfo3Rect, "");
                g_State.mapInfoStem.clear();

                Shell::AddButton(panel, panel, "OpenShimSkirmish_Launch", kLaunchRect,
                                 ShimText("openshim_ui:skirmish_launch", "LAUNCH"), *c.skin, 1.0f, 0.0f,
                                 &OnLaunchClicked);
                g_State.status = Shell::AddLabel(panel, panel, "OpenShimSkirmish_Status", kStatusRect, "");
                g_StatusIsScrapNote = false;
                g_StatusHasMessage = false;
                if (!Skirmish::IsActive())
                    SetStatus(ShimText("openshim_ui:skirmish_off", "Skirmish is off: set [Skirmish] Enabled = 1 and restart"));
                const bool back = Shell::AddButton(panel, nullptr, "OpenShimSkirmish_Back", kBackRect,
                                                   ShimText("openshim_ui:back", "Back"), Shell::kSkinTopCorner, 1.0f,
                                                   kBackTextOffset, &OnBackClicked) != nullptr;
                RefreshAll();
                // Build diagnostic (1.1.0.134): the shipped screen came up with its
                // painted panel but no label text; record what the build produced.
                {
                    int haveValues = 0;
                    for (int r = 0; r < RowCount; ++r)
                        if (g_State.values[r])
                            ++haveValues;
                    Log(L"[SKIRMISHUI] build: values %d/%d note %d status %d thumb %d preview %d back %d painted %d\n",
                        haveValues, static_cast<int>(RowCount), g_State.note ? 1 : 0, g_State.status ? 1 : 0,
                        g_State.thumb ? 1 : 0, g_State.previewOpen ? 1 : 0, back ? 1 : 0, painted ? 1 : 0);
                }
                return back;
            }

            void OnSkirmishClosed(void*)
            {
                VehiclePreview::CloseFor("OpenShimSkirmish_Preview");
                g_State = State();
            }

            void OnSkirmishTick(void*)
            {
                // Instrumentation (2026-12-24): a stall in the shell frame loop shows
                // as a long gap between ticks. Log gaps of 500 ms and more.
                static LARGE_INTEGER s_Freq = {};
                static LARGE_INTEGER s_Last = {};
                if (!s_Freq.QuadPart)
                    QueryPerformanceFrequency(&s_Freq);
                LARGE_INTEGER now;
                QueryPerformanceCounter(&now);
                if (s_Last.QuadPart)
                {
                    const double gap = 1000.0 * static_cast<double>(now.QuadPart - s_Last.QuadPart) /
                                       static_cast<double>(s_Freq.QuadPart);
                    if (gap >= 500.0)
                        Log(L"[SKIRMISHUI] SLOW tick gap %.0f ms (ship %d of %u, player %d)\n", gap, g_State.ship,
                            static_cast<unsigned>(g_State.ships.size()), g_State.player);
                }
                s_Last = now;
                VehiclePreview::Tick();
            }

            // ---- Instant Action button ----

            void __cdecl OnSkirmishButtonClicked()
            {
                Log(L"[SKIRMISHUI] SKIRMISH clicked\n");
                // Mod material scripts into Ogre's Modable group, once per
                // session, while the main menu is up (no screen entity/texture
                // in that group yet).
                VehiclePreview::PrepareModResourceGroup();
                if (!g_IaScreen || !Shell::RequestScreen(g_IaScreen, Shell::kSkirmishScreenId))
                    Log(L"[SKIRMISHUI] could not request the Skirmish screen\n");
            }

            // Main menu (stock screen 1): a workshop map latch that was used
            // ends here, so Load Game and later stock loads do not inherit it.
            void OnMainMenuBuilt(void* /*screen*/)
            {
                Skirmish::OnMainMenuBuilt();
            }

            void OnInstantActionBuilt(void* screen)
            {
                Skirmish::SetLaunchedMap("");  // a plain IA load of a workshop map stays stock
                if (!g_Active || !screen || EnvFlagEnabled("OPENSHIM_DISABLE_SKIRMISH"))
                    return;
                void* vtable = nullptr;
                if (!ReadPointerSeh(screen, 0, vtable) ||
                    !VtableTypeNameMatches(reinterpret_cast<uintptr_t>(vtable), kInstantActionRtti))
                {
                    Log(L"[SKIRMISHUI] stock screen 0x1B is not cUI_InstantAction; no button\n");
                    return;
                }
                void* middle = nullptr;
                if (!ReadPointerSeh(screen, kIaMiddleOverlay, middle) || !middle)
                    return;
                g_IaScreen = screen;
                if (!Shell::AddButton(middle, middle, "OpenShimSkirmish_Button", kButtonRect,
                                      ShimText("openshim_ui:skirmish_button", "SKIRMISH"), Shell::kSkinToMainMenu,
                                      1.0f, 0.0f, &OnSkirmishButtonClicked))
                    Log(L"[SKIRMISHUI] SKIRMISH button not built\n");
            }
        }

        // Mode stress `ui skirmish`: the stock screen that carries the button.
        uint32_t SkirmishStressScreen(const char*& why)
        {
            why = g_Active ? nullptr : "the Skirmish screen is not installed";
            return why ? 0 : kInstantActionScreenId;
        }

        bool IsSkirmishWorkshopMap(const char* stem)
        {
            if (!stem || !stem[0])
                return false;
            BuildMapList();
            for (const MapChoice& map : g_Maps)
                if (!map.stock && _stricmp(map.stem.c_str(), stem) == 0)
                    return true;
            return false;
        }

        void InstallSkirmishScreenIfPossible()
        {
            if (g_Active || g_GaveUp)
                return;
            if (!g_BzrFn_ButtonCtor || !g_BzrFn_LabelCtor || !g_BzrFn_OverlayCtor || !g_BzrFn_AddChild ||
                !g_BzrFn_UiSetActive || !g_BzrFn_SetOnClick || !g_BzrFn_SetTextureOff || !g_BzrFn_SetTextureOver ||
                !g_BzrFn_SetTextureOn || !g_BzrFn_SetButtonLabel)
                return;
            g_GaveUp = true;  // every early return below is final
            VehiclePreview::Bind();
            if (!Shell::RegisterScreen({ Shell::kSkirmishScreenId, "Skirmish", &BuildSkirmishScreen,
                                         &OnSkirmishClosed, &OnSkirmishTick }))
            {
                Log(L"[SKIRMISHUI] shell screens unavailable; off\n");
                return;
            }
            g_Active = true;
            if (!Shell::ObserveStockScreen(kInstantActionScreenId, &OnInstantActionBuilt))
            {
                g_Active = false;
                Log(L"[SKIRMISHUI] shell screen factory unavailable; off\n");
                return;
            }
            if (!Shell::ObserveStockScreen(kMainMenuScreenId, &OnMainMenuBuilt))
                Log(L"[SKIRMISHUI] main menu not observed; a used workshop map latch clears only on Instant Action\n");
            g_GaveUp = false;
            Log(L"[SKIRMISHUI] installed (Instant Action button, shell screen 0x%X)\n", Shell::kSkirmishScreenId);
        }
    }
}
