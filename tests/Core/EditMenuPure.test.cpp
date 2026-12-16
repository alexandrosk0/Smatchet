// Bucket-A doctest for the Edit menu's enabled state (Ui/EditMenuPure.h, input UX audit #159). Header-only.

#include "Ui/EditMenuPure.h"

#include <doctest/doctest.h>

using smatchet::ui::ComputeEditMenuState;
using smatchet::ui::EditMenuInputs;
using smatchet::ui::EditMenuState;

namespace {
EditMenuInputs Live() {
    EditMenuInputs in;
    in.GridHasCells = true;
    in.HasSelectionOrActiveCell = true;
    in.HasSelection = true;
    in.HasUndoEntry = true;
    in.HasRedoEntry = true;
    return in;
}
} // namespace

TEST_CASE("EditMenu: with a grid, a selection and both histories every item is on") {
    const EditMenuState s = ComputeEditMenuState(Live());
    CHECK(s.Undo);
    CHECK(s.Redo);
    CHECK(s.Cut);
    CHECK(s.Copy);
    CHECK(s.Paste);
    CHECK(s.SelectAll);
}

TEST_CASE("EditMenu: no grid rows or columns leaves only the history items") {
    EditMenuInputs in = Live();
    in.GridHasCells = false;
    const EditMenuState s = ComputeEditMenuState(in);
    CHECK_FALSE(s.Cut);
    CHECK_FALSE(s.Copy);
    CHECK_FALSE(s.Paste);
    CHECK_FALSE(s.SelectAll);
    CHECK(s.Undo); // the pane may have shown rows a moment ago; its history still applies
    CHECK(s.Redo);
}

TEST_CASE("EditMenu: Undo and Redo follow their own stack") {
    EditMenuInputs in = Live();
    in.HasUndoEntry = false;
    EditMenuState s = ComputeEditMenuState(in);
    CHECK_FALSE(s.Undo);
    CHECK(s.Redo);
    in.HasUndoEntry = true;
    in.HasRedoEntry = false;
    s = ComputeEditMenuState(in);
    CHECK(s.Undo);
    CHECK_FALSE(s.Redo);
}

TEST_CASE("EditMenu: Cut and Paste take the active cell alone, Copy needs a selection") {
    EditMenuInputs in = Live();
    in.HasSelection = false; // an active cell, no range or row selection
    EditMenuState s = ComputeEditMenuState(in);
    CHECK(s.Cut);
    CHECK(s.Paste);
    CHECK_FALSE(s.Copy);
    in.HasSelectionOrActiveCell = false; // nothing at all
    s = ComputeEditMenuState(in);
    CHECK_FALSE(s.Cut);
    CHECK_FALSE(s.Paste);
    CHECK(s.SelectAll);
}

TEST_CASE("EditMenu: a pane behind another dock tab turns Cut and Paste off, since it would never run them") {
    EditMenuInputs in = Live();
    in.PaneDrawn = false;
    const EditMenuState s = ComputeEditMenuState(in);
    CHECK_FALSE(s.Cut);
    CHECK_FALSE(s.Paste);
    CHECK(s.Undo);
    CHECK(s.Copy);
    CHECK(s.SelectAll);
}

TEST_CASE("EditMenu: read-only mode turns every write item off and keeps Copy and Select All") {
    EditMenuInputs in = Live();
    in.ReadOnlyMode = true;
    const EditMenuState s = ComputeEditMenuState(in);
    CHECK_FALSE(s.Undo);
    CHECK_FALSE(s.Redo);
    CHECK_FALSE(s.Cut);
    CHECK_FALSE(s.Paste);
    CHECK(s.Copy);
    CHECK(s.SelectAll);
}
