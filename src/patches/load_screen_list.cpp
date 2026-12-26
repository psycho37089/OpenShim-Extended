// load_screen_list.cpp
// BZR Open Shim - the scrollable save list on the stock Load Saved Game screen.
//
// Stock 2.2.301: shell screen 0x11 is cUI_Load (ctor 0x0078B1F0, object size
// 0x16C = cUI_View 0x144 + ten row-button pointers at +0x144..+0x168). Its
// ctor builds ten fixed rows LoadSlot_0..9 (game1.sav .. game10.sav) at x 135,
// y 180 + 68*i, 1100x58, labels them through the slot title lookup
// 0x004FE280 and gives each its own click handler (cUI_Load::LoadSlot
// 0x0078B130). OpenShim used to append AutoSave/QuickSave as rows 10 and 11
// (autosave_restart.cpp); that stays as the fallback and stands down once
// this module is installed.
//
// This module takes the screen over through ShellScreens::ObserveStockScreen:
// after the ctor returns it re-labels the ten stock row buttons and adds two
// more row buttons (visible rows 10 and 11), one Delete button beside every
// row, and up/down scroll buttons. The AutoSave (auto.sav / auto2.sav) sits
// in its own pinned slot at the head of the list: stock row 0 is masked off
// and our own row button takes its place in the stock slot geometry
// (1100x58 at y 180) with the stock default text scale 1.0 instead of the
// rows' 0.75, so its label is the bigger line; the rows below it (stock rows
// 1..9 plus the two added ones) stay in their stock positions and scroll
// over the other saves and the empty rows. The list model is LoadListPolicy: the
// Save\*.sav files at the top (gameN by slot number, then any other *.sav,
// then auto/auto2, quick last), then empty rows - so scrolling down walks
// past the last save into empty space. Every row loads its file through the
// same queued-path save-load state the AutoSave button uses
// (Hooks::LoadSaveFileFromLoadScreen); Delete arms on the first click and
// removes the file on a second click on the same row within a few seconds,
// then rebuilds the list.
//
// Live evidence lines: [LOADLIST] build / load / delete / scroll.

#include "bzr_hooks.h"
#include "bzr_hooks_internal.h"
#include "bzr_options_ui.h"
#include "hook_engine.h"
#include "patcher.h"
#include "shim_log.h"
#include "shell_screens.h"
#include "load_screen_list_policy.h"

#include <windows.h>
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <new>
#include <string>
#include <vector>

namespace BZROpenShim
{
    namespace Hooks
    {
        namespace
        {
            namespace Shell = ShellScreens;
            namespace Policy = LoadListPolicy;

            // Stock shell screen id of cUI_Load: the factory switch does
            // `sub eax, 1` before its table lookup, so table index 0x11 (call to
            // ctor 0x0078B1F0 at 0x007C8127) is shell id 0x12. Screen 0x11 is
            // cUI_Save (save_screen_slots.cpp).
            constexpr uint32_t kLoadScreenId = 0x12;
            constexpr char kLoadRtti[] = ".?AVcUI_Load@@";
            constexpr int kStockRows = 10;
            constexpr size_t kLoadRowsOffset = 0x144;  // cUI_Load: void* rows[10]

            constexpr int kVisible = Policy::kVisibleRows;  // 12 visible rows = 12 widgets
            constexpr float kRowX = 135.0f;
            constexpr float kRowY0 = 180.0f;
            constexpr float kRowPitch = 68.0f;
            constexpr float kRowW = 1100.0f;
            constexpr float kRowH = 58.0f;
            constexpr float kRowTextScale = 0.75f;  // the scale stock gives a filled slot row
            constexpr uint32_t kRowFlags = 0x22;    // stock load-row flags
            constexpr size_t kButtonBytes = 0x1EC;  // cUI_Button object size (ctor allocation)

            // The AutoSave's own slot: stock row 0 (y 180..238) is masked off and
            // replaced by this button in the stock row slot (1100x58 at y 180, the
            // same box every other row uses). Only its label is bigger: the stock
            // cUI_Button default text scale (1.0, what a slot the ctor found EMPTY
            // keeps - it never gets the 0.75 the filled slots get) instead of the
            // rows' 0.75. Its Delete button (row 0's, at y 180, h 58) stays beside it.
            constexpr float kPinnedX = 135.0f;
            constexpr float kPinnedY = kRowY0;
            constexpr float kPinnedW = kRowW;
            constexpr float kPinnedH = kRowH;
            constexpr float kPinnedTextScale = 1.0f;  // the stock default scale: bigger than the rows' 0.75

