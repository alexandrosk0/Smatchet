// Define NOMINMAX / WIN32_LEAN_AND_MEAN before any include that transitively
// pulls in <windows.h> (SQLiteCpp via AppController.h chain) — otherwise the
// preprocessor defines `min` / `max` as macros and `std::min(...)` later in
// this TU fails to parse. Mirrors the same dance in AppController.cpp.
#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#endif

#include "SmatchetUI.h"
#include "SmatchetPreferencesUi_detail.h"

#if defined(SMATCHET_WITH_AI)
#include "AiAssistantController.h"
#include "AiClientFactory.h"
#include "AiEndpointSanitize.h"
#include "AiModelCatalog.h"
#include "AiPrefsValidator.h"
#include "AiTypes.h"
#include "IAiClient.h"
#endif

#include "AppController.h"
#include "Config/CacheBackendKeyPure.h"
#include "ConfigManager.h"
#include "JiraBackendInstancesPure.h"
#include "EmailMaskForLog.h"
#include "IssueDraft.h"
#include "Logger.h"
#include "SecureRandom.h"
#include "SmatchetUiSession.h"
#include "Ui/SmatchetSubmitKeys.h"
#include "SmatchetWindowExpand.h"
#include "Tracker/TrackerBackendKind.h"
#include "TrackerFieldValueUtils.h"
#include "TrackerSetupPure.h"
#include "SmatchetImGuiFonts.h"
#include "FieldCatalogCache.h"
#include "SmatchetHelpMarker.h"
#include "SmatchetLocalization.h"
#include "SmatchetToast.h"
#include "SmatchetTheme.h"
#include "Ui/McpServerInfoTextPure.h" // LanTokenTooShort
#include "Ui/SmatchetInput.h"
#include "Ui/SmatchetPrefsSearchFocus.h"
#include "Ui/SmatchetSecretInput.h"
#include "Ui/SmatchetHotkeyCapture.h"
#include "Ui/SmatchetInlineError.h"
#include "Ui/SmatchetIconButtons.h"

#include "IconsFontAwesome6.h"
#include "imgui.h"
#include "imgui_internal.h" // ClearActiveID, GImGui->LastItemData
#include "Ui/SmatchetDialogScope.h"
#include "Ui/SmatchetUnsavedQuery.h"
#include "SmatchetLocalizedImGui.h"
// Routes all ImGui::* calls in this TU through the localization/wrapper namespace.
#define ImGui SmatchetLocalizedImGui

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <iterator>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "PluginHost.h" // plugin preferences pages (DrawPreferencesPages) in every build

namespace {

std::string JoinCsv(const std::vector<std::string>& values) {
    std::string out;
    for (size_t i = 0; i < values.size(); ++i) {
        if (i != 0) {
            out += ", ";
        }
        out += values[i];
    }
    return out;
}

// Settings that wait for a restart show their running value in Preferences. An edit of one there is the user's choice,
// so a value a command wrote for it before is dropped (ConfigManager::ChooseConfigKeys). Without this, toggling a
// checkbox back to what it showed, or saving new credentials for the current site, kept the command's value for the
// next start. Only an edit counts: a save that leaves the field alone keeps the command's value.
#if defined(SMATCHET_WITH_MCP)
// Call before the edits are copied into `d.cfg`. `tokenCommittable` false: the remote bind waits for the token field,
// so the server never opens to the network under the token being replaced.
std::vector<std::string> EditedMcpRestartConfigKeys(const UiDrawSession& d, bool portCommittable,
                                                    bool tokenCommittable) {
    std::vector<std::string> keys;
    if (d.mcpEnabled != d.cfg.McpEnabled) {
        keys.push_back("mcp_enabled");
    }
    if (portCommittable && d.mcpPort != d.cfg.McpPort) {
        keys.push_back("mcp_port");
    }
    if (tokenCommittable && d.mcpAllowRemote != d.cfg.McpAllowRemote) {
        keys.push_back("mcp_allow_remote");
    }
    if (d.mcpAllowLuaExecution != d.cfg.McpAllowLuaExecution) {
        keys.push_back("mcp_allow_lua_execution");
    }
    return keys;
}
#endif

// The tracker connection is one unit: new credentials for the site Preferences shows choose that site too, so they
// never reach a site a command left waiting for the restart. An edit is a change of these buffers since they loaded,
// even one typed back; never a comparison with `d.cfg`, whose tracker type a pane switch moves. An edit of another
// tracker's fields (a GitHub token, an extra Jira site) leaves these alone.

// The connection fields as one string.
std::string TrackerConnectionBuffers(const UiDrawSession& d) {
    std::string out;
    for (const char* buf : {d.domainBuf, d.emailBuf, d.tokenBuf, d.trackerTypeBuf, d.planeUrlBuf, d.planeWorkspaceBuf,
                            d.planeApiKeyBuf}) {
        out += buf;
        out += '\x1f';
    }
    return out;
}

const std::vector<std::string>& TrackerRestartConfigKeys() {
    static const std::vector<std::string> keys = {"domain", "email", "tracker_type", "plane_url",
                                                  "plane_workspace_slug"};
    return keys;
}

template <size_t N> void CopyStringToBuffer(char (&dst)[N], const std::string& str) {
    static_assert(N > 0, "CopyStringToBuffer requires a non-empty char array");
    std::memset(dst, 0, N);
    const size_t cap = N - 1;
    const size_t n = (std::min)(str.size(), cap);
    if (n > 0) {
        std::memcpy(dst, str.data(), n);
    }
}

std::vector<std::string> ParseCsv(const std::string& csv) {
    std::vector<std::string> result;
    std::string current;
    for (char ch : csv) {
        if (ch == ',') {
            size_t start = 0;
            size_t end = current.size();
            while (start < end && (current[start] == ' ' || current[start] == '\t'))
                ++start;
            while (end > start && (current[end - 1] == ' ' || current[end - 1] == '\t'))
                --end;
            if (end > start) {
                result.push_back(current.substr(start, end - start));
            }
            current.clear();
        } else {
            current.push_back(ch);
        }
    }

    size_t start = 0;
    size_t end = current.size();
    while (start < end && (current[start] == ' ' || current[start] == '\t'))
        ++start;
    while (end > start && (current[end - 1] == ' ' || current[end - 1] == '\t'))
        --end;
    if (end > start) {
        result.push_back(current.substr(start, end - start));
    }
    return result;
}

// MaskEmailForLog (#820 PII redaction) now lives in the standalone pure header
// "EmailMaskForLog.h" (smatchet::logging::pure) so the doctest rig can cover it
// without this Ui TU's ImGui / cpr / AppController dependency chain. The call
// site below uses the namespaced name.

// Keyboard focus for the frame the Preferences window opens: the first blank credential field
// while the tracker still needs setting up, otherwise the settings search box. File-local
// rather than session state because every reader and writer is in this TU and the request
// means nothing outside one open of the window. UI-thread-only.
struct PrefsOpenFocus {
    // An explicit open was asked for and the open edge has not consumed it yet. Without it, a
    // window merely restored at startup would take the keyboard away from the grid.
    bool intent = false;
    // Open edge reached; the target is picked on the first frame no popup owns the keyboard.
    bool awaitingTarget = false;
    // The pick had to wait for a popup to close. The user may have moved on in the meantime, so
    // the keyboard is then only taken while this window still holds the focus.
    bool waitedForPopup = false;
    // This frame: the settings search box takes the keyboard.
    bool searchBox = false;
    // This frame: the credential field editing this buffer takes the keyboard.
    const char* credentialBuf = nullptr;
};
PrefsOpenFocus s_prefsOpenFocus;

// The `preferences.search.focus` request (Ui/SmatchetPrefsSearchFocus.h): the ImGui frame it was made on,
// or -1 for none. It waits while a popup holds the keyboard and expires after kPrefsSearchFocusFrames, so a
// window that never came up does not take the caret later.
int s_prefsSearchFocusRequestFrame = -1;
constexpr int kPrefsSearchFocusFrames = 30;

// The same request for the shortcut page's filter box (OpenShortcutEditor), with the same expiry.
int s_shortcutFilterFocusRequestFrame = -1;
bool s_shortcutFilterWantsCaret = false;

// The search box's id as of its last draw. Lets the next frame tell, before the box draws, whether an Esc
// was aimed at it: ImGui's nav cancel has usually taken the caret out by then.
ImGuiID s_prefsSearchInputId = 0;

#if defined(SMATCHET_BUILD_UI_TESTS)
int s_prefsFirstMatchFocusCount = 0;
#endif

// PreferencesFilter::RequestFocusOnFirstMatch hook: the keyboard goes to the next item, the matched
// setting's widget. Called from inside ShowSetting, in the window that draws that setting. ImGui's own
// tabbing request only activates an item that takes text; a checkbox, button or combo is focused, not
// pressed, so Enter in the search never changes a setting.
void FocusNextPrefsItem() {
#if defined(SMATCHET_BUILD_UI_TESTS)
    ++s_prefsFirstMatchFocusCount;
#endif
    ::ImGui::SetKeyboardFocusHere();
}

} // namespace

namespace smatchet {
namespace ui {
void RequestPrefsSearchFocus() { s_prefsSearchFocusRequestFrame = ::ImGui::GetFrameCount(); }
void OpenShortcutEditor(UiDrawSession& d) {
    d.showPreferences = true;
    d.requestPreferencesFocus = true;
    d.preferencesCategory = PreferencesCategory::Shortcuts;
    // A settings search hides the page's filter box and narrows its table. F1 can come from inside that box.
    SmatchetInput::ClearSearch(s_prefsSearchInputId, d.prefsSearch);
    s_shortcutFilterFocusRequestFrame = ::ImGui::GetFrameCount();
    // Not in the mobile shell: focusing a text field there raises the on-screen keyboard.
    s_shortcutFilterWantsCaret = d.effectiveUiMode != EffectiveUiMode::Mobile;
}
bool ShortcutFilterFocusPending() {
    if (s_shortcutFilterFocusRequestFrame >= 0 &&
        ::ImGui::GetFrameCount() - s_shortcutFilterFocusRequestFrame > kPrefsSearchFocusFrames) {
        s_shortcutFilterFocusRequestFrame = -1; // the box never drew for it
    }
    return s_shortcutFilterFocusRequestFrame >= 0;
}
bool TakeShortcutFilterFocusRequest() {
    if (!ShortcutFilterFocusPending() || ::ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopup)) {
        return false;
    }
    s_shortcutFilterFocusRequestFrame = -1;
    return s_shortcutFilterWantsCaret;
}
#if defined(SMATCHET_BUILD_UI_TESTS)
int PrefsSearchFirstMatchFocusCountForTest() { return s_prefsFirstMatchFocusCount; }
#endif
} // namespace ui
} // namespace smatchet

void SmatchetUI::resetPreferencesWindowState(UiDrawSession& d) {
    d.preferencesBuffersLoaded = false;
    s_prefsOpenFocus = PrefsOpenFocus{};
    // A query is about one visit: the next open starts on the full settings, not a stale filtered pane.
    d.prefsSearch.clear();
    s_prefsSearchFocusRequestFrame = -1;
    s_shortcutFilterFocusRequestFrame = -1;
    d.mcpPrefsSavedHintUntil = {};
    // Tracker "Test connection" verdict is close-scoped: reopening must not show a stale
    // "Connected" for credentials edited since. The generation bump makes any still-running
    // probe's completion a no-op (same staleness contract as the Assistant probe's cancel).
    d.trackerPrefsTestInFlight = false;
    d.trackerPrefsTestResult.clear();
    d.trackerPrefsTestResultKind = 0;
    // Same staleness contract for the verified-credential pin: a verdict that is no longer
    // on screen must not keep unlocking first-run read-only on a later Save & Sync.
    d.trackerPrefsTestVerifiedFingerprint.clear();
    d.trackerPrefsTestProbedFingerprint.clear();
    d.trackerPrefsConnectAfterProbe = false;
    d.trackerPrefsConnectSavePending = false;
    ++d.trackerPrefsTestGen;
    // Pillar 2 (#892): drop the Tracker-tab open-edge latch so reopening the window re-snapshots
    // the cached-project list once (instead of re-reading disk every frame the tab is visible).
    d.prefsTrackerTabWasOpen = false;
    // Pillar 2 (#2044): drop the General→Storage disk snapshot so reopening the window
    // re-resolves the marker file once (instead of stat+parse on every frame it is visible).
    d.storageSnapshotValid = false;
    d.preferencesRevealJiraHost.clear();
    preferencesState_.templateFlags = SmatchetPreferencesUiTemplateFlags{};
#if defined(SMATCHET_WITH_AI)
    // Cancel any in-flight Assistant Preferences probe so its posted callback
    // short-circuits before touching the buffers / cfg. The worker thread
    // itself finishes naturally via `AiClientConfig.TotalTimeoutMs`.
    if (d.assistantPrefsTestCancel) {
        d.assistantPrefsTestCancel->store(true);
    }
    d.assistantPrefsTestInFlight = false;
    d.assistantPrefsTestResult.clear();
    d.assistantPrefsTestResultType = 0;
    // Reopening the window is a Discard-on-close: revert BOTH the working copy
    // (workingSeeded=false re-seeds it from cfg) AND the InputText buffers
    // (forceReseed=true — #1706: clearing only workingSeeded left the
    // function-static s_bufs buffers seeded, so the fields kept displaying the
    // discarded edit text). See ResetAssistantPrefsSeedLatchesOnClose (tested in
    // tests/Core/PreferencesAssistantWorkingCopy.test.cpp).
    SmatchetPreferencesUiDetail::ResetAssistantPrefsSeedLatchesOnClose(d.assistantPrefsWorkingSeeded,
                                                                       d.assistantPrefsForceBufferReseed);
#endif
}

bool SmatchetUI::beginPreferencesWindow(UiDrawSession& d) {
    const bool wantFocus = d.requestPreferencesFocus;
    // wantFocus OR layoutForceDefaultsFrames forces SetNextWindowFocus before Begin, which raises
    // the window when it is FLOATING. Post-Begin SetWindowFocus is belt-and-braces for that case.
    // A DOCKED tab needs selectDockedTab as well — SetNextWindowFocus does not touch the tab bar.
    prepareTopLevelWindow(d, "preferences", 560.0f, 480.0f, wantFocus || d.layoutForceDefaultsFrames > 0);
    bool focusResolved = true;
    if (wantFocus) {
        focusResolved = selectDockedTab("Preferences");
    }
    // On the first-ever open the ImGuiWindow does not exist until the Begin below runs, so
    // selectDockedTab is a no-op and clearing the latch here would drop the request — the
    // window would come up behind its User Info sibling and stay there. Hold it for a bounded
    // few frames instead; every clear site below defers to this one decision.
    const bool keepFocusArmed =
        wantFocus &&
        smatchet::ui::FocusRequestStaysArmed(focusResolved, d.requestPreferencesFocusRetries, kFocusRequestRetryFrames);
    // After selectDockedTab, never before: an expanded Preferences is deliberately undocked,
    // so selectDockedTab early-returns on it, and BeginWindow's SetNextWindowDockID(0, Always)
    // must be the LAST next-window write before Begin or prepareTopLevelWindow's slot wins.
    SmatchetWindowExpand::BeginWindow(d, "Preferences");
    if (!ImGui::Begin("Preferences", &d.showPreferences)) {
        if (wantFocus && !keepFocusArmed) {
            d.requestPreferencesFocus = false;
        }
        ImGui::End();
        return false;
    }
    SmatchetWindowExpand::DrawToggle(d);
    repairTopLevelWindow(d, "preferences", 420.0f, 360.0f);
    if (wantFocus) {
        ImGui::SetWindowFocus();
        if (!keepFocusArmed) {
            d.requestPreferencesFocus = false;
        }
        LOG_DEBUG("Preferences window: focused via menu request");
    }
    return true;
}

