#ifndef SMATCHET_TYPES_FIELD_EDIT_TYPES_H
#define SMATCHET_TYPES_FIELD_EDIT_TYPES_H

// Types/FieldEditTypes.h — FieldEditResult relocated out of AppController.h (fan-in
// Phase 3, docs/plans/appcontroller-fan-in.md). Was nested as AppController::FieldEditResult;
// moved to the global namespace here (rank-0 leaf) and re-exported via
// `using FieldEditResult = ::FieldEditResult;` inside AppController, so the ~115 includers
// that name AppController::FieldEditResult see an identical type with zero source change.
// Field-edit is an actively-developed surface, so isolating this struct's edits from the
// full includer recompile is the highest-value Phase-3 relocation.

#include <string>
#include <unordered_map>

struct FieldEditResult {
    bool Ok = false;
    std::string Error;
    /// Transport-shaped Error (retryable per TrackerError::IsRetryable), classified where the
    /// pipeline flattens the mutation's TrackerError (N12 item 13b). Local-validation errors
    /// keep the default false — they are never offline-queueable.
    bool ErrorTransient = false;
    /// The client holds this one edit back (TrackerError::WaitsForSetup), which says nothing about whether the tracker
    /// can be reached: queued without a probe, and other edits go on.
    bool ErrorWaits = false;
    /// The mutation was cancelled (TrackerErrorKind::Cancelled: the app-lifetime shutdown token stops a request, or its
    /// retry, before it is sent). Queued like a transient failure: a field edit replaces the value and replay checks
    /// the conflict base, so sending it again is safe even when an earlier, failed attempt may have landed.
    bool ErrorCancelled = false;
    /// Nothing of this edit was sent (TrackerError::RequestNotSent), so a message may say so.
    bool ErrorNotSent = false;
    /// The settings named another account or GitHub server between a refused send and its retry, which was not sent.
    bool ErrorOtherTarget = false;
    /// The tracker refused the sign-in or the permission (TrackerErrorKind::Auth).
    bool ErrorAuth = false;
    /// The edit waits in the offline queue: these values are shown, but the tracker does not have them yet.
    bool Queued = false;
    std::unordered_map<std::string, std::string> UpdatedDisplayValues;
    /// The document this edit writes (ADF JSON text or HTML), by field id, for fields the tracker stores as one.
    /// Applied to CachedTicket::fieldRichValues; a field updated without an entry here loses its old rich value.
    std::unordered_map<std::string, std::string> UpdatedRichValues;
};

#endif // SMATCHET_TYPES_FIELD_EDIT_TYPES_H