            // Right of the rows: the stock rows end at x 1235 of the 1440-wide
            // design space; the right frame art starts beyond ~1400.
            constexpr float kDeleteX = 1250.0f;
            constexpr float kDeleteW = 160.0f;
            // Above the first row (stock decorations end at y ~65).
            constexpr float kScrollY = 114.0f;
            constexpr float kScrollW = 72.0f;
            constexpr float kScrollH = 48.0f;
            constexpr float kScrollUpX = 1250.0f;
            constexpr float kScrollDownX = 1330.0f;

            constexpr size_t kUiChildBeginOffset = 0x12C;
            constexpr size_t kUiChildEndOffset = 0x130;
            constexpr size_t kUiNameOffset = 0x20;
            constexpr size_t kUiNameMax = 0xC8;

            const Shell::ButtonSkin kRowSkin{ "mpcron.png", "mpcrclk.png", "mpcrclk.png" };
            const Shell::ButtonSkin kArrowSkin{ "MultiplayerModeButton_off.png", "MultiplayerModeButton_over.png",
                                                "MultiplayerModeButton_on.png" };

            struct State
            {
                void* screen = nullptr;
                void* middle = nullptr;
                void* rows[kVisible] = {};
                void* deletes[kVisible] = {};
                void* scrollUp = nullptr;
                void* scrollDown = nullptr;
                std::vector<Policy::SaveEntry> saves;
                int scroll = 0;
                int pendingDeleteRow = -1;
                unsigned long long pendingDeleteAt = 0;
            };

            State g_State;
            bool g_Installed = false;
            bool g_GaveUp = false;
            bool g_RefusedLogged = false;

            // engine rows (engine_addresses in patches.json)
            uint32_t g_SetEnabledAddr = 0;        // UiButtonSetEnabled 0x007C3040
            uint32_t g_SlotTitleAddr = 0;         // SaveSlotTitle      0x004FE280
            uint32_t g_LocalizeStringAddr = 0;    // LocalizeUiString   0x0081CB40

            using FnSetEnabled = void(__thiscall*)(void*, uint8_t);
            using FnSlotTitle = int(__cdecl*)(int, char*, int);
            using FnLocalizeString = const char*(__cdecl*)(const char*, const char*);

            const char* CallLocalizeStringSeh(const char* section, const char* key)
            {
                if (!g_LocalizeStringAddr)
                    return nullptr;
                __try
                {
                    return reinterpret_cast<FnLocalizeString>(
                        static_cast<uintptr_t>(g_LocalizeStringAddr))(section, key);
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return nullptr;
                }
            }

            // The word the stock screens label a vacant slot with
            // (LocalizeUiString("multi_error", "empty"); "EMPTY" when the
            // lookup is unavailable).
            std::string EmptySlotText()
            {
                const char* text = CallLocalizeStringSeh("multi_error", "empty");
                if (text && text[0] && std::strlen(text) < 64)
                    return text;
                return "EMPTY";
            }

            void SetButtonEnabled(void* button, bool enabled)
            {
                if (button && g_SetEnabledAddr)
                    reinterpret_cast<FnSetEnabled>(static_cast<uintptr_t>(g_SetEnabledAddr))(button, enabled ? 1 : 0);
            }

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

            bool NameEqualsSeh(void* widget, const char* name)
            {
                __try
                {
                    return strncmp(static_cast<const char*>(widget) + kUiNameOffset, name, kUiNameMax) == 0;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return false;
                }
            }

            void* FindChildSeh(void* parent, const char* name)
            {
                __try
                {
                    auto* bytes = static_cast<uint8_t*>(parent);
                    void** begin = *reinterpret_cast<void***>(bytes + kUiChildBeginOffset);
                    void** end = *reinterpret_cast<void***>(bytes + kUiChildEndOffset);
                    if (!begin || !end || end < begin || end - begin > 1024)
                        return nullptr;
                    for (void** it = begin; it != end; ++it)
                        if (*it && NameEqualsSeh(*it, name))
                            return *it;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                }
                return nullptr;
            }