void SmatchetUI::loadPreferencesBuffers(UiDrawSession& d) {
    if (d.preferencesBuffersLoaded) {
        return;
    }
    // Prefs Domain/Email/Token always edit instance 0, not the live extra overlay.
    const std::string firstDomain = d.cfg.JiraBackends.empty() ? d.cfg.Domain : d.cfg.JiraBackends[0].Domain;
    const std::string firstEmail = d.cfg.JiraBackends.empty() ? d.cfg.Email : d.cfg.JiraBackends[0].Email;
    const std::string firstToken = d.cfg.JiraBackends.empty() ? d.cfg.ApiToken : d.cfg.JiraBackends[0].ApiToken;
    d.prefsReadOnlyToggled = false;
    CopyStringToBuffer(d.domainBuf, firstDomain);
    CopyStringToBuffer(d.emailBuf, firstEmail);
    CopyStringToBuffer(d.tokenBuf, firstToken);
    d.extraJiraRows.clear();
    for (std::size_t i = 1; i < d.cfg.JiraBackends.size(); ++i) {
        UiDrawSession::JiraBackendEditRow row;
        CopyStringToBuffer(row.domain, d.cfg.JiraBackends[i].Domain);
        CopyStringToBuffer(row.email, d.cfg.JiraBackends[i].Email);
        CopyStringToBuffer(row.token, d.cfg.JiraBackends[i].ApiToken);
        row.originalDomain = d.cfg.JiraBackends[i].Domain;
        d.extraJiraRows.push_back(row);
    }
    d.extraJiraAddDomainBuf[0] = '\0';
    // No projectKeyBuf / planeProjectBuf — see SmatchetUiSession.h.
    CopyStringToBuffer(d.trackerTypeBuf, d.cfg.TrackerType);
    CopyStringToBuffer(d.planeUrlBuf, d.cfg.PlaneUrl);
    CopyStringToBuffer(d.planeWorkspaceBuf, d.cfg.PlaneWorkspaceSlug);
    CopyStringToBuffer(d.planeApiKeyBuf, d.cfg.PlaneApiKey);
    CopyStringToBuffer(d.githubBaseUrlBuf,
                       d.cfg.GitHubBaseUrl.empty() ? std::string("https://api.github.com") : d.cfg.GitHubBaseUrl);
    CopyStringToBuffer(d.githubPatBuf, d.cfg.GitHubPat);
    CopyStringToBuffer(d.githubOwnerBuf, d.cfg.GitHubOwner);
    CopyStringToBuffer(d.githubRepoBuf, d.cfg.GitHubRepo);
    d.githubProjectNumber = d.cfg.GitHubProjectNumber;
    CopyStringToBuffer(d.linearApiKeyBuf, d.cfg.LinearApiKey);
    CopyStringToBuffer(d.linearBaseUrlBuf, d.cfg.LinearBaseUrl.empty() ? std::string("https://api.linear.app/graphql")
                                                                       : d.cfg.LinearBaseUrl);
    CopyStringToBuffer(d.linearTeamKeyBuf, d.cfg.LinearTeamKey);
    CopyStringToBuffer(d.linearTeamIdBuf, d.cfg.LinearTeamId);
    CopyStringToBuffer(d.linearWorkspaceUrlBuf, d.cfg.LinearWorkspaceUrl);
    d.newIssueInheritFieldsBuf = JoinCsv(d.cfg.NewIssueInheritFieldIds);
    d.newIssueInheritFieldsPlaneBuf = JoinCsv(d.cfg.NewIssueInheritFieldIdsPlane);
    d.newIssueInheritFieldsGitHubBuf = JoinCsv(d.cfg.NewIssueInheritFieldIdsGitHub);
    d.newIssueInheritFieldsLinearBuf = JoinCsv(d.cfg.NewIssueInheritFieldIdsLinear);
    d.gitCommitReposBuf = d.cfg.GitCommitRepos;
    d.productionGroupKeywordBuf = d.cfg.ProductionGroupKeyword;
    d.userActivityDayWindow = d.cfg.UserActivityDayWindow;
    d.maxUserChanges = d.cfg.MaxUserChanges;
    d.vcsFeedLayoutIndex = (d.cfg.VcsFeedLayout == "separate") ? 1 : 0;
#if defined(SMATCHET_WITH_MCP)
    d.mcpEnabled = d.cfg.McpEnabled;
    d.mcpPort = d.cfg.McpPort;
    d.mcpAllowRemote = d.cfg.McpAllowRemote;
    d.mcpAllowLuaExecution = d.cfg.McpAllowLuaExecution;
    CopyStringToBuffer(d.mcpAuthTokenBuf, d.cfg.McpAuthToken);
#endif
    d.preferencesBuffersLoaded = true;
    d.trackerConnectionTouched = false;
    d.trackerConnectionLoaded = TrackerConnectionBuffers(d);
    d.trackerConnectionLastFrame = d.trackerConnectionLoaded;
}

namespace {

// Backend index (0=Jira, 1=Plane, 2=GitHub, 3=Linear) from the persisted type buffer.
// Defensive case-insensitive match — smatchet_config.json could be hand-edited with
// lowercase "plane"/"github"/"linear" values; the combo writer always emits canonical
// PascalCase, but the load path doesn't canonicalize. Hoisted out of
// DrawTrackerBackendSelection so the Recent-projects section resolves the backend even
// while the Backend & credentials section is collapsed (its body — and the combo's
// return value — doesn't run then).
int TrackerBackendIndexFromBuf(const UiDrawSession& d) {
    // Delegates to the shared rule so this can no longer drift from the factory:
    // the local copy listed two spellings per backend ("GitHub" || "github"), so
    // "Github" fell through to the Jira default and drew the WRONG backend's
    // credential rows while the factory built a GitHubClient from the same value.
    return smatchet::tracker::BackendIndexFromType(std::string(d.trackerTypeBuf));
}

const char* FirstBlankOf(std::initializer_list<const char*> bufs) {
    for (const char* buf : bufs) {
        if (buf[0] == '\0') {
            return buf;
        }
    }
    return nullptr;
}

// First still-blank credential buffer of the selected backend, in draw order, or nullptr when
// every field a connection needs is filled. Optional rows (Linear team id, the base URLs that
// load with a default, the inherit lists) are never a target.
const char* FirstBlankCredentialBuf(const UiDrawSession& d) {
    const int backend = TrackerBackendIndexFromBuf(d);
    if (backend == smatchet::tracker::kBackendPlane) {
        return FirstBlankOf({d.planeUrlBuf, d.planeWorkspaceBuf, d.planeApiKeyBuf});
    }
    if (backend == smatchet::tracker::kBackendGitHub) {
        return FirstBlankOf({d.githubPatBuf, d.githubOwnerBuf, d.githubRepoBuf});
    }
    if (backend == smatchet::tracker::kBackendLinear) {
        return FirstBlankOf({d.linearApiKeyBuf, d.linearTeamKeyBuf});
    }
    return FirstBlankOf({d.domainBuf, d.emailBuf, d.tokenBuf});
}

// Records that this open of the window was asked for: by the user (the menus, the default Ctrl+,
// binding, the toolbar and the "open Preferences" links all arm requestPreferencesFocus) or by the
// first-run lock that forces the window open. A plain view.toggle.preferences run (the palette row,
// a scripted toggle) deliberately does not raise that request, so it leaves the keyboard alone the
// same way a window restored at startup does. Called before beginPreferencesWindow, which may
// clear the focus request on a frame the window is not drawn yet; the intent outlives that until
// the open edge consumes it.
void NotePrefsOpenIntent(const UiDrawSession& d, bool embedded) {
    // Not in the mobile shell: focusing a text field there raises the on-screen keyboard.
    if (!embedded &&
        (d.requestPreferencesFocus || TrackerSetupPure::FirstRunMenuLocked(d.cfg, d.trackerSetupSkipped))) {
        s_prefsOpenFocus.intent = true;
    }
}

// Runs once per drawn frame, right after the buffers load. `openEdge` is the frame they were
// (re)loaded, i.e. the first drawn frame of this open.
void UpdatePrefsOpenFocus(const UiDrawSession& d, bool openEdge) {
    if (openEdge && s_prefsOpenFocus.intent) {
        s_prefsOpenFocus.intent = false;
        s_prefsOpenFocus.awaitingTarget = true;
    }
    if (!s_prefsOpenFocus.awaitingTarget) {
        return;
    }
    // A popup (the update-available modal, a menu that is still closing) owns the keyboard.
    // Taking it now would type into a field the user cannot see behind it.
    if (ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopup)) {
        s_prefsOpenFocus.waitedForPopup = true;
        return;
    }
    s_prefsOpenFocus.awaitingTarget = false;
    const bool waited = s_prefsOpenFocus.waitedForPopup;
    s_prefsOpenFocus.waitedForPopup = false;
    if (waited && !ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows)) {
        return; // the popup handed the focus to another window: this open no longer wants the keyboard
    }
    // The credential rows only draw on the Tracker page, with no search query narrowing the pane
    // and the section expanded. Anywhere else, or once nothing is blank, the search box is the
    // useful place to start typing.
    const bool credentialRowsDrawn = d.preferencesCategory == PreferencesCategory::Tracker && d.prefsSearch.empty() &&
                                     d.prefsCollapsedSections.count("tracker.backend") == 0;
    s_prefsOpenFocus.credentialBuf =
        credentialRowsDrawn && TrackerSetupPure::NeedsSetup(d.cfg) ? FirstBlankCredentialBuf(d) : nullptr;
    s_prefsOpenFocus.searchBox = s_prefsOpenFocus.credentialBuf == nullptr;
}

// Labels above their fields (PhoneFieldLabel). Off outside the two phone pages.
bool s_phoneFieldLayout = false;
// The first-run page shows only what a connection needs; the optional rows stay in Settings.
bool s_firstRunCompact = false;

// Gives the keyboard to the widget submitted next when it edits this open's focus target.
void FocusNextItemIfOpenTarget(const char* buf) {
    if (s_prefsOpenFocus.credentialBuf == buf) {
        ImGui::SetKeyboardFocusHere();
        s_prefsOpenFocus.credentialBuf = nullptr;
    }
}

// One credential text row (the shared text field, Ui/SmatchetInput.h). Takes the keyboard when it is
// this open's focus target, and returns true on the frame it was committed with a bare Enter (the
// Tracker page runs Test connection). A click selects the value, so a pasted domain or URL replaces
// it, and edge whitespace is dropped as the edit ends, before Test connection reads the buffer.
// `hint` is an example value shown in the empty field: data, so it is not translated.
bool CredentialInputText(const char* label, char* buf, std::size_t bufSize, ImGuiInputTextFlags flags = 0,
                         const char* hint = nullptr) {
    const std::string fieldLabel = SmatchetPreferencesUiDetail::PhoneFieldLabel(label, 0.0f);
    label = fieldLabel.c_str();
    FocusNextItemIfOpenTarget(buf);
    SmatchetInput::TextOptions opts;
    opts.hint = hint;
    opts.selectAllOnFocus = true;
    opts.trimOnCommit = true;
    opts.flags = flags;
    return SmatchetInput::TextBuf(label, buf, bufSize, opts).enterCommitted;
}

// What the last pasted site URL was turned into, for the dim "Using ..." line under that field.
struct SiteRewriteNote {
    const char* Buf = nullptr;
    std::string Text;
};
SiteRewriteNote g_siteRewriteNote;

// Copies `value` into `buf` when `buf` is empty and the value fits: a URL that carries an owner, a repo or a
// workspace fills the field for it, never overwrites one the user has already set.
void FillIfEmpty(char* buf, std::size_t bufSize, const std::string& value) {
    if (buf[0] == '\0' && !value.empty() && value.size() < bufSize) {
        std::memcpy(buf, value.c_str(), value.size() + 1);
    }
}

// A tracker site field (#80): takes a pasted browser URL and rewrites it to the plain form once the caret leaves,
// saying what it is now using; text that cannot be a site gets the reason under it. `outRewrite` reports what a
// rewrite found (owner, repo, workspace) so the caller can fill its neighbours. `hint` is the example value shown
// in the empty field.
bool SiteInputText(const char* label, char* buf, std::size_t bufSize, TrackerInputNormalise::SiteField kind,
                   const char* hint, TrackerInputNormalise::SiteUrlParse* outRewrite = nullptr) {
    const bool enterPressed = CredentialInputText(label, buf, bufSize, ImGuiInputTextFlags_CharsNoBlank, hint);
    // The error or "Using ..." line drawn below must not become the last item: the caller's SetItemTooltip
    // right after this call means the field.
    const ImGuiLastItemData field = GImGui->LastItemData;
    const bool leftAfterEdit = ImGui::IsItemDeactivatedAfterEdit();
    const bool active = ImGui::IsItemActive();
    const TrackerInputNormalise::SiteUrlParse parse = TrackerInputNormalise::NormaliseSiteField(buf, kind);
    if (leftAfterEdit && parse.Ok && parse.Rewritten && parse.Value.size() < bufSize) {
        std::memcpy(buf, parse.Value.c_str(), parse.Value.size() + 1);
        g_siteRewriteNote.Buf = buf;
        g_siteRewriteNote.Text = parse.Value;
        if (outRewrite != nullptr) {
            *outRewrite = parse;
        }
    }
    if (active && g_siteRewriteNote.Buf == buf) {
        g_siteRewriteNote = SiteRewriteNote();
    }
    if (!parse.Ok && buf[0] != '\0') {
        smatchet::ui::DrawInlineParseError(parse.Message);
    } else if (g_siteRewriteNote.Buf == buf && !g_siteRewriteNote.Text.empty() && g_siteRewriteNote.Text == buf) {
        ImGui::TextDisabled(
            "%s", SmatchetLocalization::Format("prefs.site.using", "Using %s", g_siteRewriteNote.Text.c_str()));
    }
    GImGui->LastItemData = field;
    return enterPressed;
}

// The masked variant of CredentialInputText.
bool CredentialSecretInput(const char* label, char* buf, std::size_t bufSize) {
    const std::string fieldLabel =
        SmatchetPreferencesUiDetail::PhoneFieldLabel(label, SmatchetPreferencesUiDetail::SecretFieldTrailingWidth());
    label = fieldLabel.c_str();
    FocusNextItemIfOpenTarget(buf);
    bool enterPressed = false;
    SmatchetSecretInputText(label, buf, bufSize, nullptr, &enterPressed);
    return enterPressed;
}

// Backend-selection section of the Tracker tab: read-only toggle + the Jira/Plane/GitHub/Linear combo.
// Returns the selected backend index (0=Jira, 1=Plane, 2=GitHub, 3=Linear). Extracted from
// drawPreferencesTrackerTab during the over-100-line decomposition; behaviour-identical.
int DrawTrackerBackendSelection(UiDrawSession& d) {
    // Heading + rules are section chrome — no descriptor rows of their own.
    if (!d.prefsFilter.Active()) {
        ImGui::TextUnformatted("Backend Selection");
        ImGui::Separator();
        ImGui::Spacing();
    }

    if (d.prefsFilter.ShowSetting("tracker.backend.read_only")) {
        if (ImGui::Checkbox("Read-only mode", &d.cfg.ReadOnlyMode)) {
            MarkPrefsDirty(d);
            d.prefsReadOnlyToggled = true;
        }
        ImGui::SetItemTooltip("Disables all tracker-changing actions. Saves as soon as you change it.");
        ImGui::SameLine();
        SmatchetHelpMarker::Render("prefs.tracker.read_only.help",
                                   "Disables tracker-changing actions such as field edits, issue creation, "
                                   "comments, worklogs, and offline write replay. Enabled by default on first "
                                   "launch before setup.");
        // The section's hint says Save & Sync applies it, which is not true of this one row (#2849). Nothing is
        // saved over a config file that could not be read (#2646).
        if (d.prefsReadOnlyToggled && !d.cfg.FromUnreadableFile) {
            ImGui::SameLine();
            ImGui::TextDisabled("%s", SmatchetLocalization::T("prefs.tracker.read_only.autosaved",
                                                              "Saved automatically, no Save & Sync needed."));
        }
        ImGui::Spacing();
    }

    const char* items[] = {"Jira", "Plane", "GitHub", "Linear"};
    // The index is computed unconditionally: every credential row below keys off it,
    // so it must survive the backend picker being filtered out.
    int currentItem = TrackerBackendIndexFromBuf(d);
    if (!d.prefsFilter.ShowSetting("tracker.backend.type")) {
        return currentItem;
    }
    if (d.effectiveUiMode == EffectiveUiMode::Mobile) {
        // P1.5 touch-first backend picker: when the mobile shell renders this Preferences page
        // (effectiveUiMode == Mobile — phone, or a narrow desktop window pinned/auto-resolved to
        // Mobile), replace the desktop combo's small popup hit-targets with full-width selectable
        // rows (the drawer page-list touch idiom). Writes the same d.trackerTypeBuf the combo does,
        // so DrawTrackerBackendConfig below and the multi-backend ITrackerBackend layer
        // (Jira/Plane/GitHub/Linear) are inherited unchanged — this is a widget swap, not new
        // backend code. The density-scaled mobile style already enlarges each Selectable to a
        // touch-comfortable target, so no explicit row height is needed.
        ImGui::TextUnformatted("Tracker Backend");
        for (int i = 0; i < IM_ARRAYSIZE(items); ++i) {
            const bool selected = (i == currentItem);
            if (ImGui::Selectable(items[i], selected) && i != currentItem) {
                currentItem = i;
                CopyStringToBuffer(d.trackerTypeBuf, items[i]);
            }
        }
    } else if (ImGui::Combo("Tracker Backend", &currentItem, items, IM_ARRAYSIZE(items))) {
        CopyStringToBuffer(d.trackerTypeBuf, items[currentItem]);
    }
    if (!d.prefsFilter.Active()) {
        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();
    }
    return currentItem;
}

// The site a Jira domain field names, read like the first site's: a pasted board URL gives its host. Text that is no
// site gives "": stored as typed, "a.atlassian.net@other.example" would send the first site's token to the other
// host.
std::string JiraSiteFromField(const char* text) {
    TrackerInputNormalise::SiteUrlParse site =
        TrackerInputNormalise::NormaliseSiteField(text, TrackerInputNormalise::SiteField::JiraDomain);
    return site.Ok ? std::move(site.Value) : std::string();
}

// True when an extra site's Domain field holds text that JiraSiteFromField refuses.
bool JiraSiteRefused(const UiDrawSession::JiraBackendEditRow& row) {
    return row.domain[0] != '\0' && JiraSiteFromField(row.domain).empty();
}

