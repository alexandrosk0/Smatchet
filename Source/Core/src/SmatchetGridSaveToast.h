#pragma once

// The toasts that report saved grid edits and carry their Undo. Private to the grid commit pipeline
// (SmatchetGridFieldEditPipeline.cpp).

#include "Ui/SmatchetToast.h"

#include <cstdint>
#include <string>

class AppController;
struct PendingFieldEdit;
struct UiDrawSession;

/// Puts the Undo button's toast on a landed entry and keeps its id, so taking the entry can remove the button.
void PushUndoToast(AppController& app, UiDrawSession& d, std::uint64_t entryId, const std::string& title,
                   const std::string& message, bool opensCenter, ToastType type, int durationMs,
                   ToastRowAction rowAction);

/// One edit was saved. Edits saved while the "saved" toast is still up update that toast
/// (UiDrawSession::savedToastRun): it counts them, and its Undo takes back the last one. An undo's or a redo's own
/// commit says so in a toast of its own, and a bulk row stays quiet (its job's summary toast reports).
void PushSavedToast(AppController& app, UiDrawSession& d, const PendingFieldEdit& edit, bool bulkRow);

/// A history entry was taken (undone or redone), so its toast must not offer the same Undo again: the button goes, and
/// so does a toast that counts a run, since its text names what that button did.
void SettleTakenEntryToast(UiDrawSession& d, std::uint64_t toastUndoId);