            int CallSlotTitleSeh(int slot, char* buffer, int maxChars)
            {
                if (!g_SlotTitleAddr)
                    return 0;
                __try
                {
                    return reinterpret_cast<FnSlotTitle>(static_cast<uintptr_t>(g_SlotTitleAddr))(slot, buffer,
                                                                                                   maxChars);
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return 0;
                }
            }

            // ---- save files and their row labels -------------------------

            std::filesystem::path SaveDirectory()
            {
                return GetMainModuleDirectory() / L"Save";
            }

            std::filesystem::path SaveFileForStem(const std::string& stem, const wchar_t* extension)
            {
                std::wstring wide(stem.begin(), stem.end());
                wide += extension;
                return SaveDirectory() / wide;
            }

            std::string NarrowFromWide(const wchar_t* text)
            {
                if (!text || !*text)
                    return {};
                char out[MAX_PATH * 2] = {};
                const int n = WideCharToMultiByte(CP_ACP, 0, text, -1, out, static_cast<int>(sizeof(out)), nullptr,
                                                  nullptr);
                if (n <= 1)
                    return {};
                return std::string(out, static_cast<size_t>(n - 1));
            }

            // The stock row label for slot N (engine SaveSlotTitle, reads the
            // header of Save\gameN.sav). Empty when the engine refuses it.
            std::string StockSlotTitle(int slot)
            {
                char buffer[260] = {};
                if (CallSlotTitleSeh(slot, buffer, 256) <= 0 || buffer[0] == '\0')
                    return {};
                buffer[sizeof(buffer) - 1] = '\0';
                std::string text(buffer);
                while (!text.empty() &&
                       (text.back() == '\r' || text.back() == '\n' || text.back() == ' ' || text.back() == '\t'))
                    text.pop_back();
                return text;
            }