void DrawTrackerJiraExtraBackends(UiDrawSession& d) {
    if (d.prefsFilter.ShowSetting("tracker.backend.jira_extra_sites")) {
        ImGui::Spacing();
        ImGui::TextUnformatted(SmatchetLocalization::T("prefs.tracker.jira_extras.heading", "Additional Jira sites"));
        ImGui::SameLine();
        SmatchetHelpMarker::Render("prefs.tracker.jira_extras.help",
                                   "Empty email or token inherit from the first Jira site.");
        for (std::size_t i = 0; i < d.extraJiraRows.size(); ++i) {
            UiDrawSession::JiraBackendEditRow& row = d.extraJiraRows[i];
            ImGui::PushID(static_cast<int>(i));
            if (ConsumePreferencesRevealRow(d, row.domain)) {
                ImGui::SetScrollHereY(0.25f);
            }
            SiteInputText("Domain", row.domain, sizeof(row.domain), TrackerInputNormalise::SiteField::JiraDomain,
                          "other.atlassian.net");
            SmatchetInput::TextBuf("Email", row.email, sizeof(row.email),
                                   SmatchetInput::ReplaceValueOptions(SmatchetLocalization::T(
                                       "prefs.tracker.jira_extras.email_hint", "optional — defaults to first site")));
            SmatchetSecretInputText("API Token", row.token, sizeof(row.token));
            ImGui::SetItemTooltip("%s", SmatchetLocalization::T("prefs.tracker.jira_extras.token_hint",
                                                                "optional — defaults to first site"));
            if (ImGui::SmallButton(SmatchetLocalization::T("prefs.tracker.jira_extras.remove", "Remove"))) {
                d.extraJiraRows.erase(d.extraJiraRows.begin() + static_cast<std::ptrdiff_t>(i));
                ImGui::PopID();
                break;
            }
            ImGui::PopID();
        }
    }
    if (d.prefsFilter.ShowSetting("tracker.backend.jira_add_domain")) {
        // Enter adds the site like the button does, and the caret stays for the next one.
        SmatchetInput::TextOptions addOpts;
        addOpts.hint = "other.atlassian.net";
        addOpts.selectAllOnFocus = true;
        addOpts.trimOnCommit = true;
        addOpts.refocusAfterEnter = true;
        addOpts.flags = ImGuiInputTextFlags_CharsNoBlank;
        SmatchetPreferencesUiDetail::NextFieldBesideButton(
            SmatchetLocalization::T("prefs.tracker.jira_extras.add", "Add Jira site"), 0.0f);
        const bool enterAdds =
            SmatchetInput::TextBuf("##JiraAddDomain", d.extraJiraAddDomainBuf, sizeof(d.extraJiraAddDomainBuf), addOpts)
                .enterCommitted;
        ImGui::SameLine();
        if (ImGui::Button(SmatchetLocalization::T("prefs.tracker.jira_extras.add", "Add Jira site")) || enterAdds) {
            const std::string typed = JiraSiteFromField(d.extraJiraAddDomainBuf);
            bool dup = smatchet::jira_backends::NormalizeJiraHost(typed).empty() ||
                       smatchet::jira_backends::HostsMatch(typed, d.domainBuf);
            for (std::size_t i = 0; !dup && i < d.extraJiraRows.size(); ++i) {
                if (smatchet::jira_backends::HostsMatch(typed, d.extraJiraRows[i].domain)) {
                    dup = true;
                }
            }
            if (!dup) {
                UiDrawSession::JiraBackendEditRow row;
                CopyStringToBuffer(row.domain, typed);
                d.extraJiraRows.push_back(row);
                d.extraJiraAddDomainBuf[0] = '\0';
            }
        }
        // The reason a text is no site, while it is in the field.
        const TrackerInputNormalise::SiteUrlParse addSite = TrackerInputNormalise::NormaliseSiteField(
            d.extraJiraAddDomainBuf, TrackerInputNormalise::SiteField::JiraDomain);
        if (!addSite.Ok && d.extraJiraAddDomainBuf[0] != '\0') {
            smatchet::ui::DrawInlineParseError(addSite.Message);
        }
    }
}

// One function per backend below. Every row is a ConditionalDraw descriptor: only the selected
// backend's block draws, so the drift guard tolerates the other three never being observed. The
// `chrome` flag suppresses headings/spacers while a search query is active — chrome has no
// descriptor row of its own and would otherwise survive a filter that matched nothing here.
// Each returns true on the frame one of its connection fields was committed with Enter.
bool DrawTrackerJiraConfig(UiDrawSession& d, bool chrome) {
    bool enterPressed = false;
    if (chrome) {
        ImGui::TextUnformatted("Jira Configuration (Atlassian Cloud)");
    }
    if (d.prefsFilter.ShowSetting("tracker.backend.jira_domain")) {
        enterPressed = SiteInputText("Domain", d.domainBuf, sizeof(d.domainBuf),
                                     TrackerInputNormalise::SiteField::JiraDomain, "companyname.atlassian.net") ||
                       enterPressed;
        if (ConsumePreferencesRevealRow(d, d.domainBuf)) {
            ImGui::SetScrollHereY(0.25f);
        }
    }
    if (d.prefsFilter.ShowSetting("tracker.backend.jira_email")) {
        enterPressed =
            CredentialInputText("Email", d.emailBuf, sizeof(d.emailBuf), 0, "name@company.com") || enterPressed;
    }
    if (d.prefsFilter.ShowSetting("tracker.backend.jira_api_token")) {
        enterPressed = CredentialSecretInput("API Token", d.tokenBuf, sizeof(d.tokenBuf)) || enterPressed;
    }
    if (!s_firstRunCompact) {
        DrawTrackerJiraExtraBackends(d);
    }
    // A reveal request no row took (the site is not configured, or its rows are filtered out) ends here.
    d.preferencesRevealJiraHost.clear();
    // No "Project Key" preference row. Project is per-operation — picked
    // via the new-issue draft picker, derived from the active view's JQL, or supplied
    // on ticket.create. The "Recently used projects" section below surfaces cached
    // projects for visibility / Forget.
    if (!s_firstRunCompact && d.prefsFilter.ShowSetting("tracker.backend.jira_inherit")) {
        ImGui::Spacing();
        SmatchetInput::Text(
            SmatchetPreferencesUiDetail::PhoneFieldLabel("New issue: inherit fields from last row (Jira)").c_str(),
            d.newIssueInheritFieldsBuf);
        ImGui::SetItemTooltip("Comma-separated Jira field ids.");
        ImGui::SameLine();
        SmatchetHelpMarker::Render("prefs.tracker.inherit_jira.help",
                                   "Comma-separated Jira field ids copied from the last grid row when you "
                                   "click + New issue (e.g. description, priority, assignee, labels, "
                                   "components).");
    }
    return enterPressed;
}

bool DrawTrackerPlaneConfig(UiDrawSession& d, bool chrome) {
    bool enterPressed = false;
    if (chrome) {
        ImGui::TextUnformatted("Plane Configuration (plane.so)");
    }
    if (d.prefsFilter.ShowSetting("tracker.backend.plane_url")) {
        TrackerInputNormalise::SiteUrlParse found;
        enterPressed = SiteInputText("URL", d.planeUrlBuf, sizeof(d.planeUrlBuf),
                                     TrackerInputNormalise::SiteField::PlaneUrl, "https://api.plane.so", &found) ||
                       enterPressed;
        FillIfEmpty(d.planeWorkspaceBuf, sizeof(d.planeWorkspaceBuf), found.WorkspaceSlug);
    }
    if (d.prefsFilter.ShowSetting("tracker.backend.plane_workspace")) {
        enterPressed = CredentialInputText("Workspace Slug", d.planeWorkspaceBuf, sizeof(d.planeWorkspaceBuf),
                                           ImGuiInputTextFlags_CharsNoBlank) ||
                       enterPressed;
    }
    // No "Project ID (UUID)" preference row. See Jira note above.
    if (d.prefsFilter.ShowSetting("tracker.backend.plane_api_key")) {
        enterPressed = CredentialSecretInput("API Key", d.planeApiKeyBuf, sizeof(d.planeApiKeyBuf)) || enterPressed;
    }
    if (!s_firstRunCompact && d.prefsFilter.ShowSetting("tracker.backend.plane_inherit")) {
        ImGui::Spacing();
        SmatchetInput::Text(
            SmatchetPreferencesUiDetail::PhoneFieldLabel("New issue: inherit fields from last row (Plane)").c_str(),
            d.newIssueInheritFieldsPlaneBuf);
        ImGui::SetItemTooltip("Comma-separated Plane field ids.");
        ImGui::SameLine();
        SmatchetHelpMarker::Render("prefs.tracker.inherit_plane.help",
                                   "Comma-separated Plane field ids copied from the last grid row when you "
                                   "click + New issue (e.g. description, priority, assignee, labels).");
    }
    return enterPressed;
}

// GitHub-as-tracker — docs/plans/shipped/github-tracker-backend.md.
bool DrawTrackerGitHubConfig(UiDrawSession& d, bool chrome) {
    bool enterPressed = false;
    if (chrome) {
        ImGui::TextUnformatted("GitHub Configuration (github.com or Enterprise)");
    }
    if (d.prefsFilter.ShowSetting("tracker.backend.gh_base_url")) {
        TrackerInputNormalise::SiteUrlParse found;
        enterPressed =
            SiteInputText("Base URL", d.githubBaseUrlBuf, sizeof(d.githubBaseUrlBuf),
                          TrackerInputNormalise::SiteField::GitHubBaseUrl, "https://api.github.com", &found) ||
            enterPressed;
        FillIfEmpty(d.githubOwnerBuf, sizeof(d.githubOwnerBuf), found.Owner);
        FillIfEmpty(d.githubRepoBuf, sizeof(d.githubRepoBuf), found.Repo);
        ImGui::SetItemTooltip("e.g. https://api.github.com or https://github.your-corp.com/api/v3");
    }
    if (d.prefsFilter.ShowSetting("tracker.backend.gh_pat")) {
        enterPressed =
            CredentialSecretInput("Personal Access Token", d.githubPatBuf, sizeof(d.githubPatBuf)) || enterPressed;
        ImGui::SetItemTooltip("Fine-grained PAT with repo + issues + projects (read/write) scope.");
    }
    if (d.prefsFilter.ShowSetting("tracker.backend.gh_owner")) {
        TrackerInputNormalise::SiteUrlParse found;
        enterPressed = SiteInputText("Owner", d.githubOwnerBuf, sizeof(d.githubOwnerBuf),
                                     TrackerInputNormalise::SiteField::GitHubOwner, nullptr, &found) ||
                       enterPressed;
        FillIfEmpty(d.githubRepoBuf, sizeof(d.githubRepoBuf), found.Repo);
        ImGui::SetItemTooltip("GitHub user or organization, e.g. \"alexandrosk0\".");
    }
    if (d.prefsFilter.ShowSetting("tracker.backend.gh_repo")) {
        enterPressed =
            CredentialInputText("Repo", d.githubRepoBuf, sizeof(d.githubRepoBuf), ImGuiInputTextFlags_CharsNoBlank) ||
            enterPressed;
        ImGui::SetItemTooltip("Repository name, e.g. \"Smatchet\".");
        ImGui::SameLine();
        SmatchetHelpMarker::Render("prefs.tracker.github_repo.help",
                                   "Repository name, e.g. \"Smatchet\". Combined with Owner: fetches issues "
                                   "from github.com/<owner>/<repo>. Leave both empty for cross-repo "
                                   "/search/issues.");
    }
    // Clamp outside the filter gate: the buffer is also seeded from cfg, so a negative
    // value must not survive just because the query happens to hide this row.
    if (d.githubProjectNumber < 0) {
        d.githubProjectNumber = 0; // no negative board numbers; 0 keeps the feature off
    }
    if (!s_firstRunCompact && d.prefsFilter.ShowSetting("tracker.backend.gh_project_number")) {
        ImGui::InputInt("Project number", &d.githubProjectNumber);
        ImGui::SetItemTooltip("Projects v2 board number under Owner; 0 disables project fields.");
        ImGui::SameLine();
        SmatchetHelpMarker::Render("prefs.tracker.github_project.help",
                                   "The N in github.com/orgs/<owner>/projects/N (or /users/<owner>/projects/N). "
                                   "When set, that board's custom fields appear as editable grid columns for "
                                   "issues on the board. 0 turns the feature off.");
    }
    if (!s_firstRunCompact && d.prefsFilter.ShowSetting("tracker.backend.gh_inherit")) {
        ImGui::Spacing();
        SmatchetInput::Text(
            SmatchetPreferencesUiDetail::PhoneFieldLabel("New issue: inherit fields from last row (GitHub)").c_str(),
            d.newIssueInheritFieldsGitHubBuf);
        ImGui::SetItemTooltip("Comma-separated GitHub field ids.");
        ImGui::SameLine();
        SmatchetHelpMarker::Render("prefs.tracker.inherit_github.help",
                                   "Comma-separated GitHub field ids copied from the last grid row when you "
                                   "click + New issue (e.g. body, labels, assignees, milestone).");
    }
    return enterPressed;
}

// Linear-as-tracker — Slice 1 of docs/plans/linear-tracker-backend.md. Draft scope is
// the Team, so identity is the Team Key / Team Id pair (mirrors GitHub's Owner/Repo shape).
bool DrawTrackerLinearConfig(UiDrawSession& d, bool chrome) {
    bool enterPressed = false;
    if (chrome) {
        ImGui::TextUnformatted("Linear Configuration (linear.app)");
    }
    if (d.prefsFilter.ShowSetting("tracker.backend.linear_api_key")) {
        enterPressed = CredentialSecretInput("API Key", d.linearApiKeyBuf, sizeof(d.linearApiKeyBuf)) || enterPressed;
        ImGui::SetItemTooltip("Personal API Key from Linear Settings -> API.");
    }
    if (d.prefsFilter.ShowSetting("tracker.backend.linear_team_key")) {
        enterPressed = CredentialInputText("Team Key", d.linearTeamKeyBuf, sizeof(d.linearTeamKeyBuf),
                                           ImGuiInputTextFlags_CharsNoBlank) ||
                       enterPressed;
        ImGui::SetItemTooltip("Team key, e.g. \"ENG\" (the TEAM-123 issue prefix).");
    }
    if (!s_firstRunCompact && d.prefsFilter.ShowSetting("tracker.backend.linear_team")) {
        enterPressed = CredentialInputText("Team", d.linearTeamIdBuf, sizeof(d.linearTeamIdBuf),
                                           ImGuiInputTextFlags_CharsNoBlank) ||
                       enterPressed;
        ImGui::SetItemTooltip("Linear team UUID. Optional — resolved from Team Key when empty.");
    }
    if (d.prefsFilter.ShowSetting("tracker.backend.linear_base_url")) {
        enterPressed = CredentialInputText("Base URL", d.linearBaseUrlBuf, sizeof(d.linearBaseUrlBuf),
                                           ImGuiInputTextFlags_CharsNoBlank, "https://api.linear.app/graphql") ||
                       enterPressed;
    }
    if (!s_firstRunCompact && d.prefsFilter.ShowSetting("tracker.backend.linear_workspace_url")) {
        SmatchetInput::TextBuf("Workspace URL", d.linearWorkspaceUrlBuf, sizeof(d.linearWorkspaceUrlBuf),
                               SmatchetInput::ReplaceValueOptions(nullptr, ImGuiInputTextFlags_CharsNoBlank));
        ImGui::SetItemTooltip("Optional workspace URL / display hint.");
    }
    if (!s_firstRunCompact && d.prefsFilter.ShowSetting("tracker.backend.linear_inherit")) {
        ImGui::Spacing();
        SmatchetInput::Text(
            SmatchetPreferencesUiDetail::PhoneFieldLabel("New issue: inherit fields from last row (Linear)").c_str(),
            d.newIssueInheritFieldsLinearBuf);
        ImGui::SetItemTooltip("Comma-separated Linear field ids.");
        ImGui::SameLine();
        SmatchetHelpMarker::Render("prefs.tracker.inherit_linear.help",
                                   "Comma-separated Linear field ids copied from the last grid row when you "
                                   "click + New issue (e.g. description, priority, assignee, labels).");
    }
    return enterPressed;
}

// Per-backend credential/config inputs of the Tracker tab (Jira / Plane / GitHub / Linear). Extracted
// from drawPreferencesTrackerTab during the over-100-line decomposition. Returns true on the frame
// a connection field was committed with Enter.
bool DrawTrackerBackendConfig(UiDrawSession& d, int currentItem) {
#if !defined(_WIN32) && !defined(__ANDROID__)
    // ConfigManager's DPAPI secret protection is Win32-only (ConfigManager_PathUtils.cpp
    // ProtectSecretForConfig is a #else passthrough on every other platform), so on a desktop
    // build without a platform secret store (Linux/macOS) the tracker API token persists as
    // plaintext in the app's private config file. Warn explicitly there. Android is excluded:
    // Phase-1 P1.0 seals the token via the Keystore-backed SetSecretCryptoOverride seam.
    // Plaintext-token warning is section chrome — no descriptor row of its own.
    if (!d.prefsFilter.Active()) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.80f, 0.30f, 1.0f));
        ImGui::TextWrapped("Note: on this platform the API token is stored unencrypted in the app's private "
                           "storage. Use a scoped, revocable token.");
        ImGui::PopStyleColor();
        ImGui::Spacing();
    }
