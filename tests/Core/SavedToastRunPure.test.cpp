#include <doctest/doctest.h>

#include "Ui/SavedToastRunPure.h"

using smatchet::grid::NextSavedToastRun;
using smatchet::grid::SavedToastRun;

// What the one "saved" toast says about a run of grid edits, and how many of them its Undo takes back.

TEST_CASE("NextSavedToastRun: single edits count up, and Undo takes back one") {
    SavedToastRun run = NextSavedToastRun(SavedToastRun(), /*toastLive=*/false, 0);
    CHECK(run.Edits == 1);
    CHECK(run.LastStep == 1);
    run.ToastUndoId = 7;
    run = NextSavedToastRun(run, true, 0);
    CHECK(run.Edits == 2);
    CHECK(run.LastStep == 1);
    CHECK(run.ToastUndoId == 7);
}

TEST_CASE("NextSavedToastRun: a toast that is gone starts a new run") {
    SavedToastRun run;
    run.ToastUndoId = 7;
    run.Edits = 4;
    run.LastStep = 4;
    run.LastGroup = 9;
    const SavedToastRun next = NextSavedToastRun(run, /*toastLive=*/false, 9);
    CHECK(next.Edits == 1);
    CHECK(next.LastStep == 1);
    CHECK(next.ToastUndoId == 0);
}

TEST_CASE("NextSavedToastRun: edits of one group are one step of the Undo") {
    SavedToastRun run = NextSavedToastRun(SavedToastRun(), false, 0);
    run = NextSavedToastRun(run, true, 5);
    CHECK(run.LastStep == 1); // the first edit of group 5
    run = NextSavedToastRun(run, true, 5);
    CHECK(run.Edits == 3);
    CHECK(run.LastStep == 2);
    run = NextSavedToastRun(run, true, 6);
    CHECK(run.LastStep == 1);
    run = NextSavedToastRun(run, true, 0);
    run = NextSavedToastRun(run, true, 0); // 0 is "on its own", never a shared group
    CHECK(run.Edits == 6);
    CHECK(run.LastStep == 1);
}
