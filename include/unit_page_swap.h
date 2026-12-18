// unit_page_swap.h
// BZR Open Shim - [Gameplay] ExtendedUnitCap, page 2 of the unit list
//
// Copyright (C) 2026 BZR Open Shim contributors
// SPDX-License-Identifier: MIT
//
// Units past the 10 team slots carry teamSlot = -1 and are missing from the
// command panel's unit list (OpenShim's own gap note in
// Docs/OFFENSIVE_UNIT_SLOT_CAP.md, "Gap: extra units are missing from the
// key-2 menu"). This swaps the three unit slot ranges between the ten slotted
// units (page 1) and up to ten slotless ones (page 2), so the stock panel -
// which reads Team slot entries live while it renders - draws the other page
// with no render change. Alt toggles.
//
// The swap mirrors what the game itself does: Team+0 is an array of object
// pointers (0 = empty, Team::SetSlot 0x005E0F50 / GetSlot 0x005E0F70 /
// FirstEmptySlot 0x005E0F90), and each object's own slot index lives at
// +0x178, written next to the array in GameObject::Init 0x004DB650.

#pragma once

namespace BZROpenShim::UnitPageSwap
{
    /// Cheap: returns immediately unless a key request is waiting. Runs on the
    /// game thread (the frame seam that also drives AutoSave/QuickSave), which
    /// is where the slot writes are safe.
    void Tick();

    /// Called from the window procedure (any thread): arms one page flip.
    void Request();

    /// True once the Alt page key is installed (ExtendedUnitCap active and the
    /// game window chained). The ALT command row uses it to decide whether to
    /// name the page key instead of the stock "No Action".
    bool PageKeyArmed();

    /// The ALT row's label while it holds no command ("Change Page"),
    /// localized. The pointer is stable for the frame; copy if kept.
    const char* AltRowLabelText();

    /// While page 2 shows a cycled producer copy, reports its 1-based index
    /// among the parked copies and the copy count (the category row labels it
    /// "Factory 1/2"). False when page 2 is not up for that single-slot
    /// producer class (1 = Recycler .. 4 = Constructor).
    bool ProducerPageCopyInfo(int producerSlot, int& ordinal, int& total);
}