#endif
    const bool chrome = !d.prefsFilter.Active();
    bool enterPressed = false;
    if (currentItem == 0) {
        enterPressed = DrawTrackerJiraConfig(d, chrome);
    } else if (currentItem == 1) {
        enterPressed = DrawTrackerPlaneConfig(d, chrome);
    } else if (currentItem == 2) {
        enterPressed = DrawTrackerGitHubConfig(d, chrome);
    } else {
        enterPressed = DrawTrackerLinearConfig(d, chrome);
    }
    const std::string connection = TrackerConnectionBuffers(d); // an edit typed back is still the user's choice
    if (connection != d.trackerConnectionLastFrame) {
        d.trackerConnectionTouched = true;
    }
    d.trackerConnectionLastFrame = connection;
    if (chrome) {
        ImGui::Spacing();
    }
    return enterPressed;
}

// "Recently used projects" section of the Tracker tab: cached-project list filtered to the current
// backend + endpoint, each with a Forget button. Extracted from drawPreferencesTrackerTab during the
// over-100-line decomposition; behaviour-identical.
void DrawTrackerRecentProjects(UiDrawSession& d, int currentItem) {
    // "Recently used projects" — read-only listbox sourced from FieldCatalogCache,
    // filtered to the current backend + endpoint. Replaces the deleted "Project Key" /
    // "Project ID (UUID)" preference rows. Each row has a Forget button.
    // One descriptor covers the whole list: the rows are cache entries, not settings.
    if (!d.prefsFilter.ShowSetting("tracker.recent_projects.list")) {
        return;
    }
    if (!d.prefsFilter.Active()) {
        ImGui::Separator();
    }
    ImGui::TextUnformatted(SmatchetLocalization::T("prefs.recentProjects", "Recently used projects"));
    std::string backendKind;
    std::string endpoint;
    if (currentItem == 1) {
        backendKind = "Plane";
        endpoint = std::string(d.planeUrlBuf) + std::string("|") + std::string(d.planeWorkspaceBuf);
    } else if (currentItem == 2) {
        backendKind = "GitHub";
        endpoint = std::string(d.githubBaseUrlBuf) + std::string("|") + std::string(d.githubOwnerBuf) +
                   std::string("/") + std::string(d.githubRepoBuf);
    } else if (currentItem == 3) {
        backendKind = "Linear"; // its entries name the account too, which the settings know for the saved key only
        TrackerConfig linear = d.cfg;
        linear.TrackerType = backendKind;
        linear.LinearBaseUrl = d.linearBaseUrlBuf;
        linear.LinearTeamId = d.linearTeamIdBuf;
        endpoint = FieldCatalogCache::BuildFieldCatalogIndexIdentity(linear).endpoint;
    } else {
        backendKind = "Jira";
        endpoint = std::string(d.domainBuf);
    }
    // Pillar 2 (#892): read the open-edge snapshot (refreshed in drawPreferencesTrackerTab)
    // instead of re-reading disk every frame. Copy so the per-backend filter below is local.
    std::vector<FieldCatalogCache::CachedProjectEntry> cached = d.cachedProjectsSnapshot;
    // Filter to current backend + endpoint.
    cached.erase(std::remove_if(cached.begin(), cached.end(),
                                [&](const FieldCatalogCache::CachedProjectEntry& e) {
                                    return e.backend != backendKind || e.endpoint != endpoint;
                                }),
                 cached.end());
    if (cached.empty()) {
        ImGui::TextDisabled("%s", SmatchetLocalization::T("prefs.recentProjects.empty", "(none yet)"));
    } else {
        const char* forgetLabel = SmatchetLocalization::T("prefs.recentProjects.forget", "Forget");
        for (const auto& entry : cached) {
            ImGui::PushID(entry.projectKey.c_str());
            // Format: KEY — lastUsed timestamp. (CachedProjectEntry has no displayName
            // field today; a future change may extend the schema with one — for now the key alone
            // is enough since the picker UI already resolves display names live.)
            char timeBuf[32] = {0};
            const std::time_t t = static_cast<std::time_t>(entry.lastUsedUnix);
            std::tm tmv{};
#if defined(_WIN32)
            localtime_s(&tmv, &t);
#else
            localtime_r(&t, &tmv);
#endif
            std::strftime(timeBuf, sizeof(timeBuf), "%Y-%m-%d %H:%M", &tmv);
            ImGui::Text("%s — %s", entry.projectKey.c_str(), timeBuf);
            ImGui::SameLine();
            if (ImGui::SmallButton(forgetLabel)) {
                RequestForgetCachedProject(d, entry); // the file is written on the next cached-projects read
            }
            ImGui::PopID();
        }
    }
    ImGui::Spacing();
}

// User Info window / VCS commit feed settings (docs/plans/user-info-window.md). Immediate-dirty
// (MCP-style): clamp + compare-against-cfg, write all fields and mark prefs dirty when any changed —
// no Save button. These keys were config-only (not on the config.set allowlist, hand-edited JSON)
// until exposed here.
void DrawUserInfoFeedSettings(UiDrawSession& d) {
    // Heading + rule are section chrome — no descriptor rows of their own.
    if (!d.prefsFilter.Active()) {
        ImGui::TextUnformatted("User Info & commit feed");
        ImGui::Separator();
        ImGui::Spacing();
    }
    // Each row below writes a session buffer; the dirty-compare at the end reads those
    // buffers, so a filtered-out row simply keeps its current value — no desync.
    if (d.prefsFilter.ShowSetting("connections.activity.git_repos")) {
        SmatchetInput::Text(SmatchetPreferencesUiDetail::PhoneFieldLabel("Git commit repos").c_str(),
                            d.gitCommitReposBuf);
        ImGui::SameLine();
        SmatchetHelpMarker::Render("prefs.userinfo.git_commit_repos.help",
                                   "Comma-separated owner/repo list the GitHub commit feed queries in the User "
                                   "Info window (e.g. \"alexandrosk0/Smatchet\"). Leave empty to reuse the "
                                   "tracker's own Owner/Repo. Auth reuses the GitHub PAT.");
    }
    if (d.prefsFilter.ShowSetting("connections.activity.production_keyword")) {
        SmatchetInput::Text(SmatchetPreferencesUiDetail::PhoneFieldLabel("Production group keyword").c_str(),
                            d.productionGroupKeywordBuf, SmatchetInput::ReplaceValueOptions());
        ImGui::SameLine();
        SmatchetHelpMarker::Render("prefs.userinfo.production_group.help",
                                   "Case-insensitive substring marking a tracker user-group as \"production\" "
                                   "(e.g. \"prod\"). Empty disables the production-group highlight.");
    }
    if (d.prefsFilter.ShowSetting("connections.activity.day_window")) {
        // Clamped when the edit ends, not per keystroke: clearing the box to retype no longer snaps to 1 (#84).
        SmatchetInput::BoundedInt(SmatchetPreferencesUiDetail::PhoneFieldLabel(
                                      "Activity day window", SmatchetPreferencesUiDetail::RangeTrailingWidth("(1-365)"))
                                      .c_str(),
                                  d.userActivityDayWindow, 1, 365, 1, "How many days back the activity feed reaches.");
    }
    if (d.prefsFilter.ShowSetting("connections.activity.max_changes")) {
        SmatchetInput::BoundedInt(
            SmatchetPreferencesUiDetail::PhoneFieldLabel("Max changes per source",
                                                         SmatchetPreferencesUiDetail::RangeTrailingWidth("(1-1000)"))
                .c_str(),
            d.maxUserChanges, 1, 1000, 10, "Max submitted changes fetched per VCS source.");
    }
    if (d.prefsFilter.ShowSetting("connections.activity.vcs_layout")) {
        const char* kLayouts[] = {"unified", "separate"};
        ImGui::Combo(SmatchetPreferencesUiDetail::PhoneFieldLabel("VCS feed layout").c_str(), &d.vcsFeedLayoutIndex,
                     kLayouts, IM_ARRAYSIZE(kLayouts));
        ImGui::SameLine();
        SmatchetHelpMarker::Render("prefs.userinfo.vcs_layout.help",
                                   "unified: commits from all sources merged newest-first. separate: one "
                                   "section per VCS source.");
    }
    const bool reposEdited = d.gitCommitReposBuf != d.cfg.GitCommitRepos;
    const bool prodEdited = d.productionGroupKeywordBuf != d.cfg.ProductionGroupKeyword;
    const std::string layout = (d.vcsFeedLayoutIndex == 1) ? "separate" : "unified";
    const bool dirty = reposEdited || prodEdited || d.userActivityDayWindow != d.cfg.UserActivityDayWindow ||
                       d.maxUserChanges != d.cfg.MaxUserChanges || layout != d.cfg.VcsFeedLayout;
    if (dirty) {
        if (reposEdited) {
            d.cfg.GitCommitRepos = d.gitCommitReposBuf;
        }
        if (prodEdited) {
            d.cfg.ProductionGroupKeyword = d.productionGroupKeywordBuf;
        }
        d.cfg.UserActivityDayWindow = d.userActivityDayWindow;
        d.cfg.MaxUserChanges = d.maxUserChanges;
        d.cfg.VcsFeedLayout = layout;
        MarkPrefsDirty(d);
    }
    ImGui::Spacing();
}

// The credential half of CopyTrackerBuffersToConfig: every field the fingerprint and the
// required-field check read, trimmed and normalised exactly as a save would, without the extra
// Jira sites. Cheap enough to run each frame the Tracker page draws (the #76 Connect gate and the
// "Credentials changed since last test" cue), which the full copy is not.
void CopyTrackerCredentialBuffers(const UiDrawSession& d, TrackerConfig& cfg) {
    using namespace SmatchetPreferencesUiDetail;
    const bool hasOverrides = d.cfg.Overrides != nullptr;
    const TrackerAddresses loaded = hasOverrides ? LoadedAddresses(d.cfg) : TrackerAddresses(); // `cfg` may be `d.cfg`
    cfg.Domain = d.domainBuf;
    cfg.Email = d.emailBuf;
    cfg.ApiToken = d.tokenBuf;
    // No ProjectKey / PlaneProjectId writebacks — project is per-operation.
    cfg.TrackerType = ConfigManager::NormalizeViewsBackendKey(std::string(d.trackerTypeBuf));
    cfg.PlaneUrl = d.planeUrlBuf;
    cfg.PlaneWorkspaceSlug = d.planeWorkspaceBuf;
    cfg.PlaneApiKey = d.planeApiKeyBuf;
    cfg.GitHubBaseUrl = d.githubBaseUrlBuf;
    cfg.GitHubPat = d.githubPatBuf;
    cfg.GitHubOwner = d.githubOwnerBuf;
    cfg.GitHubRepo = d.githubRepoBuf;
    cfg.GitHubProjectNumber = d.githubProjectNumber < 0 ? 0 : d.githubProjectNumber;
    cfg.LinearApiKey = d.linearApiKeyBuf;
    cfg.LinearBaseUrl = d.linearBaseUrlBuf;
    cfg.LinearTeamKey = d.linearTeamKeyBuf;
    cfg.LinearTeamId = d.linearTeamIdBuf;
    cfg.LinearWorkspaceUrl = d.linearWorkspaceUrlBuf;
    TrimTrackerCredentialFields(cfg);
    if (hasOverrides) {
        NormaliseTouchedSiteFields(loaded, {d.domainBuf, d.planeUrlBuf, d.githubBaseUrlBuf, d.linearBaseUrlBuf}, cfg);
    } else {
        NormaliseTrackerSiteFields(cfg);
    }
    ForgetWithheldTokensReplaced(cfg);
    if (cfg.GitHubBaseUrl.empty()) {
        cfg.GitHubBaseUrl = "https://api.github.com";
    }
    if (cfg.LinearBaseUrl.empty()) {
        cfg.LinearBaseUrl = "https://api.linear.app/graphql";
    }
}

// Buffer -> config copy for every credential/identity field the Tracker tab edits.
// Shared by Save & Sync (writes d.cfg) and the "Test connection" probe (writes a
// throwaway copy - P2-M12). Canonicalizes TrackerType (issue #820), trims whitespace
// BEFORE the base-URL empty-defaults (issue #979: a trailing space in the Jira email
// made Atlassian 401 every request; a whitespace-only base URL still gets the default).
void CopyTrackerBuffersToConfig(const UiDrawSession& d, TrackerConfig& cfg) {
    CopyTrackerCredentialBuffers(d, cfg);
    smatchet::jira_backends::EnsureHydrated(cfg);
    cfg.JiraBackends[0].Domain = cfg.Domain;
    cfg.JiraBackends[0].Email = cfg.Email;
    cfg.JiraBackends[0].ApiToken = cfg.ApiToken;
    std::vector<JiraBackendInstance> extras;
    std::vector<std::string> previousHosts;
    extras.reserve(d.extraJiraRows.size());
    previousHosts.reserve(d.extraJiraRows.size());
    for (std::size_t i = 0; i < d.extraJiraRows.size(); ++i) {
        JiraBackendInstance inst;
        inst.Domain = JiraSiteFromField(d.extraJiraRows[i].domain);
        inst.Email = d.extraJiraRows[i].email;
        inst.ApiToken = d.extraJiraRows[i].token;
        if (JiraSiteRefused(d.extraJiraRows[i])) {
            // A saved site keeps what it has, a new token included in the refusal; a new row is dropped, and so is
            // a saved one whose own text is no site (stored before this check existed).
            const std::string& saved = d.extraJiraRows[i].originalDomain;
            const auto it =
                std::find_if(cfg.JiraBackends.begin(), cfg.JiraBackends.end(), [&saved](const JiraBackendInstance& b) {
                    return b.Domain == saved && !JiraSiteFromField(b.Domain.c_str()).empty();
                });
            if (it != cfg.JiraBackends.end()) {
                inst = *it;
            }
        }
        extras.push_back(std::move(inst));
        previousHosts.push_back(d.extraJiraRows[i].originalDomain);
    }
    smatchet::jira_backends::ReplaceExtras(cfg, extras, &previousHosts);
}

// On-screen label of a TrackerSetupPure::FirstMissingCredentialField id, for the disabled
// Connect / Test connection tooltip. The labels are the row labels the Tracker page draws.
const char* CredentialFieldLabel(const std::string& fieldId) {
    if (fieldId == "domain") {
        return "Domain";
    }
    if (fieldId == "api_token") {
        return "API Token";
    }
    if (fieldId == "plane_url") {
        return "URL";
    }
    if (fieldId == "plane_workspace") {
        return "Workspace Slug";
    }
    if (fieldId == "github_pat") {
        return "Personal Access Token";
    }
    if (fieldId == "github_owner") {
        return "Owner";
    }
    if (fieldId == "github_repo") {
        return "Repo";
    }
    if (fieldId == "linear_team") {
        return "Team Key";
    }
    return "API Key"; // plane_api_key, linear_api_key
}

// The credentials as a save would write them, rebuilt from the live buffers. A reused scratch
// config (UI thread only): a fresh TrackerConfig builds the default keybinding table, and a copy
// of d.cfg drags every list along, neither of which belongs in a per-frame path.
const TrackerConfig& LiveCredentialConfig(const UiDrawSession& d) {
    static TrackerConfig s_scratch;
    CopyTrackerCredentialBuffers(d, s_scratch);
    return s_scratch;
}

