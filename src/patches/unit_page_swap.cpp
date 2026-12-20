// unit_page_swap.cpp
// BZR Open Shim - [Gameplay] ExtendedUnitCap, page 2 of the unit list (Alt).
//
// Copyright (C) 2026 BZR Open Shim contributors
// SPDX-License-Identifier: MIT
//
// What the game does, from the live image (GOG 2.2.301):
//   * Team+0 is the team slot array, an object pointer per slot, 0 = empty.
//     Team::SetSlot 0x005E0F50: *(team + index*4) = value.
//     Team::GetSlot 0x005E0F70 reads one back; FirstEmptySlot 0x005E0F90 scans
//     a range for a 0. ControlPanel::Render draws the unit list by calling
//     GetSlot for every index of the open range, so swapping the array is
//     enough for the panel to draw the other page - no render code here.
//   * GameObject::Init 0x004DB650 picks the slot for a new object
//     (FirstEmptySlot over the class range at +0x13C/+0x140) and stores it in
//     the object at +0x178; -1 when the range was full. The object's Team* is
//     at +0x17C. Both are written by this patch alongside the array so the
//     simulation stays consistent with what the panel shows:
//       - a unit switched off the panel gets +0x178 = -1 (what Init would have
//         given it on a full range), so its death cannot free a slot that now
//         belongs to the other page's unit;
//       - a unit switched onto the panel gets its new index in +0x178.
//   * Craft::Simulate re-claims a free slot for any slotless craft of a team
//     every tick, which is what refills a page-1 hole on its own. While page 2
//     is shown the range stays full, so parked page-1 units cannot re-claim
//     the slots page 2 is using; the moment one dies, the standard self-heal
//     puts a parked unit back.
//
// Only the three command categories (offense 5-14, defense 15-24, utility
// 25-34) are paged; buildings are static and never needed selecting. Single
// player only, behind [Gameplay] ExtendedUnitCap (its installed state).

#include "unit_page_swap.h"

#include "bzr_hooks_internal.h"
#include "engine_globals.h"
#include "hook_engine.h"
#include "hud_gauge_overlay.h"
#include "openshim_events.h"
#include "openshim_l10n_text.h"
#include "shim_log.h"

#include <Windows.h>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>

using BZROpenShim::L10n::ShimText;

namespace BZROpenShim::Hooks
{
    // Declared in bzr_hooks_internal.h: true while [Gameplay] ExtendedUnitCap
    // is enabled, installed and the session is single player.
    bool OffenseOverflowExtendsAutoGroup();
}

namespace BZROpenShim::UnitPageSwap
{
    namespace
    {
        constexpr char kComponent[] = "unitpage";

        constexpr size_t kArenaSlotSize = 0x400;
        constexpr size_t kArenaSlots = 4096;
        constexpr size_t kObjClassOffset = 0xF8;      // GameObjectClass*
        constexpr size_t kObjSequenceOffset = 0x15C;  // liveness (0 = free slot)
        constexpr size_t kObjSlotOffset = 0x178;      // GameObject::teamSlot
        constexpr size_t kObjTeamOffset = 0x17C;      // Team*
        constexpr size_t kClassMinOffset = 0x13C;     // categoryMin
        constexpr size_t kClassMaxOffset = 0x140;     // categoryMax

        struct Range
        {
            int lo;
            int hi;
            const char* name;
        };
        constexpr Range kRanges[] = {
            { 5, 14, "offense" },
            { 15, 24, "defense" },
            { 25, 34, "utility" },
            // Producer categories (2026-12-17: "i want to press alt to change
            // page on the unit types menu to select the other Factories,
            // Armories and Constructors"). One slot each; page 2 shows the
            // team's off-page producers, cycling one per toggle. Active only
            // while ExtendedBuildingCap is on.
            { 1, 1, "recycler" },
            { 2, 2, "factory" },
            { 3, 3, "armory" },
            { 4, 4, "constructor" },
        };
        constexpr int kCategoryCount = static_cast<int>(sizeof(kRanges) / sizeof(kRanges[0]));
        constexpr int kCraftCategoryCount = 3;
        constexpr int kSlotsPerRange = 10;

        int Span(const Range& range)
        {
            return range.hi - range.lo + 1;
        }

