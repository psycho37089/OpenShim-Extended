// save_screen_slots.cpp
// BZR Open Shim - scrollable save slots on the stock Save Game screen.
//
// Stock 2.2.301: shell screen 0x11 is cUI_Save (ctor 0x007BA6F0, object
// 0x2F8+ bytes). Its ctor builds Middle_Overlay (saved at this+0x144), the
// "Save_box" panel (this+0x148, saveload_box.png at 120,70,704,324), a Back
// button, and ten slot rows SaveSlot_0..9 (game1.sav .. game10.sav) at x 135,
// y 400 + 60*i, 1100x55, stored at this+0x150..this+0x178 (flags 0x22,
// mpcron/mpcrclk). Ten rows is all that fits: the bottom frame starts at
// ~design y 1013 and row 9 ends at 995.
//
// Saving: clicking row i runs the ctor's thunk 0x7B9700+0x20*i ->
// cUI_Save::SelectSlot 0x007B99A0(i): sets the highlighted row (+0x2F4 = i),
// builds the new save title ("<mission> <date>") at +0x188 and shows the
// Yes/No popup in the Save_box. Yes -> ConfirmSave 0x007BA370: if the row's
// label equals the localized 'empty' word it calls DoSave 0x007BA2E0
// directly, otherwise it shows the overwrite Alert (0x7C1EF0 at
// 850,100,450,225) whose OK calls 0x007BA230. Both end in DoSave:
//   SaveSlotGame(slot = +0x2F4 + 1, title = +0x188)   (0x004FDC80, cdecl)
//     -> on success SetButtonLabel(rows[+0x2F4], title)
//     -> on failure DeleteSaveSlot(slot) (0x004FDF00) + label 'empty'
//   then ShellBack().
// SaveSlotGame and DeleteSaveSlot both reject slots outside 1..10
// (`cmp [ebp+8], 10`), and SaveSlotTitle 0x004FE280 does the same.
//
// This module lets the screen scroll over virtual slots so empty slots past
// the stock ten can be used: the ten stock row widgets keep their stock click
// handlers, the shim re-labels them for the window g_SaveScroll (row r shows
// slot scroll + r + 1; empty slots carry the stock localized empty word) and
// adds ^ / v buttons. The two engine slot helpers are widened to 127 (the
// compare immediate 0x0A -> 0x7F, verified byte) and inline-detoured so the
// 1-based row slot they receive from DoSave / the overwrite confirm becomes
// scroll + slot when the caller is one of those cUI_Save sites (return
// address checked, so every other caller - 0x006187C8 - is untouched). The
// popups themselves are stock code; scrolling is ignored while one is open
// (the stock handlers address the row by its index).
//
// Kill switch: OPENSHIM_DISABLE_SAVELIST=1.
// Live evidence lines: [SAVELIST] installed / build / scroll.

#include "bzr_hooks.h"
#include "bzr_hooks_internal.h"
#include "bzr_options_ui.h"
#include "hook_engine.h"
#include "patcher.h"
#include "shim_log.h"
#include "shell_screens.h"
#include "load_screen_list_policy.h"
#include "save_screen_slots_policy.h"