// Starts the worker probe of the current buffers. `connect` = started by the first-run Connect
// button: a green verdict for this same generation also asks for the save (#76).
void StartTrackerProbe(AppController& app, UiDrawSession& d, bool connect) {
    TrackerConfig probeCfg = d.cfg;
    CopyTrackerBuffersToConfig(d, probeCfg);
    d.trackerPrefsTestInFlight = true;
    d.trackerPrefsTestResult.clear();
    d.trackerPrefsTestResultKind = 0;
    d.trackerPrefsTestProbedFingerprint.clear();
    d.trackerPrefsConnectAfterProbe = connect;
    d.trackerPrefsConnectSavePending = false;
    const int probeGen = ++d.trackerPrefsTestGen;
    // Digest the exact values being probed, on the UI thread while the buffers are stable.
    // Save & Sync only clears first-run read-only when the live buffers still digest to
    // this, so probing green then editing the token cannot unlock on an unverified value.
    const std::string probeFingerprint = TrackerSetupPure::CredentialFingerprint(probeCfg);
    AppController* appPtr = &app;
    app.LaunchBackgroundTask([appPtr, probeCfg, probeGen, probeFingerprint]() {
        const TrackerReachabilityProbeResult probe = appPtr->ProbeTrackerCredentials(probeCfg);
        appPtr->PostCompletionToMainThread([probe, probeGen, probeFingerprint]() {
            if (g_ui.trackerPrefsTestGen != probeGen) {
                return; // superseded by a newer probe or a window close — drop silently
            }
            g_ui.trackerPrefsTestInFlight = false;
            g_ui.trackerPrefsTestProbedFingerprint = probeFingerprint;
            const bool connect = g_ui.trackerPrefsConnectAfterProbe;
            g_ui.trackerPrefsConnectAfterProbe = false;
            // Any non-green verdict invalidates a previously verified pin: the credentials
            // now on screen are the ones that just failed.
            g_ui.trackerPrefsTestVerifiedFingerprint.clear();
            switch (probe.Kind) {
            case TrackerReachabilityProbeKind::AuthenticatedReachable:
                g_ui.trackerPrefsTestResultKind = 1;
                g_ui.trackerPrefsTestVerifiedFingerprint = probeFingerprint;
                g_ui.trackerPrefsConnectSavePending = connect;
                g_ui.trackerPrefsTestResult =
                    SmatchetLocalization::T("prefs.tracker.test.ok", "Connected - credentials verified.");
                break;
            case TrackerReachabilityProbeKind::ReachableAuthOrConfigError:
                g_ui.trackerPrefsTestResultKind = 3;
                g_ui.trackerPrefsTestResult =
                    std::string(SmatchetLocalization::T("prefs.tracker.test.auth",
                                                        "Reached the server, but sign-in failed: ")) +
                    probe.Diagnostic;
                break;
            case TrackerReachabilityProbeKind::ServiceUnavailable:
                g_ui.trackerPrefsTestResultKind = 3;
                g_ui.trackerPrefsTestResult =
                    probe.Diagnostic.empty()
                        ? std::string(SmatchetLocalization::T("prefs.tracker.test.unavailable", "Service unavailable."))
                        : probe.Diagnostic;
                break;
            case TrackerReachabilityProbeKind::TransportDown:
            default:
                g_ui.trackerPrefsTestResultKind = 2;
                g_ui.trackerPrefsTestResult = std::string(SmatchetLocalization::T("prefs.tracker.test.transport",
                                                                                  "Couldn't reach the server: ")) +
                                              probe.Diagnostic;
                break;
            }
        });
    });
}

// Hover text for a probe button the blank `missingField` keeps disabled.
void MissingFieldTooltip(const std::string& missingField) {
    if (missingField.empty()) {
        return;
    }
    const std::string tip =
        std::string(SmatchetLocalization::T("prefs.tracker.test.fill_field", "Fill in this field first: ")) +
        SmatchetLocalization::TranslateSource(CredentialFieldLabel(missingField));
    ImGui::SetItemTooltip("%s", tip.c_str());
}

// The verdict line of the last probe, in the colour of its kind, and a note once a field has moved on since.
void DrawTrackerProbeVerdict(const UiDrawSession& d, const TrackerConfig& live) {
    if (d.trackerPrefsTestResult.empty()) {
        return;
    }
    const SmatchetThemeSemanticColors& sem = SmatchetTheme::GetActiveSemanticColors();
    const ImVec4 col = d.trackerPrefsTestResultKind == 1
                           ? sem.SuccessText
                           : (d.trackerPrefsTestResultKind == 2 ? sem.WarningText : sem.ErrorText);
    ImGui::PushStyleColor(ImGuiCol_Text, col);
    ImGui::TextWrapped("%s", d.trackerPrefsTestResult.c_str());
    ImGui::PopStyleColor();
    // The verdict describes the values that were probed; once a field moved on, say so, or a
    // green line sits over a token that was never tested (#76).
    if (!d.trackerPrefsTestInFlight && !d.trackerPrefsTestProbedFingerprint.empty() &&
        TrackerSetupPure::CredentialFingerprint(live) != d.trackerPrefsTestProbedFingerprint) {
        ImGui::TextDisabled(
            "%s", SmatchetLocalization::T("prefs.tracker.test.changed", "Credentials changed since last test."));
    }
}

// "Test connection" probe row for the Tracker tab (P2-M12): probes the CURRENT BUFFER
// credentials (not the saved cfg) with a throwaway backend on a worker, then renders a
// verdict line - the same pattern the Assistant and Whisper tabs already use. First-run
// users can now verify a token before committing it with Save & Sync. `enterRequested` is the
// same-frame "a connection field was committed with Enter" signal: it runs the probe exactly as
// a click does, and is ignored while one is already in flight or the row is filtered out.
void DrawTrackerTestConnection(AppController& app, UiDrawSession& d, bool enterRequested) {
    // Whole row (Connect + Test + in-flight hint + verdict) is one descriptor.
    if (!d.prefsFilter.ShowSetting("tracker.backend.test_connection")) {
        return;
    }
    const TrackerConfig& live = LiveCredentialConfig(d);
    // A probe with a required field blank can only fail with a transport message that does not say
    // which field (#76), so both buttons wait for the field and name it on hover.
    const std::string missingField = TrackerSetupPure::FirstMissingCredentialField(live);
    // Latch the in-flight flag for the Begin/EndDisabled pair: clicking the button below sets
    // it true mid-frame, and re-reading it for EndDisabled popped a disabled scope that was
    // never pushed (IM_ASSERT "Calling EndDisabled() too many times!" aborted the app).
    const bool disabledThisFrame = d.trackerPrefsTestInFlight || !missingField.empty();
    if (disabledThisFrame) {
        ImGui::BeginDisabled();
    }
    // First-run setup: one primary Connect runs the probe and, when it comes back green, the
    // same Save & Sync that unlocks the app. Test connection stays beside it for a dry run.
    const bool firstRun = TrackerSetupPure::NeedsSetup(d.cfg);
    bool connectClicked = false;
    if (firstRun) {
        // Primary look from the active theme's own palette: the pressed-button colour at rest.
        ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
        connectClicked = ImGui::Button(SmatchetLocalization::T("prefs.tracker.connect.button", "Connect"));
        ImGui::PopStyleColor();
        if (missingField.empty()) {
            ImGui::SetItemTooltip("%s", SmatchetLocalization::T("prefs.tracker.connect.tooltip",
                                                                "Test the connection, then save and sync."));
        } else {
            MissingFieldTooltip(missingField);
        }
        ImGui::SameLine();
    }
    const bool clicked = ImGui::Button(SmatchetLocalization::T("prefs.tracker.test.button", "Test connection"));
    MissingFieldTooltip(missingField);
    // Enter in a credential field does what the primary button does.
    if (connectClicked || (firstRun && enterRequested && !disabledThisFrame)) {
        StartTrackerProbe(app, d, /*connect=*/true);
    } else if (clicked || (enterRequested && !disabledThisFrame)) {
        StartTrackerProbe(app, d, /*connect=*/false);
    }
    if (disabledThisFrame) {
        ImGui::EndDisabled();
    }
    if (d.trackerPrefsTestInFlight) {
        ImGui::SameLine();
        ImGui::TextDisabled("%s", SmatchetLocalization::T("prefs.tracker.test.testing", "Testing..."));
    }
    DrawTrackerProbeVerdict(d, live);
}

// True when any field the Tracker tab edits differs between its stack buffer and the
// saved cfg value (P2-H3 — the Assistant tab's AssistantAiFieldsDiffer pattern). Drives
// the `Tracker *` dirty-tab marker and the close guard in drawPreferencesWindow. The
// base-URL compares mirror loadPreferencesBuffers' seeded defaults and the backend key
// compares normalized, so an untouched window always reads clean.
bool TrackerPrefsFieldsDiffer(const UiDrawSession& d) {
    using SmatchetPreferencesUiDetail::JiraDomainTextDiffers;
    const std::string githubBaseSaved =
        d.cfg.GitHubBaseUrl.empty() ? std::string("https://api.github.com") : d.cfg.GitHubBaseUrl;
    const std::string linearBaseSaved =
        d.cfg.LinearBaseUrl.empty() ? std::string("https://api.linear.app/graphql") : d.cfg.LinearBaseUrl;
    const std::string firstDomain = d.cfg.JiraBackends.empty() ? d.cfg.Domain : d.cfg.JiraBackends[0].Domain;
    const std::string firstEmail = d.cfg.JiraBackends.empty() ? d.cfg.Email : d.cfg.JiraBackends[0].Email;
    const std::string firstToken = d.cfg.JiraBackends.empty() ? d.cfg.ApiToken : d.cfg.JiraBackends[0].ApiToken;
    if (JiraDomainTextDiffers(firstDomain, d.domainBuf) || firstEmail != d.emailBuf || firstToken != d.tokenBuf) {
        return true;
    }
    const std::size_t extraCount = d.cfg.JiraBackends.size() > 0 ? d.cfg.JiraBackends.size() - 1 : 0;
    if (d.extraJiraRows.size() != extraCount) {
        return true;
    }
    for (std::size_t i = 0; i < extraCount; ++i) {
        const JiraBackendInstance& saved = d.cfg.JiraBackends[i + 1];
        const UiDrawSession::JiraBackendEditRow& row = d.extraJiraRows[i];
        if (JiraDomainTextDiffers(saved.Domain, row.domain) || saved.Email != row.email ||
            saved.ApiToken != row.token) {
            return true;
        }
    }
    return ConfigManager::NormalizeViewsBackendKey(std::string(d.trackerTypeBuf)) != d.cfg.TrackerType ||
           d.cfg.PlaneUrl != d.planeUrlBuf || d.cfg.PlaneWorkspaceSlug != d.planeWorkspaceBuf ||
           d.cfg.PlaneApiKey != d.planeApiKeyBuf || githubBaseSaved != d.githubBaseUrlBuf ||
           d.cfg.GitHubPat != d.githubPatBuf || d.cfg.GitHubOwner != d.githubOwnerBuf ||
           d.cfg.GitHubRepo != d.githubRepoBuf || d.cfg.GitHubProjectNumber != d.githubProjectNumber ||
           d.cfg.LinearApiKey != d.linearApiKeyBuf || linearBaseSaved != d.linearBaseUrlBuf ||
           d.cfg.LinearTeamKey != d.linearTeamKeyBuf || d.cfg.LinearTeamId != d.linearTeamIdBuf ||
           d.cfg.LinearWorkspaceUrl != d.linearWorkspaceUrlBuf;
}

// Per-domain dirtiness for the close gate (#2133). The Tracker tab is buffer-staged by design.
// The MCP section autosaves, but a typed field that still holds focus when its section stops
// drawing (collapsed, or filtered out by the settings search) never reaches its commit block,
// so its prefix sits only in the UI buffer. Any domain with an uncommitted buffer must route
// the close through the guard modal — a collapsed section is exactly the one that cannot commit
// itself on the closing frame. Save & Sync in the modal writes every domain, so one gate serves
// them all.
bool McpPrefsDirty(const UiDrawSession& d) {
#if defined(SMATCHET_WITH_MCP)
    return SmatchetPreferencesUiDetail::McpPrefsFieldsDiffer(
        d.mcpEnabled, d.mcpPort, d.mcpAllowRemote, d.mcpAllowLuaExecution, std::string(d.mcpAuthTokenBuf), d.cfg);
#else
    (void)d;
    return false;
#endif
}

// The Assistant settings stage into a working copy that only the in-tab Save commits, so a close
// with staged edits must reach the guard modal too; it used to discard them without a prompt.
bool AssistantPrefsDirty(const UiDrawSession& d) {
#if defined(SMATCHET_WITH_AI)
    return SmatchetPreferencesUiDetail::AssistantPrefsWorkingCopyDirty(d.assistantPrefsWorkingSeeded,
                                                                       d.assistantPrefsWorking, d.cfg);
#else
    (void)d;
    return false;
#endif
}

// The four "inherit fields from last row" lists sit on the Tracker page and are staged like its
// credentials: loadPreferencesBuffers seeds each buffer with JoinCsv of the saved list and only
// Save & Sync writes it back. Comparing against that same join keeps an untouched window clean.
bool InheritFieldsBuffersDiffer(const UiDrawSession& d) {
    return JoinCsv(d.cfg.NewIssueInheritFieldIds) != d.newIssueInheritFieldsBuf ||
           JoinCsv(d.cfg.NewIssueInheritFieldIdsPlane) != d.newIssueInheritFieldsPlaneBuf ||
           JoinCsv(d.cfg.NewIssueInheritFieldIdsGitHub) != d.newIssueInheritFieldsGitHubBuf ||
           JoinCsv(d.cfg.NewIssueInheritFieldIdsLinear) != d.newIssueInheritFieldsLinearBuf;
}

// Everything the Tracker page stages: the nav-rail marker, the close guard and the Save & Sync
// gate all read this, so an edit that only Save & Sync can commit never closes or greys out
// without a word.
bool TrackerPageDirty(const UiDrawSession& d) {
    // An edit typed back is no work of its own (bucket-E SaveAndSyncNeedsStagedWork); the latch only widens the keys a
    // save that has work chooses.
    return d.preferencesBuffersLoaded && (TrackerPrefsFieldsDiffer(d) || InheritFieldsBuffersDiffer(d));
}

bool PrefsHaveUncommittedEdits(const UiDrawSession& d) {
    return d.preferencesBuffersLoaded && (TrackerPageDirty(d) || McpPrefsDirty(d) || AssistantPrefsDirty(d));
}

// The guard modal's sentence: it names the domain that is dirty, so the user knows what Save &
// Sync is about to write and what Discard is about to drop.
const char* PrefsCloseGuardBodyText(SmatchetPreferencesUiDetail::PrefsCloseGuardKind kind) {
    using SmatchetPreferencesUiDetail::PrefsCloseGuardKind;
    // SMATCHET_DEVIATION(rule=duplication; reason=a switch returning one localized sentence per enum value has the same token shape as the status-bar connectivity tooltip, an unrelated enum with unrelated strings and nothing to share; owner=orchestrator; revisit=2027-05-31)
    switch (kind) {
    case PrefsCloseGuardKind::Mcp:
        return SmatchetLocalization::T(
            "prefs.mcp.close_guard.body",
            "The MCP section has unsaved edits. Save & Sync applies them; closing without saving discards them.");
    case PrefsCloseGuardKind::TrackerAndMcp:
        return SmatchetLocalization::T("prefs.close_guard.body",
                                       "The Tracker settings and the MCP section have unsaved edits. Save & Sync "
                                       "applies them; closing without saving discards them.");
    case PrefsCloseGuardKind::Assistant:
        return SmatchetLocalization::T("prefs.assistant.close_guard.body",
                                       "The Assistant settings have unsaved edits. Save & Sync applies them; closing "
                                       "without saving discards them.");
    case PrefsCloseGuardKind::Generic:
        return SmatchetLocalization::T(
            "prefs.close_guard.generic.body",
            "Preferences has unsaved edits. Save & Sync applies them; closing without saving discards them.");
    case PrefsCloseGuardKind::Tracker:
        break;
    }
    return SmatchetLocalization::T(
        "prefs.tracker.close_guard.body",
        "The Tracker settings have unsaved edits. Save & Sync applies them; closing without saving discards them.");
}

// Window-level save, shared by the Save & Sync buttons, the guard modal and the Ctrl+S shortcut.
// It copies every staged buffer into cfg and re-syncs the backend when a tracker field changed,
// then commits the Assistant's staged edits too. A save that changes no tracker field writes the
// config and skips the re-sync.
void SavePrefsStagedEdits(SmatchetUI& ui, AppController& app, UiDrawSession& d) {
    ui.OnPreferencesSaveAndSyncForwarded(app, d);
#if defined(SMATCHET_WITH_AI)
    if (AssistantPrefsDirty(d)) {
        CommitAssistantPrefsWorkingCopy(app, d);
    }
#endif
}

constexpr const char* kPrefsCloseGuardPopup = "Unsaved changes###PrefsTrackerCloseGuard";

// Ctrl+S while the Preferences window (or one of its child panes) holds keyboard focus.
bool PrefsSaveShortcutPressed(const UiDrawSession& d) {
    // The close gate armed the guard modal earlier this frame; it opens further down, so the
    // popup check below cannot see it yet. And a chord pressed to be CAPTURED on the Shortcuts
    // page is being bound, not used.
    if (d.prefsTrackerCloseGuardOpen || smatchet::ui::HotkeyCaptureArmedRecently()) {
        return false;
    }
    // NoPopupHierarchy: a popup opened from this window (the guard modal, a consent modal, a
    // combo) owns the keyboard, so the chord must not reach past it.
    if (!ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows | ImGuiFocusedFlags_NoPopupHierarchy)) {
        return false;
    }
    return ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_S);
}

// Connect (#76): the probe came back green. Save the way Save & Sync would, but only while the
// fields still hold the values that were verified; an edit during the probe leaves the green
// verdict, the "changed since last test" line and the Save & Sync button to the user.
// Not under the close guard: "Discard" there must still have something to discard. prefsTrackerCloseGuardOpen
// only asks for the dialog and is cleared as it opens, so an open dialog is asked for by name.
void ApplyVerifiedConnectSave(SmatchetUI& ui, AppController& app, UiDrawSession& d) {
    if (!d.trackerPrefsConnectSavePending) {
        return;
    }
    d.trackerPrefsConnectSavePending = false;
    const bool closeGuardUp = d.prefsTrackerCloseGuardOpen || ImGui::IsPopupOpen(kPrefsCloseGuardPopup);
    if (!closeGuardUp && d.preferencesBuffersLoaded && !d.trackerPrefsTestVerifiedFingerprint.empty()) {
        TrackerConfig toSave = d.cfg;
        CopyTrackerBuffersToConfig(d, toSave);
        if (TrackerSetupPure::CredentialFingerprint(toSave) == d.trackerPrefsTestVerifiedFingerprint) {
            SavePrefsStagedEdits(ui, app, d);
        }
    }
}