            // The shim's own "<stem>.label.txt" (AutoSave/QuickSave write one).
            std::string LabelFileText(const std::filesystem::path& path)
            {
                std::error_code ec;
                if (!std::filesystem::exists(path, ec) || ec)
                    return {};
                std::ifstream input(path, std::ios::binary);
                if (!input.is_open())
                    return {};
                std::string data((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
                data.erase(std::remove(data.begin(), data.end(), '\0'), data.end());
                data.erase(std::remove(data.begin(), data.end(), '\r'), data.end());
                data.erase(std::remove(data.begin(), data.end(), '\n'), data.end());
                const auto isSpace = [](unsigned char ch) { return ch == ' ' || ch == '\t'; };
                data.erase(data.begin(), std::find_if(data.begin(), data.end(), [&](char ch) {
                               return !isSpace(static_cast<unsigned char>(ch));
                           }));
                data.erase(std::find_if(data.rbegin(), data.rend(), [&](char ch) {
                               return !isSpace(static_cast<unsigned char>(ch));
                           }).base(),
                           data.end());
                if (data.size() > 96)
                    data.resize(96);
                return data;
            }

            // The title string the engine stores in a save's first bytes
            // ("<map>.bzn MM/DD/YYYY HH:MM:SS AM").
            std::string SniffSaveTitle(const std::filesystem::path& path)
            {
                std::ifstream input(path, std::ios::binary);
                if (!input.is_open())
                    return {};
                unsigned char head[4096] = {};
                input.read(reinterpret_cast<char*>(head), static_cast<std::streamsize>(sizeof(head)));
                const std::streamsize got = input.gcount();
                if (got <= 0)
                    return {};
                return Policy::ExtractTitle(head, static_cast<size_t>(got));
            }

            std::string BuildLabel(const std::string& stem, const std::filesystem::path& path,
                                   const WIN32_FIND_DATAW& data)
            {
                int slot = 0;
                if (Policy::ParseGameSlot(stem, slot) && slot >= 1 && slot <= 10)
                {
                    const std::string stock = StockSlotTitle(slot);
                    if (!stock.empty())
                        return stock;
                }
                std::string text = LabelFileText(SaveFileForStem(stem, L".label.txt"));
                if (!text.empty())
                    return text;
                text = SniffSaveTitle(path);
                if (!text.empty())
                    return text;
                SYSTEMTIME utc{};
                SYSTEMTIME local{};
                if (FileTimeToSystemTime(&data.ftLastWriteTime, &utc) &&
                    SystemTimeToTzSpecificLocalTime(nullptr, &utc, &local))
                {
                    return Policy::FormatFileTimeLabel(stem, local.wYear, local.wMonth, local.wDay, local.wHour,
                                                       local.wMinute, local.wSecond);
                }
                return stem;
            }

            std::vector<Policy::SaveEntry> EnumerateSaveFiles()
            {
                std::vector<Policy::SaveEntry> files;
                const auto dir = SaveDirectory();
                const auto pattern = dir / L"*.sav";
                WIN32_FIND_DATAW data{};
                HANDLE find = FindFirstFileW(pattern.c_str(), &data);
                if (find != INVALID_HANDLE_VALUE)
                {
                    do
                    {
                        if (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
                            continue;
                        std::string name = NarrowFromWide(data.cFileName);
                        if (name.size() <= 4)
                            continue;
                        if (_stricmp(name.c_str() + name.size() - 4, ".sav") != 0)
                            continue;
                        const std::string stem = name.substr(0, name.size() - 4);
                        const auto path = SaveFileForStem(stem, L".sav");
                        Policy::SaveEntry entry;
                        entry.stem = stem;
                        entry.label = BuildLabel(stem, path, data);
                        files.push_back(std::move(entry));
                    } while (FindNextFileW(find, &data));
                    FindClose(find);
                }
                return Policy::Order(files);
            }

            // ---- handlers -------------------------------------------------

            void __cdecl ListHoverNoop(void* /*param*/)
            {
            }

            // The AutoSave (auto.sav / auto2.sav) is pinned at row 0 and does
            // not scroll; the rest of the rows scroll over the other saves and
            // the empty space below them.
            Policy::Layout CurrentLayout()
            {
                return Policy::BuildLayout(static_cast<int>(g_State.saves.size()),
                                           Policy::PinnedAutoIndex(g_State.saves));
            }

            int TotalRows()
            {
                return CurrentLayout().totalRows;
            }

            int PendingClampedScroll()
            {
                return Policy::ClampScroll(g_State.scroll, CurrentLayout());
            }

            void LoadRow(int row);
            void DeleteRow(int row);
            void Refresh();

            template <int Row>
            void __cdecl OnRowClick()
            {
                LoadRow(Row);
            }

            template <int Row>
            void __cdecl OnDeleteClick()
            {
                DeleteRow(Row);
            }

            void (__cdecl* const kRowClicks[kVisible])() = {
                &OnRowClick<0>, &OnRowClick<1>, &OnRowClick<2>, &OnRowClick<3>, &OnRowClick<4>, &OnRowClick<5>,
                &OnRowClick<6>, &OnRowClick<7>, &OnRowClick<8>, &OnRowClick<9>, &OnRowClick<10>, &OnRowClick<11>,
            };
            void (__cdecl* const kDeleteClicks[kVisible])() = {
                &OnDeleteClick<0>, &OnDeleteClick<1>, &OnDeleteClick<2>, &OnDeleteClick<3>, &OnDeleteClick<4>,
                &OnDeleteClick<5>, &OnDeleteClick<6>, &OnDeleteClick<7>, &OnDeleteClick<8>, &OnDeleteClick<9>,
                &OnDeleteClick<10>, &OnDeleteClick<11>,
            };

            void ReloadSaves()
            {
                g_State.saves = EnumerateSaveFiles();
            }

            void ApplyRowState(int row, const Policy::Layout& layout)
            {
                void* rowButton = g_State.rows[row];
                void* deleteButton = g_State.deletes[row];
                if (!rowButton)
                    return;
                const int saveIndex = Policy::SaveIndexAtRow(row, g_State.scroll, layout);
                if (saveIndex >= 0)
                {
                    const std::string& label = g_State.saves[static_cast<size_t>(saveIndex)].label;
                    SetButtonEnabled(rowButton, true);
                    if (g_BzrFn_SetButtonLabel)
                        g_BzrFn_SetButtonLabel(rowButton, label.c_str());
                    // Text scale AFTER the label, like the stock ctor does (label
                    // first, then scale): the pinned AutoSave slot keeps the bigger
                    // 1.0 scale, every scrolling row gets the stock 0.75. The rows
                    // matter too: a stock slot the ctor found EMPTY was never given
                    // the 0.75 scale, so once it shows a save it would render at
                    // the default 1.0 - the live 1.1.0.213 fifth-row big-text bug.
                    if (g_BzrFn_SetButtonTextScale)
                        g_BzrFn_SetButtonTextScale(rowButton,
                                                   row == Policy::kPinnedRow ? kPinnedTextScale : kRowTextScale);
                    if (g_BzrFn_SetOnClick)
                        g_BzrFn_SetOnClick(rowButton, reinterpret_cast<void*>(kRowClicks[row]));
                    if (g_BzrFn_SetOnHover)
                        g_BzrFn_SetOnHover(rowButton, reinterpret_cast<void*>(&ListHoverNoop));
                    if (deleteButton)
                    {
                        if (g_BzrFn_UiSetActive)
                            g_BzrFn_UiSetActive(deleteButton, 1);
                        SetButtonEnabled(deleteButton, true);
                        if (g_BzrFn_SetButtonLabel)
                            g_BzrFn_SetButtonLabel(deleteButton, g_State.pendingDeleteRow == row ? "CONFIRM?" : "DELETE");
                        if (g_BzrFn_SetOnClick)
                            g_BzrFn_SetOnClick(deleteButton, reinterpret_cast<void*>(kDeleteClicks[row]));
                        if (g_BzrFn_SetOnHover)
                            g_BzrFn_SetOnHover(deleteButton, reinterpret_cast<void*>(&ListHoverNoop));
                    }
                }
                else
                {
                    // Empty row: the stock vacant-slot word, disabled, no Delete button.
                    SetButtonEnabled(rowButton, false);
                    if (g_BzrFn_SetButtonLabel)
                        g_BzrFn_SetButtonLabel(rowButton, EmptySlotText().c_str());
                    if (g_BzrFn_SetButtonTextScale)
                        g_BzrFn_SetButtonTextScale(rowButton,
                                                   row == Policy::kPinnedRow ? kPinnedTextScale : kRowTextScale);
                    if (g_BzrFn_SetOnClick)
                        g_BzrFn_SetOnClick(rowButton, reinterpret_cast<void*>(&ListHoverNoop));
                    if (g_BzrFn_SetOnHover)
                        g_BzrFn_SetOnHover(rowButton, reinterpret_cast<void*>(&ListHoverNoop));
                    if (deleteButton)
                    {
                        if (g_BzrFn_UiSetActive)
                            g_BzrFn_UiSetActive(deleteButton, 0);
                        SetButtonEnabled(deleteButton, false);
                        if (g_BzrFn_SetButtonLabel)
                            g_BzrFn_SetButtonLabel(deleteButton, "");
                    }
                }
            }

            void Refresh()
            {
                if (!g_State.screen)
                    return;
                g_State.scroll = PendingClampedScroll();
                const Policy::Layout layout = CurrentLayout();
                if (g_State.pendingDeleteRow >= 0 &&
                    Policy::SaveIndexAtRow(g_State.pendingDeleteRow, g_State.scroll, layout) < 0)
                {
                    g_State.pendingDeleteRow = -1;
                    g_State.pendingDeleteAt = 0;
                }
                for (int row = 0; row < kVisible; ++row)
                    ApplyRowState(row, layout);
            }

            void LoadRow(int row)
            {
                if (!g_State.screen)
                    return;
                const int saveIndex = Policy::SaveIndexAtRow(row, g_State.scroll, CurrentLayout());
                if (saveIndex < 0)
                    return;
                const std::string stem = g_State.saves[static_cast<size_t>(saveIndex)].stem;
                const std::string path = SaveFileForStem(stem, L".sav").string();
                const bool queued = LoadSaveFileFromLoadScreen(g_State.screen, path.c_str(), "[LOADLIST]");
                Log(L"[LOADLIST] load row %d save '%hs' path=%hs queued=%hs\n", row, stem.c_str(), path.c_str(),
                    queued ? "true" : "false");
            }

            void DeleteRow(int row)
            {
                if (!g_State.screen)
                    return;
                const int saveIndex = Policy::SaveIndexAtRow(row, g_State.scroll, CurrentLayout());
                if (saveIndex < 0)
                    return;
                const std::string stem = g_State.saves[static_cast<size_t>(saveIndex)].stem;
                const unsigned long long now = GetTickCount64();
                if (!Policy::ConfirmDelete(g_State.pendingDeleteRow, g_State.pendingDeleteAt, row, now))
                {
                    Log(L"[LOADLIST] delete armed row %d save '%hs' (click again to delete)\n", row, stem.c_str());
                    Refresh();
                    return;
                }
                const auto file = SaveFileForStem(stem, L".sav");
                std::error_code error;
                std::filesystem::remove(file, error);
                bool removed = !error;
                if (error)
                    Log(L"[LOADLIST] delete '%hs' failed: %hs\n", stem.c_str(), error.message().c_str());
                std::error_code labelError;
                std::filesystem::remove(SaveFileForStem(stem, L".label.txt"), labelError);
                g_State.pendingDeleteRow = -1;
                g_State.pendingDeleteAt = 0;
                ReloadSaves();
                Refresh();
                Log(L"[LOADLIST] deleted row %d save '%hs' removed=%hs: %u save(s) left, scroll %d/%d\n", row,
                    stem.c_str(), removed ? "true" : "false", static_cast<unsigned>(g_State.saves.size()),
                    g_State.scroll, Policy::MaxScroll(CurrentLayout()));
            }

            void ScrollBy(int delta)
            {
                if (!g_State.screen)
                    return;
                const Policy::Layout layout = CurrentLayout();
                const int next = Policy::ClampScroll(g_State.scroll + delta, layout);
                if (next == g_State.scroll)
                    return;
                g_State.scroll = next;
                g_State.pendingDeleteRow = -1;
                g_State.pendingDeleteAt = 0;
                Refresh();
                Log(L"[LOADLIST] scroll %d/%d (window rows %d..%d of %d, %u save(s), auto=%hs)\n", g_State.scroll,
                    Policy::MaxScroll(layout), g_State.scroll, g_State.scroll + layout.visibleScrollRows - 1,
                    layout.totalRows, static_cast<unsigned>(g_State.saves.size()),
                    layout.pinnedIndex >= 0 ? "pinned" : "none");
            }

            void __cdecl OnScrollUpClick()
            {
                ScrollBy(-1);
            }

            void __cdecl OnScrollDownClick()
            {
                ScrollBy(1);
            }

            // ---- widgets --------------------------------------------------

            void* CreateExtraRowButton(void* middle, const char* name, const Shell::Rect& rect, float textScale)
            {
                if (!middle || !g_BzrFn_ButtonCtor || !g_BzrFn_AddChild)
                    return nullptr;
                void* memory = ::operator new(kButtonBytes, std::nothrow);
                if (!memory)
                    return nullptr;
                std::memset(memory, 0, kButtonBytes);
                void* button = g_BzrFn_ButtonCtor(memory, name, rect.x, rect.y, rect.w, rect.h, kRowFlags, middle, 0, 0);
                if (!button)
                    return nullptr;
                if (g_BzrFn_SetTextureOff)
                    g_BzrFn_SetTextureOff(button, kRowSkin.off);
                if (g_BzrFn_SetTextureOver)
                    g_BzrFn_SetTextureOver(button, kRowSkin.over);
                if (g_BzrFn_SetTextureOn)
                    g_BzrFn_SetTextureOn(button, kRowSkin.on);
                if (g_BzrFn_SetButtonLabel)
                    g_BzrFn_SetButtonLabel(button, "");
                if (g_BzrFn_SetButtonTextScale)
                    g_BzrFn_SetButtonTextScale(button, textScale);
                if (g_BzrFn_SetOnClick)
                    g_BzrFn_SetOnClick(button, reinterpret_cast<void*>(&ListHoverNoop));
                if (g_BzrFn_SetOnHover)
                    g_BzrFn_SetOnHover(button, reinterpret_cast<void*>(&ListHoverNoop));
                g_BzrFn_AddChild(middle, button, 0);
                if (g_BzrFn_UiSetActive)
                    g_BzrFn_UiSetActive(button, 1);
                return button;
            }

            void OnLoadScreenBuilt(void* screen)
            {
                if (!g_Installed || !screen)
                    return;
                void* vtable = nullptr;
                if (!ReadPointerSeh(screen, 0, vtable) || !vtable ||
                    !VtableTypeNameMatches(reinterpret_cast<uintptr_t>(vtable), kLoadRtti))
                {
                    if (!g_RefusedLogged)
                    {
                        g_RefusedLogged = true;
                        Log(L"[LOADLIST] stock screen 0x%X is not cUI_Load; no list\n", kLoadScreenId);
                    }
                    return;
                }
                void* middle = FindChildSeh(screen, "Middle_Overlay");
                if (!middle)
                {
                    Log(L"[LOADLIST] load screen has no Middle_Overlay; no list\n");
                    return;
                }
                if (!g_BzrFn_ButtonCtor || !g_BzrFn_AddChild || !g_BzrFn_SetOnClick || !g_BzrFn_SetOnHover ||
                    !g_BzrFn_SetButtonLabel)
                {
                    Log(L"[LOADLIST] UI helpers unresolved; no list\n");
                    return;
                }

                g_State = State{};
                g_State.screen = screen;
                g_State.middle = middle;

                // The ten stock row buttons the ctor stored on the screen.
                void* stockRows[kStockRows] = {};
                for (int i = 0; i < kStockRows; ++i)
                {
                    void* button = nullptr;
                    if (!ReadPointerSeh(screen, kLoadRowsOffset + static_cast<size_t>(i) * sizeof(void*), button) ||
                        !button)
                    {
                        Log(L"[LOADLIST] stock row %d missing on the load screen; no list\n", i);
                        g_State = State{};
                        return;
                    }
                    stockRows[i] = button;
                }
                // Stock row 0 is masked off: the AutoSave gets its own slot there
                // (its own button, bigger text scale; the stock button is inactive,
                // so it neither draws nor takes clicks, and its caption is blanked
                // because the shell can re-show a hidden child's text). Rows 1..9
                // keep their stock positions.
                if (g_BzrFn_UiSetActive)
                    g_BzrFn_UiSetActive(stockRows[0], 0);
                if (g_BzrFn_SetButtonLabel)
                    g_BzrFn_SetButtonLabel(stockRows[0], "");
                for (int i = 1; i < kStockRows; ++i)
                    g_State.rows[i] = stockRows[i];
                g_State.rows[Policy::kPinnedRow] = CreateExtraRowButton(
                    middle, "OpenShimLoadAutoSave", { kPinnedX, kPinnedY, kPinnedW, kPinnedH }, kPinnedTextScale);
                if (!g_State.rows[Policy::kPinnedRow])
                    Log(L"[LOADLIST] AutoSave band button not built\n");
                // Visible rows 10 and 11: ours, same shape as the stock rows.
                for (int i = kStockRows; i < kVisible; ++i)
                {
                    char name[40] = {};
                    _snprintf_s(name, _TRUNCATE, "OpenShimLoadRow%d", i);
                    g_State.rows[i] = CreateExtraRowButton(
                        middle, name, { kRowX, kRowY0 + kRowPitch * static_cast<float>(i), kRowW, kRowH },
                        kRowTextScale);
                    if (!g_State.rows[i])
                        Log(L"[LOADLIST] row %d button not built\n", i);
                }
                // Delete button beside every visible row and the two scroll buttons.
                for (int i = 0; i < kVisible; ++i)
                {
                    char name[40] = {};
                    _snprintf_s(name, _TRUNCATE, "OpenShimLoadDelete%d", i);
                    const Shell::Rect rect{ kDeleteX, kRowY0 + kRowPitch * static_cast<float>(i), kDeleteW, kRowH };
                    g_State.deletes[i] = Shell::AddButton(middle, middle, name, rect, "DELETE", kRowSkin, kRowTextScale,
                                                          0.0f, kDeleteClicks[i], &ListHoverNoop);
                }
                g_State.scrollUp = Shell::AddButton(middle, middle, "OpenShimLoadScrollUp",
                                                    { kScrollUpX, kScrollY, kScrollW, kScrollH }, "^", kArrowSkin,
                                                    1.0f, 0.0f, &OnScrollUpClick, &ListHoverNoop);
                g_State.scrollDown = Shell::AddButton(middle, middle, "OpenShimLoadScrollDown",
                                                      { kScrollDownX, kScrollY, kScrollW, kScrollH }, "v", kArrowSkin,
                                                      1.0f, 0.0f, &OnScrollDownClick, &ListHoverNoop);

                ReloadSaves();
                g_State.scroll = 0;
                Refresh();
                const Policy::Layout builtLayout = CurrentLayout();
                const int firstSave = Policy::SaveIndexAtRow(Policy::kPinnedRow, 0, builtLayout);
                Log(L"[LOADLIST] build: screen=0x%08X middle=0x%08X saves=%u rows=%d visible=%d deletes=%d scroll=%p/%p "
                    L"pinned=%d scrollRows=%d band=%gx%g@%g,%g scale=%g first='%hs'\n",
                    static_cast<uint32_t>(reinterpret_cast<uintptr_t>(screen)),
                    static_cast<uint32_t>(reinterpret_cast<uintptr_t>(middle)),
                    static_cast<unsigned>(g_State.saves.size()), builtLayout.totalRows, kVisible,
                    static_cast<int>(g_State.deletes[0] != nullptr) + static_cast<int>(g_State.deletes[11] != nullptr),
                    g_State.scrollUp, g_State.scrollDown, builtLayout.pinnedIndex, builtLayout.visibleScrollRows,
                    kPinnedW, kPinnedH, kPinnedX, kPinnedY, kPinnedTextScale,
                    firstSave >= 0 ? g_State.saves[static_cast<size_t>(firstSave)].label.c_str() : "");
            }
        }

        bool LoadScreenListOwnsRows()
        {
            return g_Installed;
        }

        void InstallLoadScreenListIfPossible()
        {
            if (g_Installed || g_GaveUp)
                return;
            if (EnvFlagEnabled("OPENSHIM_DISABLE_LOADLIST"))
            {
                g_GaveUp = true;
                Log(L"[LOADLIST] save list disabled by environment; stock load screen as before\n");
                return;
            }
            if (!g_BzrFn_ButtonCtor || !g_BzrFn_AddChild || !g_BzrFn_SetOnClick || !g_BzrFn_SetOnHover ||
                !g_BzrFn_SetButtonLabel || !g_BzrFn_SetButtonTextScale || !g_BzrFn_SetTextureOff ||
                !g_BzrFn_UiSetActive)
            {
                return;  // UI helpers not resolved yet; the retry pass asks again
            }
            // Every return below is final: BindEngineRows retries a mismatched
            // row for about a second on the calling thread, so the retry pass
            // must not ask again (it would stall the patch thread every pass).
            g_GaveUp = true;
            const HookEngine::EngineRow rows[] = {
                { "UiButtonSetEnabled", &g_SetEnabledAddr },
                { "SaveSlotTitle", &g_SlotTitleAddr },
                { "LocalizeUiString", &g_LocalizeStringAddr },
            };
            if (!HookEngine::BindEngineRows("Load screen list", rows))
            {
                Log(L"[LOADLIST] engine rows did not bind (UiButtonSetEnabled 0x%08X SaveSlotTitle 0x%08X "
                    L"LocalizeUiString 0x%08X); stock load screen as before\n",
                    g_SetEnabledAddr, g_SlotTitleAddr, g_LocalizeStringAddr);
                return;
            }
            if (!Shell::IsAvailable())
            {
                Log(L"[LOADLIST] shell screens unavailable; stock load screen as before\n");
                return;
            }
            g_Installed = true;
            if (!Shell::ObserveStockScreen(kLoadScreenId, &OnLoadScreenBuilt))
            {
                g_Installed = false;
                Log(L"[LOADLIST] could not observe the load screen 0x%X; stock load screen as before\n",
                    kLoadScreenId);
                return;
            }
            g_GaveUp = false;
            Log(L"[LOADLIST] installed: stock load screen 0x%X drives %d visible rows from Save\\*.sav "
                L"(scroll + Delete)\n",
                kLoadScreenId, kVisible);
        }
    }
}
