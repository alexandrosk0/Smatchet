#pragma once
// First-run tracker-setup decisions (dev-onboarding-first-run-quickstart plan, slice 2).
// Pure + ImGui-free so the Preferences Tracker tab and the bucket-A rig can share one
// definition of "is this install still being set up?". No network, no disk, no globals.
//
// State source: this helper deliberately owns NO persisted flag of its own. The
// "has this install ever had a working tracker?" latch already exists as
// TrackerConfig::BackendHasBeenReachable (ConfigManager.h:148) — set once the live
// connectivity tick observes AuthenticatedReachable (SmatchetUI.cpp:689-693), persisted
// via the kBoolFields table, and already gating the menu bar (SmatchetUI_MainMenu.cpp:144)
// and the grid body (SmatchetActiveProjectGridTable.cpp:484). A second
// `TrackerSetupCompleted` key would be a second source of truth for one state; see the
// plan's § Deviations.

// Bare include per the source-core-dir-reorg convention: Source/Core/include/Config is on
// the include path for both the core targets and the doctest rig.
#include "ConfigManager.h"

#include <string>

namespace TrackerSetupPure {

/// True when every credential field the ACTIVE backend needs is non-empty. Thin alias over
/// ConfigManager::BackendCredentialsPresent (ConfigManager_Views.cpp:283) resolved against
/// cfg.TrackerType — the per-backend required-field table lives there and stays single-source.
bool CredentialFieldsComplete(const TrackerConfig& cfg);

/// True while the Tracker tab should show the first-run explainer: either the backend has
/// never been confirmed reachable, or the credential fields are incomplete. Veterans migrate
/// for free — `backend_has_been_reachable` is already persisted, so an existing user who has
/// ever connected reads false here without a migration pass.
bool NeedsSetup(const TrackerConfig& cfg);

/// The first required credential field of the ACTIVE backend that is still empty, in on-screen
/// order, as a stable id the Preferences page maps to its label: "domain", "api_token" (Jira);
/// "plane_url", "plane_workspace", "plane_api_key" (Plane); "github_pat", "github_owner",
/// "github_repo" (GitHub); "linear_api_key", "linear_team" (Linear). Empty exactly when
/// CredentialFieldsComplete(cfg) is true. Drives the disabled Connect / Test connection
/// buttons' "Fill in <field>" tooltip (INPUT_UX_AUDIT #76).
std::string FirstMissingCredentialField(const TrackerConfig& cfg);

/// True while the first-run lock holds the menu bar and keeps Preferences open: the backend has
/// never been reachable and the user has not pressed "Skip for now (read-only)" this session
/// (INPUT_UX_AUDIT #83). The skip is session-only on purpose: it never latches
/// BackendHasBeenReachable, so the tracker-dependent surfaces that read that flag stay gated.
bool FirstRunMenuLocked(const TrackerConfig& cfg, bool skippedThisSession);

/// Stable digest of the credential fields the ACTIVE backend authenticates with, used to pin a
/// green "Test connection" verdict to the exact values that were probed. Save & Sync recomputes
/// it from the live buffers and refuses to clear read-only when it differs, so probing, then
/// editing the token, then saving cannot unlock on an unverified value.
/// FNV-1a over backend key + fields, hex-encoded. Not a security primitive — it never leaves
/// memory and only has to change when a field changes. Deliberately returns a digest rather
/// than the raw values so the session struct does not hold a second plaintext copy of a token.
std::string CredentialFingerprint(const TrackerConfig& cfg);

/// Applies the first-run unlock that Save & Sync performs, and reports whether it fired.
/// Unlocks only when read-only is still on AND `verifiedFingerprint` is a non-empty pin that
/// still matches `cfg` — i.e. the exact values a "Test connection" probe returned
/// AuthenticatedReachable for. On that edge BOTH halves of the first-run state move together:
/// ReadOnlyMode clears and BackendHasBeenReachable latches. Clearing only the former would
/// leave NeedsSetup(), the locked main menu and the grid welcome state all still reading
/// first-run until the connectivity monitor independently latched the same verdict a tick
/// later. Pure so the pairing is covered by the bucket-A rig rather than only in a live frame.
/// The pin is ONE-SHOT: it is consumed (cleared) on the firing edge, which is why it is taken
/// by non-const reference. Without that, a user who re-checks "Read-only mode" later in the
/// same Preferences session and saves again with unchanged credentials would have the surviving
/// pin match a second time and their deliberate choice silently reverted with no cue.
bool ApplyVerifiedSaveUnlock(TrackerConfig& cfg, std::string& verifiedFingerprint);

/// The non-mutating half of ApplyVerifiedSaveUnlock: true when a Save with `cfg` as it stands
/// would fire the unlock. Lets the Save & Sync button count a pending unlock as work without
/// treating every green probe on an already-set-up install as unsaved state.
bool WouldApplyVerifiedSaveUnlock(const TrackerConfig& cfg, const std::string& verifiedFingerprint);

/// The tracker accepted the credentials for the first time. Records that, and turns read-only mode off when it is on
/// only because a first run starts that way (#2952); one the user chose stays. True when it was turned off.
bool ApplyFirstConnection(TrackerConfig& cfg);

} // namespace TrackerSetupPure