        bool IsProducerRange(const Range& range)
        {
            return range.lo <= 4 && range.hi >= 1 && range.hi <= 4;
        }

        // Off-page means: not holding one of the range's own slots. Crafts
        // park at -1; producer overflow carries 0 (the slot the sweep in
        // offense_overflow hands them so the stock interactions see them).
        bool IsParkedSlot(const Range& range, int slot)
        {
            if (slot == -1)
                return true;
            return IsProducerRange(range) && slot == 0;
        }

        using FnFirstEmptySlot = int(__thiscall*)(void* team, int minSlot, int maxSlot);

        void* g_getTeamFn = nullptr;
        uint32_t g_reclaimRowAddr = 0;
        uint32_t g_firstEmptySlotAddr = 0;
        FnFirstEmptySlot g_originalFirstEmptySlot = nullptr;
        bool g_reclaimWired = false;
        bool g_reclaimWarned = false;
        uintptr_t g_imageBase = 0;
        uintptr_t g_imageEnd = 0;

        std::atomic<bool> g_pending{ false };
        // Plain-Alt sets this instead; the tick tries the producer advance
        // first and falls back to the page toggle (user, 2026-12-20).
        std::atomic<bool> g_pendingAdvance{ false };
        bool g_page2 = false;
        bool g_swapped[kCategoryCount] = {};
        void* g_parked[kCategoryCount][kSlotsPerRange] = {};
        // Producer categories cycle: each page-1 -> page-2 toggle shows the
        // next off-page producer of that category.
        int g_cursor[kCategoryCount] = {};
        // What page 2 currently shows for each producer category: the 0-based
        // candidate index and the candidate count at the last swap, so the
        // category row label can say "Factory 1/2".
        int g_producerShownOrdinal[kCategoryCount] = {};
        int g_producerCandidateCount[kCategoryCount] = {};
        void* g_team = nullptr;

        HWND g_window = nullptr;
        WNDPROC g_prevWndProc = nullptr;
        bool g_windowAttempted = false;
        bool g_getTeamLogged = false;

        int g_logBudget = 16;
        bool g_eventsWired = false;
        bool g_badgeWired = false;
        char g_badgeText[32] = {};

        // --- safe in-process accessors ------------------------------------