#include <windows.h>
#include <intrin.h>
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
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
            namespace Policy = SaveSlotsPolicy;
            namespace ListPolicy = LoadListPolicy;

            // Shell screen id of cUI_Save: the factory switch subtracts 1 before
            // its table lookup, table index 0x10 -> id 0x11 (call to ctor
            // 0x007BA6F0 at 0x007C818C).
            constexpr uint32_t kSaveScreenId = 0x11;
            constexpr char kSaveRtti[] = ".?AVcUI_Save@@";
            constexpr size_t kSaveMiddleOffset = 0x144;     // Middle_Overlay (container)
            constexpr size_t kSaveRowsOffset = 0x150;       // void* rows[10]
            constexpr size_t kSaveYesButtonOffset = 0x178;  // non-null while a slot popup is open
            constexpr size_t kSaveAlertOffset = 0x14C;      // non-null while the overwrite alert is open

            // Free spot on the save screen: right of the Save_box (ends y 394),
            // above the first row (y 400), clear of the overwrite Alert
            // (850,100,450,225 ends at y 325).
            constexpr float kScrollY = 340.0f;
            constexpr float kScrollW = 72.0f;
            constexpr float kScrollH = 48.0f;
            constexpr float kScrollUpX = 1250.0f;
            constexpr float kScrollDownX = 1330.0f;

            const Shell::ButtonSkin kArrowSkin{ "MultiplayerModeButton_off.png", "MultiplayerModeButton_over.png",
                                                "MultiplayerModeButton_on.png" };

            // Engine slot helpers (scripts/patches.json engine_addresses).
            uint32_t g_SaveSlotGameAddr = 0;       // SaveSlotGame    0x004FDC80
            uint32_t g_DeleteSaveSlotAddr = 0;     // DeleteSaveSlot  0x004FDF00
            uint32_t g_SlotTitleAddr = 0;          // SaveSlotTitle   0x004FE280
            uint32_t g_LocalizeStringAddr = 0;     // LocalizeUiString 0x0081CB40

            // Range-check sites widened to 127 slots: `cmp [ebp+8], 0A` (the
            // immediate is the 4th byte of the 6-byte compare+jcc).
            constexpr size_t kSaveSlotRangeOffset = 0x5B;   // 0x004FDCDB
            constexpr size_t kDeleteSlotRangeOffset = 0x1D; // 0x004FDF1D
            static const uint8_t kRangeCheckBytes[] = { 0x83, 0x7D, 0x08, 0x0A, 0x0F, 0x8F };

            // Return addresses of the cUI_Save sites that pass the 1-based row
            // index into the slot helpers (engine_addresses rows below): DoSave
            // -> SaveSlotGame, DoSave (fail) -> DeleteSaveSlot, overwrite
            // confirm -> DeleteSaveSlot.
            uint32_t g_SaveGameReturnAddr = 0;     // SaveDoSaveGameReturn      0x007BA31B
            uint32_t g_SaveDeleteReturnAddr = 0;   // SaveDoSaveDeleteReturn    0x007BA348
            uint32_t g_OverwriteDeleteReturnAddr = 0;  // SaveOverwriteDeleteReturn 0x007BA249

            using FnSaveSlotGame = int(__cdecl*)(int slot, const char* title);
            using FnDeleteSaveSlot = int(__cdecl*)(int slot);
            using FnSlotTitle = int(__cdecl*)(int slot, char* out, int maxLen);
            using FnLocalizeString = const char*(__cdecl*)(const char* section, const char* key);

            struct State
            {
                void* screen = nullptr;
                void* middle = nullptr;
                void* rows[Policy::kVisibleSaveRows] = {};
                void* scrollUp = nullptr;
                void* scrollDown = nullptr;
                int scroll = 0;
                int totalSlots = Policy::kMinSaveSlots;
            };

            State g_State;
            bool g_Installed = false;
            bool g_GaveUp = false;
            bool g_RefusedLogged = false;

            InlineDetour32 g_SaveGameDetour = {};
            InlineDetour32 g_DeleteSlotDetour = {};
            FnSaveSlotGame g_SaveGameNext = nullptr;
            FnDeleteSaveSlot g_DeleteSlotNext = nullptr;

            // ---- engine rows -------------------------------------------------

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

            std::string EmptySlotText()
            {
                const char* text = CallLocalizeStringSeh("multi_error", "empty");
                if (text && text[0] && std::strlen(text) < 64)
                    return text;
                return "EMPTY";
            }

            // ---- save files --------------------------------------------------

            std::filesystem::path SaveDirectory()
            {
                return GetMainModuleDirectory() / L"Save";
            }

            std::filesystem::path SaveFileForSlot(int slot)
            {
                char name[32] = {};
                _snprintf_s(name, _TRUNCATE, "game%d.sav", slot);
                std::wstring wide(name, name + std::strlen(name));
                return SaveDirectory() / wide;
            }

            bool SlotFileExists(int slot)
            {
                std::error_code error;
                return std::filesystem::exists(SaveFileForSlot(slot), error) && !error;
            }

            // Window title for slot N: the engine's own slot title lookup for
            // 1..10, the save header title string past that.
            std::string SlotTitle(int slot)
            {
                char buffer[260] = {};
                if (CallSlotTitleSeh(slot, buffer, 256) > 0 && buffer[0] != '\0')
                {
                    buffer[sizeof(buffer) - 1] = '\0';
                    std::string text(buffer);
                    while (!text.empty() &&
                           (text.back() == '\r' || text.back() == '\n' || text.back() == ' ' || text.back() == '\t'))
                        text.pop_back();
                    if (!text.empty())
                        return text;
                }
                std::ifstream input(SaveFileForSlot(slot), std::ios::binary);
                if (input.is_open())
                {
                    unsigned char head[4096] = {};
                    input.read(reinterpret_cast<char*>(head), static_cast<std::streamsize>(sizeof(head)));
                    const std::streamsize got = input.gcount();
                    if (got > 0)
                    {
                        const std::string title = ListPolicy::ExtractTitle(head, static_cast<size_t>(got));
                        if (!title.empty())
                            return title;
                    }
                }
                char name[32] = {};
                _snprintf_s(name, _TRUNCATE, "game%d.sav", slot);
                return name;
            }

            int HighestExistingSlot()
            {
                const auto dir = SaveDirectory();
                const auto pattern = dir / L"*.sav";
                WIN32_FIND_DATAW data{};
                int highest = 0;
                HANDLE find = FindFirstFileW(pattern.c_str(), &data);
                if (find != INVALID_HANDLE_VALUE)
                {
                    do
                    {
                        if (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
                            continue;
                        char name[MAX_PATH * 2] = {};
                        if (WideCharToMultiByte(CP_ACP, 0, data.cFileName, -1, name, static_cast<int>(sizeof(name)),
                                                nullptr, nullptr) <= 1)
                            continue;
                        const std::string fileName(name);
                        if (fileName.size() <= 4 || _stricmp(fileName.c_str() + fileName.size() - 4, ".sav") != 0)
                            continue;
                        const int n = Policy::GameSlotNumber(fileName.substr(0, fileName.size() - 4));
                        if (n > highest)
                            highest = n;
                    } while (FindNextFileW(find, &data));
                    FindClose(find);
                }
                return highest > Policy::kMaxSaveSlots ? Policy::kMaxSaveSlots : highest;
            }

            // ---- slot translation (the engine helper hooks) ------------------

            // The cUI_Save sites pass the 1-based row index; map it through the
            // window. Every other caller keeps its own slot number.
            int TranslateSlotFromSaveScreen(int slot, const void* returnAddress)
            {
                if (g_State.scroll <= 0 || slot < 1 || slot > Policy::kVisibleSaveRows)
                    return slot;
                const uintptr_t ret = reinterpret_cast<uintptr_t>(returnAddress);
                if (ret != g_SaveGameReturnAddr && ret != g_SaveDeleteReturnAddr &&
                    ret != g_OverwriteDeleteReturnAddr)
                    return slot;
                const int mapped = g_State.scroll + slot;
                return Policy::IsSaveableSlot(mapped) ? mapped : slot;
            }

            int __cdecl SaveSlotGameHook(int slot, const char* title)
            {
                const void* const returnAddress = _ReturnAddress();
                if (!g_SaveGameNext)
                    return 0;
                const int mapped = TranslateSlotFromSaveScreen(slot, returnAddress);
                const int saved = g_SaveGameNext(mapped, title);
                // 1.1.0.226: rally points follow the save file (sidecar).
                if (saved != 0)
                    Hooks::WriteRallySidecarForSlot(mapped);
                return saved;
            }

            int __cdecl DeleteSaveSlotHook(int slot)
            {
                const void* const returnAddress = _ReturnAddress();
                if (!g_DeleteSlotNext)
                    return 0;
                return g_DeleteSlotNext(TranslateSlotFromSaveScreen(slot, returnAddress));
            }

            // ---- screen widgets ----------------------------------------------

            void __cdecl ListHoverNoop(void* /*param*/)
            {
            }

            void Refresh()
            {
                if (!g_State.screen)
                    return;
                const std::string emptyText = EmptySlotText();
                for (int row = 0; row < Policy::kVisibleSaveRows; ++row)
                {
                    void* const button = g_State.rows[row];
                    if (!button || !g_BzrFn_SetButtonLabel)
                        continue;
                    const int slot = Policy::SlotAtRow(row, g_State.scroll);
                    if (slot > 0 && SlotFileExists(slot))
                        g_BzrFn_SetButtonLabel(button, SlotTitle(slot).c_str());
                    else if (slot > 0)
                        g_BzrFn_SetButtonLabel(button, emptyText.c_str());
                    else
                        g_BzrFn_SetButtonLabel(button, "");
                }
            }

            void ScrollBy(int delta)
            {
                if (!g_State.screen)
                    return;
                // A slot popup (Yes/No) or the overwrite Alert is open: the stock
                // handlers address the row by its index, so the window must not
                // move under them.
                void* yesButton = nullptr;
                void* alert = nullptr;
                if ((ReadPointerSeh(g_State.screen, kSaveYesButtonOffset, yesButton) && yesButton) ||
                    (ReadPointerSeh(g_State.screen, kSaveAlertOffset, alert) && alert))
                    return;
                const int next = Policy::ClampScroll(g_State.scroll + delta, g_State.totalSlots);
                if (next == g_State.scroll)
                    return;
                g_State.scroll = next;
                Refresh();
                Log(L"[SAVELIST] scroll %d/%d (slots %d..%d of %d)\n", g_State.scroll, Policy::MaxScroll(g_State.totalSlots),
                    Policy::SlotAtRow(0, g_State.scroll), Policy::SlotAtRow(Policy::kVisibleSaveRows - 1, g_State.scroll),
                    g_State.totalSlots);
            }

            void __cdecl OnSaveScrollUpClick()
            {
                ScrollBy(-1);
            }

            void __cdecl OnSaveScrollDownClick()
            {
                ScrollBy(1);
            }

            void OnSaveScreenBuilt(void* screen)
            {
                if (!g_Installed || !screen)
                    return;
                void* vtable = nullptr;
                if (!ReadPointerSeh(screen, 0, vtable) || !vtable ||
                    !VtableTypeNameMatches(reinterpret_cast<uintptr_t>(vtable), kSaveRtti))
                {
                    if (!g_RefusedLogged)
                    {
                        g_RefusedLogged = true;
                        Log(L"[SAVELIST] stock screen 0x%X is not cUI_Save; no list\n", kSaveScreenId);
                    }
                    return;
                }
                void* middle = nullptr;
                if (!ReadPointerSeh(screen, kSaveMiddleOffset, middle) || !middle)
                {
                    Log(L"[SAVELIST] save screen has no Middle_Overlay; no list\n");
                    return;
                }
                for (int row = 0; row < Policy::kVisibleSaveRows; ++row)
                {
                    void* button = nullptr;
                    if (!ReadPointerSeh(screen, kSaveRowsOffset + static_cast<size_t>(row) * sizeof(void*), button) ||
                        !button)
                    {
                        Log(L"[SAVELIST] stock row %d missing on the save screen; no list\n", row);
                        return;
                    }
                }

                g_State = State{};
                g_State.screen = screen;
                g_State.middle = middle;
                for (int row = 0; row < Policy::kVisibleSaveRows; ++row)
                    ReadPointerSeh(screen, kSaveRowsOffset + static_cast<size_t>(row) * sizeof(void*),
                                   g_State.rows[row]);
                g_State.scrollUp = Shell::AddButton(middle, middle, "OpenShimSaveScrollUp",
                                                    { kScrollUpX, kScrollY, kScrollW, kScrollH }, "^", kArrowSkin,
                                                    1.0f, 0.0f, &OnSaveScrollUpClick, &ListHoverNoop);
                g_State.scrollDown = Shell::AddButton(middle, middle, "OpenShimSaveScrollDown",
                                                      { kScrollDownX, kScrollY, kScrollW, kScrollH }, "v", kArrowSkin,
                                                      1.0f, 0.0f, &OnSaveScrollDownClick, &ListHoverNoop);
                g_State.scroll = 0;
                const int highest = HighestExistingSlot();
                g_State.totalSlots = Policy::TotalSlots(highest);
                Refresh();
                Log(L"[SAVELIST] build: screen=0x%08X middle=0x%08X highest=%d slots=%d visible=%d scroll=%p/%p row0='%hs'\n",
                    static_cast<uint32_t>(reinterpret_cast<uintptr_t>(screen)),
                    static_cast<uint32_t>(reinterpret_cast<uintptr_t>(middle)), highest, g_State.totalSlots,
                    Policy::kVisibleSaveRows, g_State.scrollUp, g_State.scrollDown,
                    SlotFileExists(1) ? SlotTitle(1).c_str() : EmptySlotText().c_str());
            }

            // "55 8B EC ..." -> bytes (keeps engine-shaped byte runs out of source
            // initializers; scripts/check_engine_literals.py).
            size_t ParseHexBytes(const char* text, uint8_t* out, size_t capacity)
            {
                size_t count = 0;
                while (text && *text && count < capacity)
                {
                    while (*text == ' ' || *text == '\t')
                        ++text;
                    if (!*text)
                        break;
                    unsigned value = 0;
                    int digits = 0;
                    while (digits < 2 && ((*text >= '0' && *text <= '9') || (*text >= 'A' && *text <= 'F') ||
                                          (*text >= 'a' && *text <= 'f')))
                    {
                        const unsigned c = static_cast<unsigned char>(*text++);
                        const unsigned nibble = (c <= '9') ? (c - '0') : ((c | 0x20) - 'a' + 10);
                        value = (value << 4) | nibble;
                        ++digits;
                    }
                    if (digits == 0)
                        break;
                    out[count++] = static_cast<uint8_t>(value);
                }
                return count;
            }

            bool WidenSlotRange(uint32_t fnAddress, size_t immOffset)
            {
                const uintptr_t site = static_cast<uintptr_t>(fnAddress) + immOffset - 3;
                if (!ExpectedBytesMatchAt(site, kRangeCheckBytes, sizeof(kRangeCheckBytes)))
                {
                    Log(L"[SAVELIST] slot range check bytes differ at 0x%08X; not widened\n",
                        static_cast<uint32_t>(site));
                    return false;
                }
                const uint8_t wide = 0x7F;  // 127 slots
                if (!WritePatchBytes(site + 3, &wide, 1))
                {
                    Log(L"[SAVELIST] slot range widen write failed at 0x%08X\n", static_cast<uint32_t>(site + 3));
                    return false;
                }
                return true;
            }
        }

        void InstallSaveScreenSlotsIfPossible()
        {
            if (g_Installed || g_GaveUp)
                return;
            if (EnvFlagEnabled("OPENSHIM_DISABLE_SAVELIST"))
            {
                g_GaveUp = true;
                Log(L"[SAVELIST] save slot list disabled by environment; stock save screen as before\n");
                return;
            }
            if (!g_BzrFn_SetButtonLabel || !g_BzrFn_UiSetActive)
                return;  // UI helpers not resolved yet; the retry pass asks again
            // Every return below is final (BindEngineRows retries a mismatched
            // row for about a second on the calling thread).
            g_GaveUp = true;
            const HookEngine::EngineRow rows[] = {
                { "SaveSlotGame", &g_SaveSlotGameAddr },
                { "DeleteSaveSlot", &g_DeleteSaveSlotAddr },
                { "SaveSlotTitle", &g_SlotTitleAddr },
                { "LocalizeUiString", &g_LocalizeStringAddr },
                { "SaveDoSaveGameReturn", &g_SaveGameReturnAddr },
                { "SaveDoSaveDeleteReturn", &g_SaveDeleteReturnAddr },
                { "SaveOverwriteDeleteReturn", &g_OverwriteDeleteReturnAddr },
            };
            if (!HookEngine::BindEngineRows("Save screen slots", rows))
            {
                Log(L"[SAVELIST] engine rows did not bind; stock save screen as before\n");
                return;
            }
            if (!Shell::IsAvailable())
            {
                Log(L"[SAVELIST] shell screens unavailable; stock save screen as before\n");
                return;
            }
            if (!WidenSlotRange(g_SaveSlotGameAddr, kSaveSlotRangeOffset) ||
                !WidenSlotRange(g_DeleteSaveSlotAddr, kDeleteSlotRangeOffset))
                return;
            uint8_t saveGamePrologue[16] = {};
            const size_t saveGamePrologueLen = ParseHexBytes("55 8B EC 81 EC 80 00 00 00", saveGamePrologue,
                                                             sizeof(saveGamePrologue));
            if (saveGamePrologueLen != 9 ||
                !InstallInlineDetour32(g_SaveGameDetour, g_SaveSlotGameAddr,
                                       reinterpret_cast<void*>(&SaveSlotGameHook), saveGamePrologueLen,
                                       saveGamePrologue, saveGamePrologueLen))
            {
                Log(L"[SAVELIST] SaveSlotGame detour failed at 0x%08X\n", g_SaveSlotGameAddr);
                return;
            }
            uint8_t deleteSlotPrologue[8] = {};
            const size_t deleteSlotPrologueLen = ParseHexBytes("55 8B EC 83 EC 6C", deleteSlotPrologue,
                                                               sizeof(deleteSlotPrologue));
            if (deleteSlotPrologueLen != 6 ||
                !InstallInlineDetour32(g_DeleteSlotDetour, g_DeleteSaveSlotAddr,
                                       reinterpret_cast<void*>(&DeleteSaveSlotHook), deleteSlotPrologueLen,
                                       deleteSlotPrologue, deleteSlotPrologueLen))
            {
                Log(L"[SAVELIST] DeleteSaveSlot detour failed at 0x%08X\n", g_DeleteSaveSlotAddr);
                return;
            }
            g_SaveGameNext = reinterpret_cast<FnSaveSlotGame>(g_SaveGameDetour.trampoline);
            g_DeleteSlotNext = reinterpret_cast<FnDeleteSaveSlot>(g_DeleteSlotDetour.trampoline);
            g_Installed = true;
            if (!Shell::ObserveStockScreen(kSaveScreenId, &OnSaveScreenBuilt))
            {
                g_Installed = false;
                Log(L"[SAVELIST] could not observe the save screen 0x%X; stock save screen as before\n",
                    kSaveScreenId);
                return;
            }
            g_GaveUp = false;
            Log(L"[SAVELIST] installed: stock save screen 0x%X scrolls %d slots (engine slot range widened to %d, "
                L"cUI_Save callers translated)\n",
                kSaveScreenId, Policy::kMaxSaveSlots, Policy::kMaxSaveSlots);
        }
    }
}