// First-run explainer for the Tracker tab (dev-onboarding-first-run-quickstart, slice 2).
// Shown while TrackerSetupPure::NeedsSetup reads true — i.e. the backend has never been
// confirmed reachable, or a required credential field is still blank. Until a connection
// succeeds or the user picks "Skip for now" (TrackerSetupPure::FirstRunMenuLocked), the menu
// bar and the grid are locked to this tab (SmatchetUI_MainMenu.cpp), so this line is the only
// thing telling the user WHY, and what the steps are.
void DrawTrackerFirstRunExplainer(UiDrawSession& d) {
    // Banner is section chrome — it owns no descriptor row, so a narrowed pane drops it.
    if (d.prefsFilter.Active() || !TrackerSetupPure::NeedsSetup(d.cfg)) {
        return;
    }
    const SmatchetThemeSemanticColors& sem = SmatchetTheme::GetActiveSemanticColors();
    ImGui::PushStyleColor(ImGuiCol_Text, sem.WarningText);
    ImGui::TextWrapped("%s", SmatchetLocalization::T("tracker.setup.title", "Finish setting up your tracker"));
    ImGui::PopStyleColor();
    ImGui::TextWrapped("%s", SmatchetLocalization::T("tracker.setup.body.connect",
                                                     "1. Pick a backend.  2. Fill in the credentials below.  "
                                                     "3. Press Connect: it tests the connection, then saves and "
                                                     "unlocks the rest of the app."));
    // #83: a user without credentials to hand (evaluating, offline) can look around read-only.
    // Session only, and it never latches BackendHasBeenReachable: the views, the palette and the
    // tracker writes stay gated until a connection works.
    if (!d.cfg.BackendHasBeenReachable && !d.trackerSetupSkipped) {
        if (ImGui::Button(SmatchetLocalization::T("tracker.setup.skip", "Skip for now (read-only)"))) {
            d.trackerSetupSkipped = true;
            SmatchetToastManager::Instance().Push(
                SmatchetLocalization::T("toast.tracker_setup_skipped", "Read-only until you connect"),
                SmatchetLocalization::T("toast.tracker_setup_skipped.body",
                                        "Connect from Tools > Preferences > Tracker when you are ready."),
                ToastType::Info, 4000);
        }
        ImGui::SetItemTooltip("%s", SmatchetLocalization::T("tracker.setup.skip.tooltip",
                                                            "Unlocks the menus for this session; close Preferences to "
                                                            "look around. Nothing is sent to a tracker until you "
                                                            "connect."));
    }
    ImGui::Separator();
}

} // namespace

namespace SmatchetPreferencesUiDetail {

std::string PhoneFieldLabel(const char* label, float trailingWidth) {
    if (!s_phoneFieldLayout) {
        return label;
    }
    ImGui::TextUnformatted(label);
    if (trailingWidth < 0.0f) {
        trailingWidth = ImGui::CalcTextSize("(?)").x + ImGui::GetStyle().ItemSpacing.x;
    }
    ImGui::SetNextItemWidth(trailingWidth > 0.0f ? -trailingWidth : -FLT_MIN);
    return std::string("##") + label;
}

bool PhoneFieldLayout() { return s_phoneFieldLayout; }

void NextFieldBesideButton(const char* buttonLabel, float desktopWidth) {
    if (s_phoneFieldLayout) {
        const ImGuiStyle& style = ImGui::GetStyle();
        ImGui::SetNextItemWidth(-(ImGui::CalcTextSize(SmatchetLocalization::TranslateSource(buttonLabel)).x +
                                  style.FramePadding.x * 2.0f + style.ItemSpacing.x));
    } else if (desktopWidth > 0.0f) {
        ImGui::SetNextItemWidth(desktopWidth);
    }
}

float SecretFieldTrailingWidth() {
    const ImGuiStyle& style = ImGui::GetStyle();
    return ImGui::CalcTextSize("Show").x + style.FramePadding.x * 2.0f + ImGui::CalcTextSize("(000 chars)").x +
           style.ItemSpacing.x * 2.0f;
}

float RangeTrailingWidth(const char* range) {
    const float gap = ImGui::GetStyle().ItemSpacing.x;
    return gap + ImGui::CalcTextSize(range).x + gap + ImGui::CalcTextSize("(?)").x;
}

bool PrefsSaveAndSyncHasWork(const UiDrawSession& d) {
    // A green Test connection pin counts as work only while it would unlock first-run setup:
    // saving unchanged credentials that were just verified is how read-only mode clears. On an
    // install that has already connected, the pin unlocks nothing, so it is not work.
    if (PrefsHaveUncommittedEdits(d)) {
        return true;
    }
    if (!d.preferencesBuffersLoaded || !d.cfg.ReadOnlyMode || d.cfg.BackendHasBeenReachable ||
        d.trackerPrefsTestVerifiedFingerprint.empty()) {
        return false;
    }
    // Ask about the config the save would build (the buffers copied over, trimmed and normalised),
    // the same one Test connection pinned. With an active extra Jira site the save rewrites a few
    // fields first, which can only leave the button on for a save that then unlocks nothing. Reached only in
    // first-run read-only mode with a pin, so the copy is not a steady-state per-frame cost.
    TrackerConfig saved = d.cfg;
    CopyTrackerBuffersToConfig(d, saved);
    return TrackerSetupPure::WouldApplyVerifiedSaveUnlock(saved, d.trackerPrefsTestVerifiedFingerprint);
}

void SavePrefsStagedEditsForwarded(SmatchetUI& ui, AppController& app, UiDrawSession& d) {
    SavePrefsStagedEdits(ui, app, d);
}

namespace {

// Step 1 of the phone first-run page: the four trackers as two rows of finger-sized buttons. Writes the same
// d.trackerTypeBuf the Settings picker does. Returns the chosen index.
int DrawFirstRunBackendButtons(UiDrawSession& d) {
    const char* items[] = {"Jira", "Plane", "GitHub", "Linear"};
    int currentItem = TrackerBackendIndexFromBuf(d);
    const float spacing = ImGui::GetStyle().ItemSpacing.x;
    const float buttonW = (ImGui::GetContentRegionAvail().x - spacing) * 0.5f;
    const float buttonH = ImGui::GetFrameHeight() * 1.5f;
    for (int i = 0; i < IM_ARRAYSIZE(items); ++i) {
        if ((i % 2) != 0) {
            ImGui::SameLine();
        }
        const bool selected = (i == currentItem);
        if (selected) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
        }
        // Tracker names are product names: not translated.
        const bool clicked = ::ImGui::Button(items[i], ImVec2(buttonW, buttonH));
        if (selected) {
            ImGui::PopStyleColor();
        }
        if (clicked && !selected) {
            currentItem = i;
            CopyStringToBuffer(d.trackerTypeBuf, items[i]);
        }
    }
    return currentItem;
}

// Step 3: one full-width Connect. A touch screen has no hover, so the blank field that keeps it disabled is named
// in a line under it, not in a tooltip.
void DrawFirstRunConnect(AppController& app, UiDrawSession& d, bool enterRequested) {
    const TrackerConfig& live = LiveCredentialConfig(d);
    const std::string missingField = TrackerSetupPure::FirstMissingCredentialField(live);
    // Latched for the Begin/EndDisabled pair: the click below sets the in-flight flag mid-frame.
    const bool disabledThisFrame = d.trackerPrefsTestInFlight || !missingField.empty();
    if (disabledThisFrame) {
        ImGui::BeginDisabled();
    }
    ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
    const bool clicked = ImGui::Button(SmatchetLocalization::T("prefs.tracker.connect.button", "Connect"),
                                       ImVec2(-FLT_MIN, ImGui::GetFrameHeight() * 1.5f));
    ImGui::PopStyleColor();
    if (disabledThisFrame) {
        ImGui::EndDisabled();
    }
    if (!disabledThisFrame && (clicked || enterRequested)) {
        StartTrackerProbe(app, d, /*connect=*/true);
    }
    if (!missingField.empty()) {
        const std::string need =
            std::string(SmatchetLocalization::T("prefs.tracker.test.fill_field", "Fill in this field first: ")) +
            SmatchetLocalization::TranslateSource(CredentialFieldLabel(missingField));
        ImGui::TextDisabled("%s", need.c_str());
    }
    if (d.trackerPrefsTestInFlight) {
        ImGui::TextDisabled("%s", SmatchetLocalization::T("prefs.tracker.test.testing", "Testing..."));
    }
    DrawTrackerProbeVerdict(d, live);
}

} // namespace

void DrawTrackerFirstRunSetup(SmatchetUI& ui, AppController& app, UiDrawSession& d) {
    struct LayoutScope {
        LayoutScope() { s_phoneFieldLayout = s_firstRunCompact = true; }
        ~LayoutScope() { s_phoneFieldLayout = s_firstRunCompact = false; }
    } layoutScope;
    ImGui::SeparatorText(SmatchetLocalization::T("mobile.first_run.step_backend", "1. Choose your tracker"));
    const int currentItem = DrawFirstRunBackendButtons(d);
    ImGui::Spacing();
    ImGui::SeparatorText(SmatchetLocalization::T("mobile.first_run.step_credentials", "2. Enter your sign-in details"));
    const bool enterInCredentials = DrawTrackerBackendConfig(d, currentItem);
    ImGui::Spacing();
    ImGui::SeparatorText(SmatchetLocalization::T("mobile.first_run.step_connect", "3. Connect"));
    DrawFirstRunConnect(app, d, enterInCredentials);
    ImGui::Spacing();
    ImGui::TextWrapped("%s", SmatchetLocalization::T("mobile.first_run.next",
                                                     "Connect checks the sign-in, saves it on this device and loads "
                                                     "your tickets. Nothing in your tracker is changed."));
    ImGui::Spacing();
    if (ImGui::Button(SmatchetLocalization::T("mobile.first_run.skip", "Look around first (read-only)"),
                      ImVec2(-FLT_MIN, 0.0f))) {
        d.trackerSetupSkipped = true;
        // A check still running must not save on its own later, after the user chose not to connect now.
        d.trackerPrefsConnectAfterProbe = false;
        d.trackerPrefsConnectSavePending = false;
        SmatchetToastManager::Instance().Push(
            SmatchetLocalization::T("toast.tracker_setup_skipped", "Read-only until you connect"),
            SmatchetLocalization::T("mobile.first_run.skip.toast_body",
                                    "Open Settings and choose Tracker when you are ready."),
            ToastType::Info, 4000);
    }
    ApplyVerifiedConnectSave(ui, app, d);
}

} // namespace SmatchetPreferencesUiDetail

void SmatchetUI::drawPreferencesTrackerTab(AppController& app, UiDrawSession& d) {
    // Pillar 2 (#892): snapshot ListCachedProjects() on the page open-edge; the latch is reset
    // in resetPreferencesWindowState when the window closes, so reopening re-snapshots once.
    RefreshCachedProjectsSnapshotOnOpen(d, /*isOpenNow=*/true, d.prefsTrackerTabWasOpen);
    SmatchetPreferencesUiDetail::PrefsSection(d, "tracker.backend", [&] {
        DrawTrackerFirstRunExplainer(d);
        const int currentItem = DrawTrackerBackendSelection(d);
        const bool enterInCredentials = DrawTrackerBackendConfig(d, currentItem);
        DrawTrackerTestConnection(app, d, enterInCredentials);
    });
    SmatchetPreferencesUiDetail::PrefsSection(d, "tracker.recent_projects", [&] {
        DrawTrackerRecentProjects(d, TrackerBackendIndexFromBuf(d));
        if (d.prefsFilter.ShowSetting("tracker.recent_projects.open_views_dashboard")) {
            if (ImGui::Button("Open Views Dashboard")) {
                d.showViewsDashboard = true;
                d.requestViewsDashboardFocus = true;
            }
            ImGui::SameLine();
            SmatchetHelpMarker::Render("prefs.tracker.views_note.help",
                                       "Query/JQL and column fields are configured in the Views dashboard.");
        }
    });
    SmatchetPreferencesUiDetail::PrefsSection(d, "tracker.notifications",
                                              [&] { DrawTrackerNotificationsSectionBody(d); });
}

void SmatchetUI::drawPreferencesUserInfoTab(UiDrawSession& d) {
    SmatchetPreferencesUiDetail::PrefsSection(d, "connections.activity", [&] { DrawUserInfoFeedSettings(d); });
}

#if defined(SMATCHET_WITH_MCP)
namespace {

// Offers a random token while the field is empty, and says when the typed one does not open the LAN bind.
void DrawMcpTokenAdvice(UiDrawSession& d, bool tokenEditing) {
    if (d.mcpAuthTokenBuf[0] == '\0') {
        if (ImGui::Button("Generate")) {
            std::snprintf(d.mcpAuthTokenBuf, sizeof(d.mcpAuthTokenBuf), "%s", smatchet::SecureRandomHex(32).c_str());
        }
        ImGui::SetItemTooltip(
            "Fills in a random token that cannot be guessed. Use Show to read it for your MCP client.");
    } else if (!tokenEditing && smatchet::mcp_ui::LanTokenTooShort(d.mcpAllowRemote, d.mcpAuthTokenBuf)) {
        ImGui::TextWrapped("This token is too short for the LAN: other machines are refused. Clear the field to "
                           "generate one.");
    }
}

// MCP-server section body (immediate-save semantics — the dirty-diff block below writes cfg +
// syncs the plugin host as soon as a checkbox changes; the two typed fields wait until they are
// no longer being edited, #2110). Split out of the old Integrations tab so the PrefsSection
// lambda stays a one-liner.
void DrawMcpSectionBody(AppController& app, UiDrawSession& d) {
    // A field that still holds keyboard focus is mid-edit: its buffer holds a PREFIX ("a",
    // "as", ...), not a value. The commit block below acts on the buffers the same frame they
    // change, and a commit drives a full MCP plugin restart — socket teardown + rebind — so an
    // ungated prefix means one restart per character typed (#2110). Default false: a widget the
    // settings filter hid was never submitted, so it has no item state to read.
    bool portEditing = false;
    bool tokenEditing = false;

    // No title/Separator here — PrefsSection already drew the section header.
    if (d.prefsFilter.ShowSetting("connections.mcp.enabled")) {
        ImGui::Checkbox("Enable MCP server", &d.mcpEnabled);
    }
    if (d.prefsFilter.ShowSetting("connections.mcp.port")) {
        ImGui::InputInt(SmatchetPreferencesUiDetail::PhoneFieldLabel("MCP Port", 0.0f).c_str(), &d.mcpPort);
        // Safe at the call site: InputInt wraps its input + step buttons in a group, and
        // EndGroup() copies a contained ActiveId onto the group so IsItemActive() sees it.
        portEditing = ImGui::IsItemActive();
        if (d.mcpPort < 1) {
            d.mcpPort = 1;
        }
        if (d.mcpPort > 65535) {
            d.mcpPort = 65535;
        }
    }
    if (d.prefsFilter.ShowSetting("connections.mcp.allow_remote")) {
        ImGui::Checkbox("Bind on all interfaces (LAN)", &d.mcpAllowRemote);
        ImGui::SetItemTooltip("Off: localhost only. On: binds 0.0.0.0.");
        ImGui::SameLine();
        SmatchetHelpMarker::Render("prefs.integrations.mcp_bind.help",
                                   "When off, MCP listens on localhost only (127.0.0.1). When on, it binds "
                                   "0.0.0.0 — reachable on your network. Set an auth token below if you enable "
                                   "this.");
    }
    if (d.prefsFilter.ShowSetting("connections.mcp.auth_token")) {
        // Reported by the widget, not sampled here: it is compound, so the last submitted item
        // at this point is its Show/Hide button or char-count label, not the input.
        const std::string tokenLabel = SmatchetPreferencesUiDetail::PhoneFieldLabel(
            "MCP auth token (optional)", SmatchetPreferencesUiDetail::SecretFieldTrailingWidth() +
                                             ImGui::CalcTextSize("(?)").x + ImGui::GetStyle().ItemSpacing.x);
        SmatchetSecretInputText(tokenLabel.c_str(), d.mcpAuthTokenBuf, sizeof(d.mcpAuthTokenBuf), &tokenEditing);
        ImGui::SameLine();
        SmatchetHelpMarker::Render("prefs.integrations.mcp_token.help",
                                   "Clients must send this value in the X-Smatchet-Token header. Without a token the "
                                   "server answers nobody, unless mcp_require_token_on_loopback is off. Other machines "
                                   "need a token of at least 16 characters.");
        DrawMcpTokenAdvice(d, tokenEditing);
    }
    if (d.prefsFilter.ShowSetting("connections.mcp.allow_lua")) {
        ImGui::Checkbox("Allow MCP run_lua tool (dangerous)", &d.mcpAllowLuaExecution);
        ImGui::SetItemTooltip("Lets MCP clients execute Lua. Off by default.");
        ImGui::SameLine();
        SmatchetHelpMarker::Render("prefs.integrations.mcp_lua.help",
                                   "Off by default. When enabled, MCP clients can execute Lua snippets or "
                                   "Scripts/*.lua via the built-in run_lua tool.");
    }
    {
        // Checkboxes are one event per change and need no gate. Both the comparison AND the
        // assignment are gated per typed field — gating only the comparison would still flush a
        // half-typed token into the config the moment some other field tripped the diff.
        const std::string tokenBufStr(d.mcpAuthTokenBuf);
        const bool portCommittable = !portEditing;
        const bool tokenCommittable = !tokenEditing;
        const bool dirty = (d.mcpEnabled != d.cfg.McpEnabled) || (portCommittable && d.mcpPort != d.cfg.McpPort) ||
                           (tokenCommittable && d.mcpAllowRemote != d.cfg.McpAllowRemote) ||
                           (d.mcpAllowLuaExecution != d.cfg.McpAllowLuaExecution) ||
                           (tokenCommittable && tokenBufStr != d.cfg.McpAuthToken);
        if (dirty) {
            const std::vector<std::string> edited = EditedMcpRestartConfigKeys(d, portCommittable, tokenCommittable);
            d.cfg.McpEnabled = d.mcpEnabled;
            if (portCommittable) {
                d.cfg.McpPort = d.mcpPort;
            }
            d.cfg.McpAllowLuaExecution = d.mcpAllowLuaExecution;
            if (tokenCommittable) { // the bind and its token change together
                d.cfg.McpAllowRemote = d.mcpAllowRemote;
                d.cfg.McpAuthToken = tokenBufStr;
            }
            ConfigManager::ChooseConfigKeys(d.cfg, edited);
            MarkPrefsDirty(d);
            LOG_INFO("Preferences: MCP settings saved (McpEnabled=%d port=%d)", static_cast<int>(d.cfg.McpEnabled),
                     d.cfg.McpPort);
            app.AppendMcpActivity("MCP: settings saved to disk; syncing plugin host.");
            ::PluginHost* ph = app.RuntimePluginHost();
            if (ph != nullptr) {
                ph->SyncMcpPluginWithConfig(app, d.cfg);
            } else {
                app.AppendMcpActivity("MCP: no runtime plugin host — restart app to load MCP plugin.");
            }
            d.mcpPrefsSavedHintUntil = std::chrono::steady_clock::now() + std::chrono::milliseconds(2500);
        }
    }
    // Saved-hint + the two trailing notes are status chrome, not settings.
    if (d.prefsFilter.Active()) {
        return;
    }
    if (std::chrono::steady_clock::now() < d.mcpPrefsSavedHintUntil) {
        ImGui::TextColored(ImVec4(0.45f, 0.95f, 0.55f, 1.0f), "MCP settings saved to disk.");
        if (app.RuntimePluginHost() != nullptr) {
            ImGui::TextColored(ImVec4(0.55f, 0.78f, 1.0f, 1.0f),
                               "MCP server start/stop applied for this session (standalone / embedded host).");
        }
    }
    ImGui::TextDisabled(
        "MCP settings save when changed. With a running app host, the MCP server starts or stops immediately; "
        "otherwise restart the app once.");
    ImGui::Spacing();
    ImGui::TextDisabled(
        "Runtime status, endpoints, and action log: Automation -> Agent Bridge (MCP)... (separate window).");
}

} // namespace