        bool ReadBytesAt(uintptr_t addr, void* out, size_t size)
        {
            __try
            {
                std::memcpy(out, reinterpret_cast<const void*>(addr), size);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        bool ReadInt(uintptr_t addr, int& value)
        {
            return ReadBytesAt(addr, &value, sizeof(value));
        }

        bool WriteInt(uintptr_t addr, int value)
        {
            __try
            {
                *reinterpret_cast<int*>(addr) = value;
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        bool WritePointer(uintptr_t addr, void* value)
        {
            __try
            {
                *reinterpret_cast<void**>(addr) = value;
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        void* UserTeam()
        {
            if (!g_getTeamFn)
                return nullptr;
            void* team = nullptr;
            __try
            {
                team = reinterpret_cast<void* (*)()>(g_getTeamFn)();
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                team = nullptr;
            }
            return team;
        }

        // A live object of `team` whose class range is exactly (lo,hi). Fills
        // slotOut with its own teamSlot field when asked.
        bool IsLiveObjectOfRange(void* obj, void* team, const Range& range, int* slotOut)
        {
            const uintptr_t base = reinterpret_cast<uintptr_t>(obj);
            if (base == 0 || (base & 3) != 0)
                return false;
            uintptr_t vtable = 0;
            uint32_t sequence = 0;
            if (!ReadBytesAt(base, &vtable, sizeof(vtable)) || vtable < g_imageBase || vtable >= g_imageEnd)
                return false;
            if (!ReadBytesAt(base + kObjSequenceOffset, &sequence, sizeof(sequence)) || sequence == 0)
                return false;
            uintptr_t ownerTeam = 0;
            if (!ReadBytesAt(base + kObjTeamOffset, &ownerTeam, sizeof(ownerTeam)) ||
                ownerTeam != reinterpret_cast<uintptr_t>(team))
                return false;
            uintptr_t cls = 0;
            int cmin = 0;
            int cmax = 0;
            if (!ReadBytesAt(base + kObjClassOffset, &cls, sizeof(cls)) || cls == 0 ||
                !ReadInt(cls + kClassMinOffset, cmin) || !ReadInt(cls + kClassMaxOffset, cmax))
                return false;
            if (cmin != range.lo || cmax != range.hi)
                return false;
            if (slotOut && !ReadInt(base + kObjSlotOffset, *slotOut))
                return false;
            return true;
        }

        // First live unit of `team` in this range with teamSlot == -1, skipping
        // the excluded pointers. Arena order is stable enough to keep the same
        // ten units on the page between toggles.
        void* FindSlotlessUnit(void* team, const Range& range, void* const* exclude, int excludeCount)
        {
            const uintptr_t arena = EngineGlobals::GameObjectArena();
            if (arena == 0)
                return nullptr;
            for (size_t i = 0; i < kArenaSlots; ++i)
            {
                void* obj = reinterpret_cast<void*>(arena + i * kArenaSlotSize);
                int slot = 0;
                if (!IsLiveObjectOfRange(obj, team, range, &slot))
                    continue;
                if (!IsParkedSlot(range, slot))
                    continue;
                bool excluded = false;
                for (int k = 0; k < excludeCount && !excluded; ++k)
                    excluded = exclude[k] == obj;
                if (!excluded)
                    return obj;
            }
            return nullptr;
        }

        // --- the swap -------------------------------------------------------

        struct SwapResult
        {
            int parked = 0;
            int shown = 0;
        };

        // Page 1 -> page 2 for one category. Records the slotted units, parks
        // them (+0x178 = -1), then fills the range with slotless units.
        // Returns {0,0} - touching nothing - when the range has no slotless
        // unit to show.
        SwapResult SwapToPage2(int category, void* team, const Range& range)
        {
            SwapResult result;
            if (FindSlotlessUnit(team, range, nullptr, 0) == nullptr)
                return result;

            // Gather the off-page candidates (arena order, stable), then pick
            // the page for the cursor: producer ranges show their span (1) at
            // the cursor and advance it; craft ranges always take the first
            // ten.
            void* candidates[kSlotsPerRange] = {};
            int candidateCount = 0;
            while (candidateCount < kSlotsPerRange)
            {
                void* const obj = FindSlotlessUnit(team, range, candidates, candidateCount);
                if (obj == nullptr)
                    break;
                candidates[candidateCount++] = obj;
            }
            if (candidateCount == 0)
                return result;
            int first = 0;
            if (IsProducerRange(range))
            {
                first = g_cursor[category] % candidateCount;
                g_cursor[category] = (first + 1) % candidateCount;
                g_producerShownOrdinal[category] = first;
                g_producerCandidateCount[category] = candidateCount;
            }
            const int span = Span(range);

            const uintptr_t teamAddr = reinterpret_cast<uintptr_t>(team);
            for (int k = 0; k < span; ++k)
            {
                const uintptr_t entryAddr = teamAddr + static_cast<size_t>(range.lo + k) * 4;
                void* obj = nullptr;
                int slot = 0;
                if (!ReadBytesAt(entryAddr, &obj, sizeof(obj)))
                {
                    g_parked[category][k] = nullptr;
                    continue;
                }
                if (obj && IsLiveObjectOfRange(obj, team, range, &slot))
                {
                    g_parked[category][k] = obj;
                    WriteInt(reinterpret_cast<uintptr_t>(obj) + kObjSlotOffset, -1);
                    ++result.parked;
                }
                else
                {
                    g_parked[category][k] = nullptr;
                    if (obj)
                        WritePointer(entryAddr, nullptr);
                }
            }

            for (int k = 0; k < span; ++k)
            {
                void* const obj = candidates[(first + k) % candidateCount];
                if (obj == nullptr)
                    break;
                const int index = range.lo + k;
                if (!WritePointer(teamAddr + static_cast<size_t>(index) * 4, obj) ||
                    !WriteInt(reinterpret_cast<uintptr_t>(obj) + kObjSlotOffset, index))
                    break;
                ++result.shown;
            }
            for (int k = result.shown; k < span; ++k)
                WritePointer(teamAddr + static_cast<size_t>(range.lo + k) * 4, nullptr);
            return result;
        }

        // Page 2 -> page 1 for one category: every listed unit is parked,
        // then each recorded page-1 unit goes back to its own index.
        SwapResult SwapToPage1(int category, void* team, const Range& range)
        {
            SwapResult result;
            g_producerShownOrdinal[category] = 0;
            g_producerCandidateCount[category] = 0;
            const int span = Span(range);
            const uintptr_t teamAddr = reinterpret_cast<uintptr_t>(team);
            for (int k = 0; k < span; ++k)
            {
                const uintptr_t entryAddr = teamAddr + static_cast<size_t>(range.lo + k) * 4;
                void* obj = nullptr;
                if (!ReadBytesAt(entryAddr, &obj, sizeof(obj)) || obj == nullptr)
                    continue;
                WriteInt(reinterpret_cast<uintptr_t>(obj) + kObjSlotOffset, -1);
                WritePointer(entryAddr, nullptr);
            }
            for (int k = 0; k < span; ++k)
            {
                void* obj = g_parked[category][k];
                g_parked[category][k] = nullptr;
                if (obj == nullptr)
                    continue;
                int slot = 0;
                if (!IsLiveObjectOfRange(obj, team, range, &slot))
                    continue; // died while parked
                if (!IsParkedSlot(range, slot))
                {
                    ++result.parked; // the simulation already re-slotted it
                    continue;
                }
                const uintptr_t entryAddr = teamAddr + static_cast<size_t>(range.lo + k) * 4;
                void* current = nullptr;
                if (!ReadBytesAt(entryAddr, &current, sizeof(current)) || current != nullptr)
                    continue; // taken meanwhile: leave it to the self-heal
                if (WritePointer(entryAddr, obj) &&
                    WriteInt(reinterpret_cast<uintptr_t>(obj) + kObjSlotOffset, range.lo + k))
                    ++result.parked;
            }
            return result;
        }

        void ResetState()
        {
            for (int c = 0; c < kCategoryCount; ++c)
            {
                g_swapped[c] = false;
                g_cursor[c] = 0;
                g_producerShownOrdinal[c] = 0;
                g_producerCandidateCount[c] = 0;
                for (int k = 0; k < kSlotsPerRange; ++k)
                    g_parked[c][k] = nullptr;
            }
            g_page2 = false;
            g_team = nullptr;
        }

        // ---- session change + HUD badge ------------------------------------

        void __cdecl SessionEventSink(const OpenShimEvent& event, void* user)
        {
            (void)user;
            // A loaded or fresh session owns its own team arrays; nothing
            // recorded for the previous one may be re-linked into the next
            // (the arena addresses of a save are not the objects of this one).
            if (event.type == static_cast<uint32_t>(OpenShimEventType::SimSessionStarted) ||
                event.type == static_cast<uint32_t>(OpenShimEventType::SimSessionEnded))
            {
                bool any = g_page2;
                for (int c = 0; c < kCategoryCount && !any; ++c)
                    any = g_swapped[c];
                if (any)
                    ResetState();
            }
        }

        // ShimText may allocate on its first use; painters must not, so the
        // label is resolved once, when the HUD slot is registered.
        void ResolveBadgeText()
        {
            try
            {
                const char* const text = ShimText("openshim_ui:unit_page_badge", "PAGE 2/2");
                strncpy_s(g_badgeText, (text != nullptr && text[0] != '\0') ? text : "PAGE 2/2", _TRUNCATE);
            }
            catch (...)
            {
                strncpy_s(g_badgeText, "PAGE 2/2", _TRUNCATE);
            }
        }

        // Runs inside the gauge-draw overlay every HUD frame: a small chip in
        // the top-right corner while page 2 is the list being drawn.
        bool PaintPageBadge(const HudGaugeOverlay::Frame& frame) noexcept
        {
            if (!g_page2 || g_badgeText[0] == '\0')
                return true;
            float textW = 0.0f;
            float textH = 0.0f;
            __try
            {
                frame.measure(frame.style, g_badgeText, &textW, &textH);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
            if (!(textW > 0.0f) || !(textH > 0.0f) || frame.viewW <= 0 || frame.viewH <= 0)
                return true;
            // Same 3% edge margin the autosave notice keeps at the bottom;
            // nothing stock draws in the top-right corner.
            const int margin = static_cast<int>(static_cast<float>(frame.viewH) * 0.03f) + 2;
            const int height = static_cast<int>(2.1f * textH);
            const int x2 = frame.viewW - margin;
            const int y1 = margin;
            const int x1 = x2 - static_cast<int>(textW + 2.0f * textH);
            const int y2 = y1 + height;
            if (x1 < 0 || y2 >= frame.viewH)
                return true;
            return HudGaugeOverlay::DrawPanelText(frame, x1, y1, x2, y2, 0x8C000000u, (x1 + x2) / 2,
                                                  y1 + (height - static_cast<int>(textH)) / 2, g_badgeText,
                                                  0xFFD1FFD1u, 1);
        }

        constexpr uint32_t kReclaimCallOffset = 0x0D; // row window -> the `call TeamFirstEmptySlot`

        // While a category's page 2 is shown, that range's free entries are the
        // gaps the page draws; the stock re-claim would hand them to the parked
        // page-1 units (they sit at teamSlot -1 for exactly as long as page 2 is
        // up) and the page would fill with page-1 units. Answer -1 for that
        // range instead.
        bool SuppressReclaim(void* team, int minSlot, int maxSlot)
        {
            if (!g_page2 || team != g_team)
                return false;
            for (int c = 0; c < kCategoryCount; ++c)
            {
                if (g_swapped[c] && kRanges[c].lo == minSlot && kRanges[c].hi == maxSlot)
                    return true;
            }
            return false;
        }

        int __cdecl ReclaimGuardDecide(void* team, int minSlot, int maxSlot)
        {
            if (g_originalFirstEmptySlot == nullptr)
                return -1;
            const int stock = g_originalFirstEmptySlot(team, minSlot, maxSlot);
            if (stock >= 0 && SuppressReclaim(team, minSlot, maxSlot))
                return -1;
            return stock;
        }

#if defined(_M_IX86)
        // Entered in place of `call TeamFirstEmptySlot` at 0x004ACB53 (thiscall:
        // ecx = team, [esp+4] min, [esp+8] max, ret 8).
        __declspec(naked) void ReclaimGuardThunk()
        {
            __asm
            {
                push dword ptr [esp + 8]   // max
                push dword ptr [esp + 8]   // min (after the first push)
                push ecx                   // team
                call ReclaimGuardDecide
                add esp, 0x0C
                ret 8
            }
        }
#endif

        void WireReclaimRedirect()
        {
            if (g_reclaimWired)
                return;
            const uint32_t site = g_reclaimRowAddr + kReclaimCallOffset;
            bool ok = false;
            uint8_t original[5] = {};
            if (ReadBytesAt(site, original, sizeof(original)) && original[0] == 0xE8)
            {
                int32_t rel = 0;
                std::memcpy(&rel, original + 1, sizeof(rel));
                if (site + 5 + static_cast<uint32_t>(rel) == g_firstEmptySlotAddr)
                {
                    HookEngine::PatchDef patch;
                    patch.address = site;
                    patch.type = HookEngine::PatchType::REL32;
                    patch.name = "Craft::Simulate slot re-claim (unit page)";
                    patch.verified = true;
                    patch.expected_original.assign(original, original + sizeof(original));
                    const int32_t newRel =
                        static_cast<int32_t>(reinterpret_cast<uintptr_t>(&ReclaimGuardThunk)) -
                        static_cast<int32_t>(site + 5);
                    patch.payload.assign(5, 0);
                    patch.payload[0] = 0xE8;
                    std::memcpy(patch.payload.data() + 1, &newRel, sizeof(newRel));
                    ok = HookEngine::ApplyPatch(patch);
                }
            }
            if (!ok)
            {
                if (!g_reclaimWarned)
                {
                    g_reclaimWarned = true;
                    LogShimA(LogLevel::Warn, kComponent,
                             "[UNITPAGE] slot re-claim not redirected; page 2 may show page-1 units in its free entries");
                }
                return;
            }
            g_originalFirstEmptySlot = reinterpret_cast<FnFirstEmptySlot>(g_firstEmptySlotAddr);
            g_reclaimWired = true;
            LogShimA(LogLevel::Info, kComponent,
                     "[UNITPAGE] Craft slot re-claim redirected at 0x%08X; page 2 keeps its gaps", site);
        }

        // Declared in bzr_hooks_internal.h: true while [Gameplay]
        // ExtendedBuildingCap is enabled, installed and single player.
        bool OffenseOverflowBuildingCapActive();

        void ApplyToggle()
        {
            if (!Hooks::OffenseOverflowExtendsAutoGroup())
                return;
            const bool producerPages = Hooks::OffenseOverflowBuildingCapActive();
            void* team = UserTeam();
            if (team == nullptr)
                return;
            if (team != g_team)
            {
                ResetState();
                g_team = team;
            }

            if (!g_page2)
            {
                int parked = 0;
                int shown = 0;
                bool any = false;
                char detail[96] = {};
                for (int c = 0; c < kCategoryCount; ++c)
                {
                    if (g_swapped[c])
                        continue;
                    if (IsProducerRange(kRanges[c]) && !producerPages)
                        continue;
                    const SwapResult s = SwapToPage2(c, team, kRanges[c]);
                    parked += s.parked;
                    shown += s.shown;
                    if (s.shown > 0)
                    {
                        g_swapped[c] = true;
                        any = true;
                    }
                    if (s.shown > 0)
                    {
                        char piece[24] = {};
                        sprintf_s(piece, " %s=%d/%d", kRanges[c].name, s.shown, s.parked);
                        strcat_s(detail, piece);
                    }
                }
                if (!any)
                {
                    if (g_logBudget > 0)
                    {
                        --g_logBudget;
                        LogShimA(LogLevel::Info, kComponent,
                                 "[UNITPAGE] nothing on page 2 (no slotless units outside the ten slots)");
                    }
                    return;
                }
                g_page2 = true;
                if (g_logBudget > 0)
                {
                    --g_logBudget;
                    LogShimA(LogLevel::Info, kComponent,
                             "[UNITPAGE] page 2 shown: %d unit(s) listed, %d parked (%s)", shown, parked,
                             detail[0] == ' ' ? detail + 1 : detail);
                }
            }
            else
            {
                // Producers cycle monotonically through their copies before
                // the page returns to 1 (user, 2026-12-20: "pressing alt it
                // always goes back to 1 then the one that goes next" - the
                // wanted cycle is 1/4, 2/4, 3/4, 4/4, then wrap to 1/4). While
                // any producer still has a copy to show, the press restores
                // page 1 and steps straight back to page 2 with the cursors
                // advanced - only the full wrap leaves page 1 up.
                bool producerPending = false;
                for (int c = 0; c < kCategoryCount; ++c)
                {
                    if (!g_swapped[c] || !IsProducerRange(kRanges[c]))
                        continue;
                    if (g_producerCandidateCount[c] > 0 &&
                        g_producerShownOrdinal[c] + 1 < g_producerCandidateCount[c])
                    {
                        producerPending = true;
                        break;
                    }
                }

                int restored = 0;
                for (int c = 0; c < kCategoryCount; ++c)
                {
                    if (!g_swapped[c])
                        continue;
                    const SwapResult s = SwapToPage1(c, team, kRanges[c]);
                    restored += s.parked;
                    g_swapped[c] = false;
                }
                g_page2 = false;

                if (producerPending)
                {
                    // Step back onto page 2: SwapToPage2 advances every
                    // producer cursor by one, so the rows read "3/4", "4/4"
                    // and so on without the 1/N interleave.
                    int parked = 0;
                    int shown = 0;
                    bool any = false;
                    char detail[96] = {};
                    for (int c = 0; c < kCategoryCount; ++c)
                    {
                        if (g_swapped[c])
                            continue;
                        if (IsProducerRange(kRanges[c]) && !producerPages)
                            continue;
                        const SwapResult s = SwapToPage2(c, team, kRanges[c]);
                        parked += s.parked;
                        shown += s.shown;
                        if (s.shown > 0)
                        {
                            g_swapped[c] = true;
                            any = true;
                            char piece[24] = {};
                            sprintf_s(piece, " %s=%d/%d", kRanges[c].name, s.shown, s.parked);
                            strcat_s(detail, piece);
                        }
                    }
                    if (any)
                    {
                        g_page2 = true;
                        if (g_logBudget > 0)
                        {
                            --g_logBudget;
                            LogShimA(LogLevel::Info, kComponent,
                                     "[UNITPAGE] page 2 shown: %d unit(s) listed, %d parked (%s)", shown, parked,
                                     detail[0] == ' ' ? detail + 1 : detail);
                        }
                        return;
                    }
                    // nothing left to show: fall through to the page 1 log
                }
                else
                {
                    // Full wrap: the next page-2 entry starts at the first
                    // parked copy again ("2/N").
                    for (int c = 0; c < kCategoryCount; ++c)
                    {
                        if (!IsProducerRange(kRanges[c]))
                            continue;
                        g_cursor[c] = 0;
                        g_producerShownOrdinal[c] = 0;
                    }
                }
                if (g_logBudget > 0)
                {
                    --g_logBudget;
                    LogShimA(LogLevel::Info, kComponent, "[UNITPAGE] page 1 restored (%d unit(s))", restored);
                }
            }
        }

        // --- key/install plumbing ------------------------------------------

        LRESULT CALLBACK PageWndProc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam)
        {
            const bool keyDown = msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN;
            const bool keyUp = msg == WM_KEYUP || msg == WM_SYSKEYUP;
            if ((keyDown || keyUp) && wparam == VK_MENU)
            {
                const unsigned long bits = static_cast<unsigned long>(lparam);
                const bool autorepeat = (bits & (1UL << 30)) != 0;
                const bool ctrl = GetKeyState(VK_CONTROL) < 0;
                const bool shift = GetKeyState(VK_SHIFT) < 0;
                const bool win = GetKeyState(VK_LWIN) < 0 || GetKeyState(VK_RWIN) < 0;
                if (!autorepeat && !ctrl && !shift && !win)
                {
                    if (keyDown)
                        g_pendingAdvance.store(true, std::memory_order_release);
                    return 0; // plain Alt is the page key: never reaches the game
                }
            }
            return g_prevWndProc ? CallWindowProcA(g_prevWndProc, hwnd, msg, wparam, lparam)
                                 : DefWindowProcA(hwnd, msg, wparam, lparam);
        }

        BOOL CALLBACK FindGameWindowCb(HWND hwnd, LPARAM context)
        {
            char title[256] = {};
            GetWindowTextA(hwnd, title, sizeof(title));
            if (std::strstr(title, "Battlezone 98 Redux") != nullptr)
            {
                *reinterpret_cast<HWND*>(context) = hwnd;
                return FALSE;
            }
            return TRUE;
        }

        void EnsureInstalled()
        {
            if (g_getTeamFn == nullptr || !g_reclaimWired)
            {
                // GetUserTeam FUN_00462370 (`mov eax,[0x00917A70]`), the
                // Craft::Simulate re-claim call site and its callee. Bound like
                // offense_overflow.cpp does it: ResolveNamedAddress only answers
                // for rows this process already bound, and a SteamStub page can
                // delay the mapping, so bind (and retry next tick).
                if (reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr)) != 0x400000)
                    return;
                uint32_t getTeamAddress = 0;
                const HookEngine::EngineRow rows[] = {
                    { "HudFadeGetTeam", &getTeamAddress },
                    { "CraftSlotReclaimFirstEmptySlotCall", &g_reclaimRowAddr },
                    { "TeamFirstEmptySlot", &g_firstEmptySlotAddr },
                };
                if (!HookEngine::BindEngineRows("unit page swap", rows))
                {
                    if (!g_getTeamLogged)
                    {
                        g_getTeamLogged = true;
                        LogShimA(LogLevel::Warn, kComponent,
                                 "[UNITPAGE] engine rows did not bind; Alt page key off");
                    }
                    return;
                }
                g_getTeamFn = reinterpret_cast<void*>(getTeamAddress);
                WireReclaimRedirect();
            }
            // Session-change guard: clear the page state when a mission starts
            // or ends, so a save loaded while page 2 was up cannot re-link the
            // previous scene's parked set into the new one.
            if (!g_eventsWired)
                g_eventsWired = SubscribeEvents(&SessionEventSink, nullptr);
            // The "PAGE 2/2" HUD chip (gauge-draw overlay slot).
            if (!g_badgeWired && HudGaugeOverlay::Ensure())
            {
                ResolveBadgeText();
                HudGaugeOverlay::SetPainter(HudGaugeOverlay::Slot::UnitPage, &PaintPageBadge);
                g_badgeWired = true;
            }
            if (g_imageBase == 0)
            {
                HMODULE exe = GetModuleHandleW(nullptr);
                if (exe == nullptr)
                    return;
                g_imageBase = reinterpret_cast<uintptr_t>(exe);
                const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(exe);
                if (dos->e_magic != IMAGE_DOS_SIGNATURE)
                    return;
                const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(
                    reinterpret_cast<const uint8_t*>(exe) + dos->e_lfanew);
                if (nt->Signature != IMAGE_NT_SIGNATURE)
                    return;
                g_imageEnd = g_imageBase + nt->OptionalHeader.SizeOfImage;
            }

            if (g_window != nullptr || g_windowAttempted)
                return;
            HWND found = nullptr;
            EnumThreadWindows(GetCurrentThreadId(), FindGameWindowCb, reinterpret_cast<LPARAM>(&found));
            if (found == nullptr)
                return; // window not created yet; retried next tick
            g_windowAttempted = true;
            SetLastError(ERROR_SUCCESS);
            const auto previous = reinterpret_cast<WNDPROC>(SetWindowLongPtrA(
                found, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&PageWndProc)));
            if (previous == nullptr && GetLastError() != ERROR_SUCCESS)
            {
                LogShimA(LogLevel::Warn, kComponent,
                         "[UNITPAGE] could not subclass the game window (error=%lu)", GetLastError());
                return;
            }
            g_prevWndProc = previous;
            g_window = found;
            LogShimA(LogLevel::Info, kComponent,
                     "[UNITPAGE] Alt toggles the unit list page 2 of 2 (hwnd=%p previous=%p)",
                     found, previous);
        }
    }

    void Request()
    {
        g_pending.store(true, std::memory_order_release);
    }

    bool ProducerPageCopyInfo(int producerSlot, int& ordinal, int& total)
    {
        ordinal = 0;
        total = 0;
        if (producerSlot < 1 || producerSlot > 4)
            return false;
        const int category = producerSlot + 2; // kRanges: recycler(3)..constructor(6)
        if (category >= kCategoryCount)
            return false;
        if (!g_page2 || !g_swapped[category] || g_producerCandidateCount[category] <= 0)
            return false;
        // Counts read across the whole class, the slotted one included (user,
        // 2026-12-20: rows read "1/3", Alt "2/2 2/3 etc"). Copy 1 is the
        // slotted unit; parked candidate k is copy k + 2; total = parked + 1.
        ordinal = g_producerShownOrdinal[category] + 2;
        total = g_producerCandidateCount[category] + 1;
        return true;
    }

    bool PageKeyArmed()
    {
        return g_window != nullptr;
    }

    const char* AltRowLabelText()
    {
        // The game draws the row from this pointer later in the same frame,
        // and another row's label may be asked for in between: keep our own
        // copy (the rts_order_queue label path does the same).
        static char buffer[64] = {};
        try
        {
            const char* const text = ShimText("openshim_ui:unit_page_alt_label", "Change Page");
            if (text != nullptr && text[0] != '\0')
            {
                strncpy_s(buffer, text, _TRUNCATE);
                return buffer;
            }
        }
        catch (...)
        {
        }
        return "Change Page";
    }

    void Tick()
    {
        if (!Hooks::OffenseOverflowExtendsAutoGroup())
            return;
        EnsureInstalled();
        if (g_window == nullptr)
            return;
        if (g_pendingAdvance.exchange(false, std::memory_order_acq_rel))
        {
            // With a lone producer selected, plain Alt advances the selection
            // to the next producer of its class (its build menu follows).
            // Otherwise the press stays the unit-page toggle (user 2026-12-20
            // ask: "in the build menu i press ALT then it changes to the next
            // factory and it shows its menu").
            if (!Hooks::OffenseOverflowBuildingCapActive() ||
                !Hooks::OffenseOverflowAdvanceProducerSelection())
                ApplyToggle();
            return;
        }
        if (!g_pending.exchange(false, std::memory_order_acq_rel))
            return;
        ApplyToggle();
    }
}
