#pragma once

// The credential fields of Preferences as the user edits them (std::string fields of UiDrawSession): filled from the
// settings when the window opens, copied back by Save & Sync, wiped when it closes. No ImGui, so a unit test covers it.
// UI thread only.

#include <array>
#include <cstddef>
#include <string>
#include <tuple>

#include "ConfigManager.h"
#include "SmatchetUiSession.h"

namespace SmatchetPreferencesUiDetail {

constexpr std::size_t kTrackerConnectionFields = std::tuple_size<TrackerConnectionText>::value;

/// Every tracker credential field and the extra Jira sites.
void LoadTrackerCredentialDraft(UiDrawSession& d);
/// The part of it that a save may have changed: the Jira sites. What the fields hold then is the new baseline.
void LoadJiraCredentialDraft(UiDrawSession& d);

/// The site, login and tracker type fields (the connection) differ from `from`.
bool TrackerConnectionDiffers(const UiDrawSession& d, const TrackerConnectionText& from);
void NoteTrackerConnection(const UiDrawSession& d, TrackerConnectionText& to);

/// The site a Jira domain field names; "" for text that is no site.
std::string JiraSiteFromField(const std::string& text);
/// An extra site's Domain field holds text that JiraSiteFromField refuses.
bool JiraSiteRefused(const UiDrawSession::JiraBackendEditRow& row);

/// Draft to settings, without the extra Jira sites.
void CopyTrackerCredentialDraft(const UiDrawSession& d, TrackerConfig& cfg);
/// Draft to settings.
void CopyTrackerDraftToConfig(const UiDrawSession& d, TrackerConfig& cfg);
/// A field differs from the saved value.
bool TrackerPrefsFieldsDiffer(const UiDrawSession& d);

/// Overwrites every secret the closed window no longer needs. Opening it again loads them from the settings.
void WipeCredentialDrafts(UiDrawSession& d);
/// Overwrites the secrets of a copy of the settings. Never pass the live settings.
void WipeSecrets(TrackerConfig& cfg);

/// The settings as a save of the fields would leave them, for a check or a connection test. Wiped with the object.
struct CandidateConfig {
    TrackerConfig Config;

    explicit CandidateConfig(const UiDrawSession& d) : Config(d.cfg) { CopyTrackerDraftToConfig(d, Config); }
    ~CandidateConfig() { WipeSecrets(Config); }
    CandidateConfig(const CandidateConfig&) = delete;
    CandidateConfig& operator=(const CandidateConfig&) = delete;
};

} // namespace SmatchetPreferencesUiDetail