void SmatchetUI::drawPreferencesIntegrationsTab(AppController& app, UiDrawSession& d) {
    SmatchetPreferencesUiDetail::PrefsSection(d, "connections.mcp", [&] { DrawMcpSectionBody(app, d); });
}
#endif

namespace {

// Parse a comma-separated "inherit fields from last row" buffer into `out` (dropping empties and
// the implicit "summary"), fall back to the default set when empty, and canonicalize the buffer
// back to the joined form. Collapses the three identical Jira/Plane/GitHub blocks that previously
// inlined this in onPreferencesSaveAndSync (over-100-line decomposition); behaviour-identical.
void ApplyInheritFieldsBuf(std::string& buf, std::vector<std::string>& out) {
    std::vector<std::string> parsedInherit = ParseCsv(buf);
    out.clear();
    for (const auto& s : parsedInherit) {
        if (!s.empty() && s != "summary") {
            out.push_back(s);
        }
    }
    if (out.empty()) {
        out = IssueDraftHelpers::DefaultNewIssueInheritFieldIds();
    }
    buf = JoinCsv(out);
}

} // namespace

void SmatchetUI::onPreferencesSaveAndSync(AppController& app, UiDrawSession& d) {
    // Read before the buffers are copied over cfg: afterwards the two always match. Only a tracker
    // change (or the first-run unlock below) needs the catalog refetch and the backend re-sync; a
    // save that only touched MCP, the Assistant or the inherit lists writes the config and stops.
    const bool trackerChanged = TrackerPrefsFieldsDiffer(d);
    const bool connectionEdited =
        d.trackerConnectionTouched || TrackerConnectionBuffers(d) != d.trackerConnectionLoaded;
    const std::size_t submittedExtras = d.extraJiraRows.size();
    const bool extraRefused = std::any_of(d.extraJiraRows.begin(), d.extraJiraRows.end(), JiraSiteRefused);
    const std::string previousJiraSiteKey = smatchet::cache_keys::ActiveJiraSiteCacheKey(d.cfg);
    const std::string previousLinearSiteKey = smatchet::cache_keys::ResolvePaneCacheKey(d.cfg, "Linear");
    CopyTrackerBuffersToConfig(d, d.cfg);
    smatchet::jira_backends::ApplyActiveLiveFields(d.cfg);
    FollowLinearUser(app, d); // before the notices below, which are for the new user
    const bool siteChanged = smatchet::cache_keys::ActiveJiraSiteCacheKey(d.cfg) != previousJiraSiteKey ||
                             smatchet::cache_keys::ResolvePaneCacheKey(d.cfg, "Linear") != previousLinearSiteKey;
    const std::size_t acceptedExtras = d.cfg.JiraBackends.size() > 0 ? d.cfg.JiraBackends.size() - 1 : 0;
    const std::string firstDomain = d.cfg.JiraBackends.empty() ? d.cfg.Domain : d.cfg.JiraBackends[0].Domain;
    const std::string firstEmail = d.cfg.JiraBackends.empty() ? d.cfg.Email : d.cfg.JiraBackends[0].Email;
    const std::string firstToken = d.cfg.JiraBackends.empty() ? d.cfg.ApiToken : d.cfg.JiraBackends[0].ApiToken;
    CopyStringToBuffer(d.domainBuf, firstDomain);
    CopyStringToBuffer(d.emailBuf, firstEmail);
    CopyStringToBuffer(d.tokenBuf, firstToken);
    d.trackerConnectionTouched = false; // the saved connection is the new baseline
    d.trackerConnectionLoaded = TrackerConnectionBuffers(d);
    d.trackerConnectionLastFrame = d.trackerConnectionLoaded;
    d.extraJiraRows.clear();
    for (std::size_t i = 1; i < d.cfg.JiraBackends.size(); ++i) {
        UiDrawSession::JiraBackendEditRow row;
        CopyStringToBuffer(row.domain, d.cfg.JiraBackends[i].Domain);
        CopyStringToBuffer(row.email, d.cfg.JiraBackends[i].Email);
        CopyStringToBuffer(row.token, d.cfg.JiraBackends[i].ApiToken);
        row.originalDomain = d.cfg.JiraBackends[i].Domain;
        d.extraJiraRows.push_back(row);
    }
    if (extraRefused || acceptedExtras < submittedExtras) {
        SmatchetToastManager::Instance().Push(
            SmatchetLocalization::T("toast.jira_extra_rejected", "Jira site not saved"),
            SmatchetLocalization::T("toast.jira_extra_rejected.body",
                                    "Empty, invalid or duplicate extra Jira domains were not saved."),
            ToastType::Warning, 2500);
    }
    // First-run unlock: clear read-only AND latch reachability ONLY when the credentials being
    // saved are byte-for-byte the ones a "Test connection" probe returned AuthenticatedReachable
    // for this session. An empty pin means nothing was verified (or the window was reopened), so
    // read-only stands. The two flags move as a pair inside the pure helper so bucket-A covers
    // the pairing. The helper also CONSUMES the pin on the firing edge (hence the non-const ref),
    // so a read-only mode the user re-enables later in this same Preferences session survives the
    // next save instead of being reverted by the stale verdict. This is an ADDED clear — Save &
    // Sync never touched ReadOnlyMode before; see the plan's § Deviations.
    const bool unlocked = TrackerSetupPure::ApplyVerifiedSaveUnlock(d.cfg, d.trackerPrefsTestVerifiedFingerprint);
    if (unlocked) {
        LOG_INFO("First-run setup: saved credentials match the verified probe — read-only mode cleared, "
                 "backend reachability latched.");
    }
    ApplyInheritFieldsBuf(d.newIssueInheritFieldsBuf, d.cfg.NewIssueInheritFieldIds);
    ApplyInheritFieldsBuf(d.newIssueInheritFieldsPlaneBuf, d.cfg.NewIssueInheritFieldIdsPlane);
    ApplyInheritFieldsBuf(d.newIssueInheritFieldsGitHubBuf, d.cfg.NewIssueInheritFieldIdsGitHub);
    ApplyInheritFieldsBuf(d.newIssueInheritFieldsLinearBuf, d.cfg.NewIssueInheritFieldIdsLinear);
#if defined(SMATCHET_WITH_MCP)
    const std::vector<std::string> mcpEdited =
        EditedMcpRestartConfigKeys(d, /*portCommittable=*/true, /*tokenCommittable=*/true);
    d.cfg.McpEnabled = d.mcpEnabled;
    d.cfg.McpPort = d.mcpPort;
    d.cfg.McpAllowRemote = d.mcpAllowRemote;
    d.cfg.McpAllowLuaExecution = d.mcpAllowLuaExecution;
    d.cfg.McpAuthToken = d.mcpAuthTokenBuf;
    ConfigManager::ChooseConfigKeys(d.cfg, mcpEdited);
#endif
    if (connectionEdited) {
        ConfigManager::ChooseConfigKeys(d.cfg, TrackerRestartConfigKeys());
    }

    MarkPrefsDirty(d);
#if defined(SMATCHET_WITH_MCP)
    app.AppendMcpActivity("MCP: Save & Sync wrote MCP fields; syncing plugin host.");
    if (::PluginHost* ph = app.RuntimePluginHost()) {
        ph->SyncMcpPluginWithConfig(app, d.cfg);
    } else {
        app.AppendMcpActivity("MCP: no runtime plugin host — restart app to load MCP plugin.");
    }
#endif
    const bool resync = trackerChanged || unlocked;
    SmatchetToastManager::Instance().Push(
        SmatchetLocalization::T("toast.prefs_saved", "Settings saved"),
        resync ? SmatchetLocalization::T("toast.prefs_saved.syncing", "Syncing issues with the new tracker settings.")
               : std::string(),
        ToastType::Success, 2000);
    if (!resync) {
        return;
    }
    // Diagnostic only, but a support log naming the wrong backend is worse than none.
    const int savedBackendKind = smatchet::tracker::BackendIndexFromType(d.cfg.TrackerType);
    if (savedBackendKind == smatchet::tracker::kBackendPlane) {
        LOG_INFO("Updated tracker config (Plane). URL='%s', Workspace='%s' (project is per-operation)",
                 d.cfg.PlaneUrl.c_str(), d.cfg.PlaneWorkspaceSlug.c_str());
    } else if (savedBackendKind == smatchet::tracker::kBackendGitHub) {
        LOG_INFO("Updated tracker config (GitHub). BaseUrl='%s' Owner='%s' Repo='%s' (PAT length=%zu)",
                 d.cfg.GitHubBaseUrl.c_str(), d.cfg.GitHubOwner.c_str(), d.cfg.GitHubRepo.c_str(),
                 d.cfg.GitHubPat.size());
    } else if (savedBackendKind == smatchet::tracker::kBackendLinear) {
        LOG_INFO("Updated tracker config (Linear). BaseUrl='%s' TeamKey='%s' TeamId='%s' (API key length=%zu)",
                 d.cfg.LinearBaseUrl.c_str(), d.cfg.LinearTeamKey.c_str(), d.cfg.LinearTeamId.c_str(),
                 d.cfg.LinearApiKey.size());
    } else {
        LOG_INFO("Updated tracker config (Jira). Domain='%s', Email='%s'", d.cfg.Domain.c_str(),
                 smatchet::logging::pure::MaskEmailForLog(d.cfg.Email).c_str());
    }
    d.triggerCatalogRefetch = true;
    const std::string oldBackend = d.lastViewsBackendKey; // session-level (review HIGH-4)
    if (oldBackend != ConfigManager::NormalizeViewsBackendKey(d.cfg.TrackerType)) {
        SmatchetViewsDashboardUiDetail::DropUnsavedQuery(app, d, ViewState); // before the store moves to that backend
    }
    ViewState.EnsureLoaded(d.cfg);
    const std::string newBackend = ConfigManager::NormalizeViewsBackendKey(d.cfg.TrackerType);
    if (oldBackend != newBackend) {
        // In memory only: an empty SetFieldCatalog would also overwrite the offline snapshot. An in-flight
        // catalog fetch is left to finish (its result fails the backend-key guard and re-triggers the
        // fetch); restarting over it would block this frame on the old std::async future.
        app.ClearFieldCatalogInMemory();
        d.fieldCatalogWarning.clear();
        d.lastViewsBackendKey = newBackend;
        const ViewDefinition* activeView = ViewState.GetActiveView();
        if (activeView) {
            d.cfg.JqlQuery = activeView->Jql;
            d.cfg.SelectedFields = activeView->Fields;
        }
    }
    if (siteChanged) {
        // Removing the active extra site, or editing the active site's host or account, moves the active Jira site.
        // Jira lookups that take no configuration read the saved one, so persist before any pane syncs (the debounced
        // save would leave them on the previous site for a while), as switchActiveJiraSite does (#2446).
        // A Linear API key is asked for its account by workers that read the saved settings (#3421).
        LOG_INFO("Preferences: active Jira or Linear site changed on save; saving now and syncing its panes (#2446)");
        ConfigManager::Save(d.cfg);
    }
    app.SyncWithBackend(&d.cfg, &ViewState.GetStore());
    if (siteChanged) {
        // The focused pane was just synced; every other Jira or Linear pane still on the previous site syncs again on
        // this one.
        app.ResyncPanesOffActiveSite(d.cfg, /*skipFocused=*/true);
    }
}

namespace {

// The global settings search box, drawn above the nav rail. The query drives
// PreferencesFilter, which hides non-matching widgets in place across every
// category — no jump chips, no minimum query length: the descriptor table is the
// index, so a one-character query narrows rather than lighting up whole tabs.
// Split in two around the caller's Update() + dynamic-match fold: the input half
// only edits the buffer, the readout half reports the resulting MatchCount().
// Nothing between them emits ImGui, so the readout's SameLine still attaches to
// the clear button.
// Returns true on the frame Enter was pressed in the box (the caller then sends the caret to the first
// matching setting). Keys:
// - `preferences.search.focus` (Ctrl+Shift+, by default) puts the caret here, ahead of the open-edge pick.
// - Esc clears the query and leaves the box. ImGui's nav cancel runs in NewFrame and has usually taken the
//   caret out already on the Esc frame, so the box counts as the Esc target when it held the caret this
//   frame or the last one. A box that lost the caret that way writes its edited text back when it next
//   draws, from ImGui's saved copy of the deactivated field; dropping that copy keeps the clear.
bool DrawPrefsSearchBoxInput(UiDrawSession& d) {
    if (smatchet::ui::ShortcutFilterFocusPending()) {
        s_prefsOpenFocus = PrefsOpenFocus{}; // the shortcut filter wins over this open's own focus pick
    }
    if (s_prefsSearchFocusRequestFrame >= 0) {
        if (ImGui::GetFrameCount() - s_prefsSearchFocusRequestFrame > kPrefsSearchFocusFrames) {
            s_prefsSearchFocusRequestFrame = -1; // the window never came up for it
        } else if (!ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopup)) {
            s_prefsSearchFocusRequestFrame = -1;
            s_prefsOpenFocus.searchBox = true;
            // The search box wins over this open's credential-field pick, which would draw later this frame.
            s_prefsOpenFocus.credentialBuf = nullptr;
            s_prefsOpenFocus.awaitingTarget = false;
        }
    }
    if (s_prefsOpenFocus.searchBox) {
        // The window just opened and there is no blank credential to fill, or the search was asked for:
        // start in the search box, so typing narrows the settings straight away.
        ImGui::SetKeyboardFocusHere();
        s_prefsOpenFocus.searchBox = false;
    }
    SmatchetInput::ClearSearchOnEscape(s_prefsSearchInputId, d.prefsSearch);
    // The placeholder names the bound key, read live so a rebind shows on the next frame.
    std::string hint = SmatchetLocalization::T("prefs.search.hint", "Search settings...");
    const std::string boundKey =
        smatchet::ui::ShownKeys(BoundHotkeyDisplay(d.cfg.Keybindings.Bindings, "preferences.search.focus"));
    if (!boundKey.empty()) {
        hint += " (" + boundKey + ")";
    }
    if (d.effectiveUiMode == EffectiveUiMode::Mobile) {
        // The phone's row holds nothing else: the box takes it, less the cross that clears a query.
        ImGui::SetNextItemWidth(d.prefsSearch.empty() ? -FLT_MIN : -ImGui::GetFrameHeight());
    } else {
        ImGui::SetNextItemWidth(280.0f);
    }
    const bool enter = SmatchetInput::GrowingTextWithHint("##PrefsSearch", hint.c_str(), d.prefsSearch,
                                                          ImGuiInputTextFlags_EnterReturnsTrue);
    s_prefsSearchInputId = ImGui::GetItemID();
    const bool hasQuery = !d.prefsSearch.empty();
    if (hasQuery) {
        // Clear button, drawn before the caller's Update() so the cleared buffer
        // takes effect this same frame rather than leaving one stale filtered
        // frame behind.
        ImGui::SameLine();
        if (ImGui::SmallButton("x###PrefsSearchClear")) {
            d.prefsSearch.clear();
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("%s", SmatchetLocalization::T("prefs.search.clear", "Clear search"));
        }
    }
    return enter && hasQuery;
}

// The "showing N / M" readout. Drawn after the caller folded in the dynamic
// (descriptor-less) matches, so a query that only hits a keybinding row reports
// a count instead of "No settings match."
void DrawPrefsSearchReadout(UiDrawSession& d) {
    if (!d.prefsFilter.Active()) {
        return;
    }
    ImGui::SameLine();
    const std::size_t matches = d.prefsFilter.MatchCount();
    if (matches == 0) {
        ImGui::TextDisabled("%s", SmatchetLocalization::T("prefs.search.no_match", "No settings match."));
        return;
    }
    // Built with snprintf rather than passed as a format string: the localized
    // TextDisabled routes its fmt argument through TranslateSourceAsFormat, so a
    // translated fragment must never carry the %d placeholders itself.
    char readout[96];
    std::snprintf(readout, sizeof(readout), "%s %d / %d", SmatchetLocalization::T("prefs.search.showing", "showing"),
                  static_cast<int>(matches), static_cast<int>(d.prefsFilter.TotalCount()));
    ImGui::TextDisabled("%s", readout);
}

/// SmatchetPrefsSchema category id for a category — the key a plugin's
/// IPluginPreferencesPage::PreferencesCategoryId() matches against. Indexed by the enumerator value, so
/// the table follows the enum's declaration order (pinned below).
const char* PreferencesCategorySchemaId(PreferencesCategory category) {
    static const char* const kIds[] = {"tracker",  "general", "appearance", "connections",
                                       "ai_voice", "editing", "shortcuts",  "annotate"};
    static_assert(static_cast<std::size_t>(PreferencesCategory::Tracker) == 0 &&
                      static_cast<std::size_t>(PreferencesCategory::AiVoice) == 4 &&
                      static_cast<std::size_t>(PreferencesCategory::Annotate) == 7,
                  "kIds follows the PreferencesCategory declaration order");
    const std::size_t index = static_cast<std::size_t>(category);
    return index < sizeof(kIds) / sizeof(kIds[0]) ? kIds[index] : "";
}

} // namespace

/// The right-pane body for the selected category. Runs inside the caller's
/// "PrefsBody" child; feature-gated categories draw nothing in a feature-OFF
/// build (the nav rail never offers them, so this is a stale-selection guard).
void SmatchetUI::drawPreferencesCategoryBody(AppController& app, UiDrawSession& d) {
    switch (d.preferencesCategory) {
    case PreferencesCategory::General:
        DrawGeneralPreferencesTab(app, app, d);
        break;
    case PreferencesCategory::Appearance:
        DrawAppearancePreferencesTab(d);
        break;
    case PreferencesCategory::Tracker:
        drawPreferencesTrackerTab(app, d);
        break;
    case PreferencesCategory::Connections:
        drawPreferencesConnectionsTab(app, d);
        break;
    case PreferencesCategory::AiVoice:
        // Two features, one category: the Assistant half compiles out with SMATCHET_WITH_AI, and
        // the Whisper half arrives as a plugin page (drawn after this switch). The nav rail hides
        // the category only when both features are off.
#if defined(SMATCHET_WITH_AI)
        DrawAssistantPreferencesTab(app, d);
#endif
        break;
    case PreferencesCategory::Editing:
        DrawEditingPreferencesTab(d, preferencesState_.templateFlags);
#if defined(SMATCHET_EMBEDDED_IN_UNREAL)
        // Engine-context prefill toggles for the quick-create popup — only meaningful
        // where a host engine pushes context snapshots (the Unreal-embedded build).
        DrawQuickCreatePreferencesTab(d);
#endif
        break;
    case PreferencesCategory::Shortcuts:
        DrawKeybindingsPreferencesTab(*this, app, d);
        break;
    case PreferencesCategory::Annotate:
        drawPreferencesAnnotateTab(app, d);
        break;
    }
    // Plugin-contributed pages draw after the core sections of the selected category. A null host
    // (no plugin host wired) means no plugin pages.
    if (::PluginHost* ph = app.RuntimePluginHost()) {
        ph->DrawPreferencesPages(app, d, PreferencesCategorySchemaId(d.preferencesCategory));
    }
}

/// Connections: MCP server, the Perforce executables/commands that used to sit in the
/// Annotate tab, and the activity-feed sources from the old User Info tab.
void SmatchetUI::drawPreferencesConnectionsTab(AppController& app, UiDrawSession& d) {
#if defined(SMATCHET_WITH_MCP)
    drawPreferencesIntegrationsTab(app, d);
#endif
    SmatchetPreferencesUiDetail::PrefsSection(d, "connections.perforce", [&] {
        // #82: the executable rows check the path on a worker, and Browse opens the native picker where
        // this host has one.
        AnnotatePrefsHost host;
        host.threading = &app;
        if (d.openFileDialogAvailable) {
            AppController* appPtr = &app;
            host.pickFile = [appPtr](const std::string& startDir, std::function<void(std::vector<std::string>)> done) {
                appPtr->RequestOpenFilePaths(false, startDir, std::move(done));
            };
        }
        DrawAnnotatePrefsSectionForwarded(AnnotateAnalysisUi::AnnotatePrefsSection::Perforce, *app.GetAvailableFields(),
                                          app, d.prefsFilter, host);
    });
    drawPreferencesUserInfoTab(d);
}

/// Annotate: what stayed behind after the Perforce block moved to Connections.
void SmatchetUI::drawPreferencesAnnotateTab(AppController& app, UiDrawSession& d) {
    const std::shared_ptr<const std::vector<TrackerField>> availableFields = app.GetAvailableFields();
    SmatchetPreferencesUiDetail::PrefsSection(d, "annotate.analysis", [&] {
        DrawAnnotatePrefsSectionForwarded(AnnotateAnalysisUi::AnnotatePrefsSection::Analysis, *availableFields, app,
                                          d.prefsFilter);
    });
    SmatchetPreferencesUiDetail::PrefsSection(d, "annotate.field_mapping", [&] {
        DrawAnnotatePrefsSectionForwarded(AnnotateAnalysisUi::AnnotatePrefsSection::FieldMapping, *availableFields, app,
                                          d.prefsFilter);
    });
    SmatchetPreferencesUiDetail::PrefsSection(d, "annotate.colors", [&] {
        DrawAnnotatePrefsSectionForwarded(AnnotateAnalysisUi::AnnotatePrefsSection::Colors, *availableFields, app,
                                          d.prefsFilter);
    });
}

void SmatchetUI::drawPreferencesWindow(AppController& app, UiDrawSession& d, bool embedded) {
    // embedded (dual-ui slice 4): mobile Settings page draws the body directly into the page
    // child; skip the show-gate + beginPreferencesWindow/End chrome. Desktop path below is
    // byte-identical to the pre-slice-4 flow.
    NotePrefsOpenIntent(d, embedded);
    s_phoneFieldLayout = embedded;
    if (!embedded) {
        if (!d.showPreferences) {
            // P2-H3: the Tracker tab is buffer-staged (unlike the mostly-autosaving
            // sibling tabs), so closing with unsaved credential edits would silently
            // discard them. Reopen and route the decision through the guard modal. The
            // same gate covers an MCP field the section could not commit (#2133) and the
            // Assistant's staged working copy.
            if (PrefsHaveUncommittedEdits(d)) {
                d.showPreferences = true;
                d.prefsTrackerCloseGuardOpen = true;
            } else {
                resetPreferencesWindowState(d);
                return;
            }
        }

        if (!beginPreferencesWindow(d)) {
            return;
        }
    }

    const bool openEdge = !d.preferencesBuffersLoaded;
    loadPreferencesBuffers(d);
    UpdatePrefsOpenFocus(d, openEdge);

    const bool searchEnter = DrawPrefsSearchBoxInput(d);
    d.prefsFilter.Update(d.prefsSearch.c_str(), d.cfg.UiLanguage);
    if (searchEnter) {
        // Enter in the search box: the caret goes to the first setting the query matches, drawn below.
        d.prefsFilter.RequestFocusOnFirstMatch(&FocusNextPrefsItem);
    }

    // The keybindings rows are dynamic and carry no descriptors, so the schema-driven
    // filter cannot see a command-name query. Fold the answer back in here — after
    // Update(), before anything reads the result — so the match readout, the rail's
    // enabled state, the auto-switch target and the section's own visibility all agree
    // on the same frame. The scan itself only reruns on the edges that can change its
    // answer (filter recompute, binding mutation); between edges the cached bool is
    // reused, and re-adding the dynamic match is an idempotent no-op.
    // prefsKeybindRowsMatchDirty is armed only by the Preferences keybindings editor, but
    // the binding table is also mutated by the toolbar / command-palette quick-bind, which
    // calls MarkKeybindingsDirty() and nothing else. Fold that single source of truth in
    // here rather than teaching every mutation site about this cache.
    SmatchetPreferencesUiDetail::TakeKeybindMatchCacheRevisionEdge(
        KeybindingRevision(), d.prefsKeybindRowsMatchRevision, d.prefsKeybindRowsMatchDirty);
    if (d.prefsFilter.MatchesRecomputedThisUpdate() || d.prefsKeybindRowsMatchDirty) {
        if (d.prefsKeybindRowsMatchDirty && !d.prefsFilter.MatchesRecomputedThisUpdate()) {
            // Binding mutation without a query/language edit: Update() skipped its
            // recompute, so a previously injected dynamic match would survive even
            // if the mutation removed the last matching row (e.g. its hotkey was
            // just cleared). Rebuild the base match set first; the scan below
            // re-injects the dynamic match only if a row still matches.
            d.prefsFilter.RecomputeMatchesNow();
        }
        d.prefsKeybindRowsMatchQuery = SmatchetPreferencesUiDetail::AnyKeybindingRowMatchesQuery(app, d);
        d.prefsKeybindRowsMatchDirty = false;
    }
    if (d.prefsKeybindRowsMatchQuery) {
        d.prefsFilter.AddDynamicMatch("shortcuts.keyboard.bindings");
    }
    DrawPrefsSearchReadout(d);

    // Dirty markers for the nav labels (the old dirty-tab "*"). Computed here because
    // TrackerPrefsFieldsDiffer lives in this TU's anonymous namespace and the assistant
    // diff helper is AI-gated.
    const bool trackerDirty = TrackerPageDirty(d);
    const bool assistantDirty = AssistantPrefsDirty(d);

    // Ctrl+S saves everything the window is holding, whichever page is showing. The field being
    // typed in is committed first, the way clicking Save & Sync would commit it: the save
    // normalizes the buffers, and a still-active input would write its own text back over them.
    // The save itself waits until the body below has drawn, so that field's own on-commit
    // handling runs before its buffer is read.
    const bool saveShortcut = PrefsSaveShortcutPressed(d);
    if (saveShortcut) {
        ImGui::ClearActiveID();
    }

    const float bodyHeight = ImGui::GetContentRegionAvail().y;
    d.prefsNavCombo = SmatchetPreferencesUiDetail::ResolvePrefsNavUseCombo(embedded, ImGui::GetContentRegionAvail().x,
                                                                           ImGui::GetFontSize(), d.prefsNavCombo);
    SmatchetPreferencesUiDetail::DrawPrefsNav(*this, app, d, trackerDirty, assistantDirty, bodyHeight);
    // Rail mode: the body sits beside the rail and takes its full height. Combo mode: the combo row
    // sits above the body, so the body takes what is left below it.
    float paneHeight = bodyHeight;
    if (d.prefsNavCombo) {
        paneHeight = ImGui::GetContentRegionAvail().y;
    } else {
        ImGui::SameLine();
    }
    if (ImGui::BeginChild("PrefsBody", ImVec2(0.0f, paneHeight))) {
        static PreferencesCategory s_phoneCategory = PreferencesCategory::General; // UI thread only
        if (embedded && s_phoneCategory != d.preferencesCategory) {
            s_phoneCategory = d.preferencesCategory;
            ImGui::SetScrollY(0.0f); // a page opens at its top, not where the page before it was scrolled to
        }
        ImGui::PushTextWrapPos(embedded ? 0.0f : -1.0f); // a phone line is short: long notes wrap (-1: no wrap)
        drawPreferencesCategoryBody(app, d);
        ImGui::PopTextWrapPos();
        if (embedded && SmatchetHostKeyboardHeight() > 0.0f) {
            ImGui::Dummy(ImVec2(0.0f, SmatchetHostKeyboardHeight())); // the last rows scroll clear of the keyboard
        }
    }
    ImGui::EndChild();
    if (saveShortcut) {
        // Read after the body drew, so the field the chord released has already written its buffer.
        // A field the chord committed may have saved itself already (the autosaved pages mark the
        // config dirty as they commit); say so rather than "Nothing to save".
        if (SmatchetPreferencesUiDetail::PrefsSaveAndSyncHasWork(d)) {
            SavePrefsStagedEdits(*this, app, d);
        } else if (d.prefsDirty) {
            SmatchetToastManager::Instance().Push(SmatchetLocalization::T("toast.prefs_saved", "Settings saved"),
                                                  std::string(), ToastType::Success, 1500);
        } else {
            SmatchetToastManager::Instance().Push(
                SmatchetLocalization::T("toast.prefs_nothing_to_save", "Nothing to save"),
                SmatchetLocalization::T("toast.prefs_nothing_to_save.body",
                                        "Settings save as soon as you change them."),
                ToastType::Info, 1500);
        }
    }
    ApplyVerifiedConnectSave(*this, app, d);
    // The open-focus target is good for one frame: a credential row that did not draw (its
    // section just collapsed, the page changed) must not take the keyboard on some later frame.
    s_prefsOpenFocus.credentialBuf = nullptr;
    if (d.preferencesCategory != PreferencesCategory::Shortcuts) {
        // Preserve the old inactive-BeginTabItem early-return semantics: an armed
        // hotkey capture dies when the page stops drawing.
        SmatchetPreferencesUiDetail::ResetKeybindingsCaptureState();
    }

    // P2-H3 close guard: entered via the close gate above when the window was dismissed
    // with unsaved Tracker, MCP or Assistant edits. Save and Discard both hand the close back to the gate
    // with the dirty state resolved (resetPreferencesWindowState drops the buffers, so
    // the gate's re-check short-circuits instead of reopening the modal forever).
    if (d.prefsTrackerCloseGuardOpen) {
        ImGui::OpenPopup(kPrefsCloseGuardPopup);
        d.prefsTrackerCloseGuardOpen = false;
    }
    // Keys: smatchet::ui::ConfirmFooter. Saving is not destructive, so Enter saves; Esc keeps editing.
    static smatchet::ui::DialogScopeState s_closeGuardDialog;
    if (smatchet::ui::BeginDialog(s_closeGuardDialog, kPrefsCloseGuardPopup, nullptr,
                                  ImGuiWindowFlags_AlwaysAutoResize)) {
        // Name the domain that is actually dirty: the Tracker wording is kept verbatim for the
        // Tracker-only case; an uncommitted MCP field (#2133) and the Assistant's staged edits
        // get their own sentences. `trackerDirty` and `assistantDirty` are the nav-marker values
        // computed above — same frame, same buffers.
        const bool mcpDirty = McpPrefsDirty(d);
        ImGui::TextWrapped("%s", PrefsCloseGuardBodyText(SmatchetPreferencesUiDetail::PickPrefsCloseGuardKind(
                                     trackerDirty, mcpDirty, assistantDirty)));
        ImGui::Spacing();
        const smatchet::dialogkeys::ConfirmPick pick = smatchet::ui::ConfirmFooter(
            s_closeGuardDialog, smatchet::ui::UnsavedChangesFooter("Save & Sync", "Discard", "Keep editing"));
        if (pick == smatchet::dialogkeys::ConfirmPick::Primary) {
            SavePrefsStagedEdits(*this, app, d);
        }
        if (pick == smatchet::dialogkeys::ConfirmPick::Primary ||
            pick == smatchet::dialogkeys::ConfirmPick::Alternate) {
            resetPreferencesWindowState(d);
            d.showPreferences = false;
            ImGui::CloseCurrentPopup();
        }
        smatchet::ui::EndDialog(s_closeGuardDialog);
    }

    s_phoneFieldLayout = false;
    if (!embedded) {
        ImGui::End();
    }
}
