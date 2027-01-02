#pragma once

#include "ConfigManager.h"
#include "SecureClear.h"
#include "StringUtil.h"
#include "Tracker/TrackerInputNormalisePure.h"
#include "Ui/PreferencesSectionChrome.h" // PrefsSectionBegin / PrefsSectionEnd / PrefsSection

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

// Private header for SmatchetPreferencesUi split TUs. Not installed — included only
// by SmatchetPreferencesUi.cpp and its companion _*.cpp files.

class SmatchetUI;
class AppController;
class IAppCommands;        // fan-in Phase 6: keybindings tab takes the narrow registry facet
class IAppTicketMutations; // Scope A: templates tab forwards the field-lookup facet to Annotate prefs
class IAppMeta;            // General tab: update check + quit
class IAppSync;            // General tab: local-cache path, recreate + resync
struct TrackerField;
struct UiDrawSession;
enum class PreferencesCategory : std::uint8_t; // full definition in SmatchetUiSession.h

namespace SmatchetPreferencesUiDetail {

/// Phone layout (the mobile shell's Settings page and its first-run page): a label to the right of its field is cut off
/// on a narrow screen, so this draws `label` above the field and lets the field take the row, less `trailingWidth` for
/// what is drawn after it (by default a help marker). Returns the label to give the field. On the desktop it draws
/// nothing and returns `label`.
std::string PhoneFieldLabel(const char* label, float trailingWidth = -1.0f);
/// True while a phone page draws, where labels sit above their fields.
bool PhoneFieldLayout();
/// On the phone: the next field takes the row, less a button with this label beside it. Desktop: `desktopWidth`
/// (0 = ImGui's own default width).
void NextFieldBesideButton(const char* buttonLabel, float desktopWidth);
/// What a masked field draws after itself on the phone: its Show button and the character count.
float SecretFieldTrailingWidth();
/// The same for a bounded number: its range text and a help marker.
float RangeTrailingWidth(const char* range);

/// True when the live global query hits at least one keybinding row (command
/// label, command id or hotkey). The rows are dynamic and have no descriptors,
/// so the schema-driven filter cannot see them; the caller feeds the answer back
/// via PreferencesFilter::AddDynamicMatch before the nav rail draws. Returns
/// false when the filter is inactive.
bool AnyKeybindingRowMatchesQuery(IAppCommands& app, UiDrawSession& d);

/// Pure width→presentation resolver for the Preferences nav (bucket-A testable).
/// Mobile always uses the combo. Otherwise a ~2.5-em hysteresis band around
/// 30 em stops the rail flickering while the user drags the window edge:
/// below 30 em → combo, above 32.5 em → rail, in between → keep the previous
/// presentation.
inline bool ResolvePrefsNavUseCombo(bool mobileUi, float availWidth, float fontSize, bool prevUseCombo) {
    if (mobileUi) {
        return true;
    }
    if (availWidth < 30.0f * fontSize) {
        return true;
    }
    if (availWidth > 32.5f * fontSize) {
        return false;
    }
    return prevUseCombo;
}

/// Left rail (or narrow-width combo) for the Preferences window. Draws one entry
/// per visible category, updates d.preferencesCategory on click, and appends a
/// dirty "*" to the Tracker / Assistant labels (the old dirty-tab markers — the
/// flags are computed by the caller because the diff helpers live in the main
/// TU / behind SMATCHET_WITH_AI). Defined in SmatchetPreferencesUi_Shell.cpp.
/// The SmatchetUI reference is needed to invoke onPreferencesSaveAndSync on the
/// Save & Sync button click.
void DrawPrefsNav(SmatchetUI& ui, AppController& app, UiDrawSession& d, bool trackerDirty, bool assistantDirty,
                  float bodyHeight);

/// True when Save & Sync has something to do: a staged edit on any page it commits (Tracker
/// credentials and inherit lists, an uncommitted MCP field, the Assistant's working copy), or
/// a verified Test connection pin it would turn into a first-run unlock. False disables both
/// Save & Sync buttons and turns Ctrl+S into a "Nothing to save" note. Defined in
/// SmatchetPreferencesUi.cpp.
bool PrefsSaveAndSyncHasWork(const UiDrawSession& d);
// The Save & Sync action every entry point shares (button, Ctrl+S, close guard): the tracker /
// MCP save plus the Assistant's staged edits.
void SavePrefsStagedEditsForwarded(SmatchetUI& ui, AppController& app, UiDrawSession& d);
/// Body of the mobile shell's first-run page (SmatchetMobileFirstRunUi.cpp): the tracker choice as large
/// buttons, the chosen tracker's sign-in rows with their labels above them, one full-width Connect with its
/// verdict, and "look around first". Reads and writes the Preferences buffers, so the caller loads them first
/// (SmatchetUI::loadPreferencesBuffers). Connect is the Settings > Tracker one: probe, then the verified save.
void DrawTrackerFirstRunSetup(SmatchetUI& ui, AppController& app, UiDrawSession& d);

/// Drop any armed hotkey-capture state in the Keybindings page. Called by the
/// dispatch in drawPreferencesWindow whenever the page is not drawn (category
/// switched away / window closed) — preserves the old inactive-BeginTabItem
/// early-return semantics after the statics moved to file scope. Defined in
/// SmatchetPreferencesUi_Keybindings.cpp.
void ResetKeybindingsCaptureState();

#if defined(SMATCHET_BUILD_UI_TESTS)
/// Bucket-E seam onto the Keyboard Shortcuts page's combo-chip cell (one clickable
/// chip per alternative combo + "+ Add"). The real cell renders inside the docked
/// Preferences window's clipped content region, where ItemClick is unreliable in the
/// headless suite, so the UI test hosts THIS function in a floating replica window —
/// exercising the shipped chip layout rather than a copy of it. `capturingKey` is the
/// caller-owned "which slot holds capture" latch. Defined in
/// SmatchetPreferencesUi_Keybindings.cpp; ui-tests builds only.
/// `table`, when given (and holding `b`), is the binding table the capture-time conflict question
/// (INPUT_UX_AUDIT #78) checks and Replace edits.
bool DrawKeybindingCombosCellForTest(Keybinding& b, const std::string& rowKey, std::string& capturingKey,
                                     std::vector<Keybinding>* table = nullptr);
/// Headings and rows the System shortcuts section has drawn so far; its text lines have no id to look up.
int SystemShortcutLinesDrawnForTest();
#endif

/// The Body box of the comment-template editors (Editing > Quick comments / Annotate
/// comments). It is the shared multiline field, so the first Esc leaves the box and keeps
/// the text. `bodyWidgetId` is the "##..." ImGui id; returns true on a frame the text
/// changed. Its own function so bucket-E can host the real field in a floating window.
/// Defined in SmatchetPreferencesUi_Templates.cpp.
bool DrawCommentTemplateBodyField(const char* bodyWidgetId, std::string& text);

/// Fold a keybindings-revision edge into the Preferences keybinding-row match cache.
/// `seenRevision` is the revision the cached scan last ran against and `dirty` its
/// rescan flag; both are updated in place. Returns true when this call armed a rescan.
/// The flag alone is not enough: it is set only by the Preferences keybindings editor,
/// while `cfg.Keybindings` is ALSO mutated by the toolbar / command-palette quick-bind.
/// Every mutation path goes through SmatchetUI::MarkKeybindingsDirty(), which bumps the
/// revision — so comparing it here is the single invalidation point. Pure (no ImGui, no
/// session type) so the edge semantics are bucket-A testable.
inline bool TakeKeybindMatchCacheRevisionEdge(unsigned int currentRevision, unsigned int& seenRevision, bool& dirty) {
    if (seenRevision == currentRevision) {
        return false;
    }
    seenRevision = currentRevision;
    dirty = true;
    return true;
}

/// Maps the persisted cfg.DateFormatOption string to the Combo index used by the
/// Appearance tab's "Date Format Style" dropdown. Unknown / "compact" → 0. Pure —
/// no ImGui / no session state — so it is bucket-A testable in isolation.
inline int DateFormatOptionToIndex(const std::string& option) {
    if (option == "always_relative") {
        return 1;
    }
    if (option == "absolute_iso") {
        return 2;
    }
    if (option == "absolute_friendly") {
        return 3;
    }
    return 0;
}

/// Inverse of DateFormatOptionToIndex: maps a Combo index back to the persisted
/// cfg.DateFormatOption string. Out-of-range / 0 → "compact". Pure.
inline std::string DateFormatIndexToOption(int index) {
    switch (index) {
    case 1:
        return "always_relative";
    case 2:
        return "absolute_iso";
    case 3:
        return "absolute_friendly";
    default:
        return "compact";
    }
}

/// Trims a secret within its own memory: an assignment would give the block back with the secret still in it.
inline void TrimSecret(std::string& secret) {
    std::string trimmed = TrimCopyAsciiWhitespace(secret);
    smatchet::SecureAssign(secret, trimmed);
    smatchet::SecureClear(trimmed);
}

/// Issue #979 — trim leading/trailing ASCII whitespace from every credential /
/// identity field `onPreferencesSaveAndSync` writes back from the text buffers.
/// A trailing space in the Jira email (observed on a real user config) makes
/// Atlassian reject basic auth with a persistent 401; the same failure class
/// applies to tokens, PATs, URLs, and owner/repo. Pure — no ImGui / no session
/// state — so it is bucket-A testable in isolation.
inline void TrimTrackerCredentialFields(TrackerConfig& cfg) {
    cfg.Domain = TrimCopyAsciiWhitespace(cfg.Domain);
    cfg.Email = TrimCopyAsciiWhitespace(cfg.Email);
    TrimSecret(cfg.ApiToken);
    cfg.PlaneUrl = TrimCopyAsciiWhitespace(cfg.PlaneUrl);
    cfg.PlaneWorkspaceSlug = TrimCopyAsciiWhitespace(cfg.PlaneWorkspaceSlug);
    TrimSecret(cfg.PlaneApiKey);
    cfg.GitHubBaseUrl = TrimCopyAsciiWhitespace(cfg.GitHubBaseUrl);
    TrimSecret(cfg.GitHubPat);
    cfg.GitHubOwner = TrimCopyAsciiWhitespace(cfg.GitHubOwner);
    cfg.GitHubRepo = TrimCopyAsciiWhitespace(cfg.GitHubRepo);
    TrimSecret(cfg.LinearApiKey);
    cfg.LinearBaseUrl = TrimCopyAsciiWhitespace(cfg.LinearBaseUrl);
    cfg.LinearTeamKey = TrimCopyAsciiWhitespace(cfg.LinearTeamKey);
    cfg.LinearTeamId = TrimCopyAsciiWhitespace(cfg.LinearTeamId);
    cfg.LinearWorkspaceUrl = TrimCopyAsciiWhitespace(cfg.LinearWorkspaceUrl);
    for (std::size_t i = 0; i < cfg.JiraBackends.size(); ++i) {
        cfg.JiraBackends[i].Domain = TrimCopyAsciiWhitespace(cfg.JiraBackends[i].Domain);
        cfg.JiraBackends[i].Email = TrimCopyAsciiWhitespace(cfg.JiraBackends[i].Email);
        TrimSecret(cfg.JiraBackends[i].ApiToken);
    }
}

/// A token entered here replaces the one a changed site left unused (TrackerConfig::ApiTokenWithheld), so a later save
/// must not bring that one back. An empty field leaves it stored. Runs after the trim above.
inline void ForgetWithheldTokensReplaced(TrackerConfig& cfg) {
    cfg.ApiTokenWithheld = cfg.ApiTokenWithheld && cfg.ApiToken.empty();
    cfg.PlaneApiKeyWithheld = cfg.PlaneApiKeyWithheld && cfg.PlaneApiKey.empty();
}

/// Audit #80 — what the user pasted into a site field, read the tolerant way: a Jira board URL becomes its host,
/// a Plane app URL its API base plus the workspace, a GitHub repository URL the API base plus owner and repo.
/// Runs after TrimTrackerCredentialFields on save, so a value the user never left the field to rewrite is
/// still stored in the form the base-URL builders expect. A value that does not read stays as typed (trimmed):
/// the field already shows why. Owner, repo and workspace found in a URL only fill a field that is empty.
/// Pure, like the trim above.
inline void NormaliseTrackerSiteFields(TrackerConfig& cfg) {
    using TrackerInputNormalise::NormaliseSiteField;
    using TrackerInputNormalise::SiteField;
    using TrackerInputNormalise::SiteUrlParse;
    const SiteUrlParse domain = NormaliseSiteField(cfg.Domain, SiteField::JiraDomain);
    if (domain.Ok) {
        cfg.Domain = domain.Value;
    }
    for (std::size_t i = 0; i < cfg.JiraBackends.size(); ++i) {
        const SiteUrlParse extra = NormaliseSiteField(cfg.JiraBackends[i].Domain, SiteField::JiraDomain);
        if (extra.Ok) {
            cfg.JiraBackends[i].Domain = extra.Value;
        }
    }
    const SiteUrlParse plane = NormaliseSiteField(cfg.PlaneUrl, SiteField::PlaneUrl);
    if (plane.Ok) {
        cfg.PlaneUrl = plane.Value;
        if (cfg.PlaneWorkspaceSlug.empty()) {
            cfg.PlaneWorkspaceSlug = plane.WorkspaceSlug;
        }
    }
    const SiteUrlParse github = NormaliseSiteField(cfg.GitHubBaseUrl, SiteField::GitHubBaseUrl);
    if (github.Ok) {
        cfg.GitHubBaseUrl = github.Value;
        if (cfg.GitHubOwner.empty()) {
            cfg.GitHubOwner = github.Owner;
        }
        if (cfg.GitHubRepo.empty()) {
            cfg.GitHubRepo = github.Repo;
        }
    }
    const SiteUrlParse owner = NormaliseSiteField(cfg.GitHubOwner, SiteField::GitHubOwner);
    if (owner.Ok) {
        cfg.GitHubOwner = owner.Value;
        if (cfg.GitHubRepo.empty()) {
            cfg.GitHubRepo = owner.Repo;
        }
    }
}

/// The four tracker addresses, each of which SMATCHET_TRACKER_BASE_URL can replace for one run.
struct TrackerAddresses {
    std::string Domain;
    std::string PlaneUrl;
    std::string GitHubBaseUrl;
    std::string LinearBaseUrl;
};
// Of Jira, the first site's: the one the Domain field shows.
inline TrackerAddresses LoadedAddresses(const TrackerConfig& cfg) {
    return {cfg.JiraBackends.empty() ? cfg.Domain : cfg.JiraBackends[0].Domain, cfg.PlaneUrl, cfg.GitHubBaseUrl,
            cfg.LinearBaseUrl};
}

/// NormaliseTrackerSiteFields, except for an address the user did not touch: `typed` still equals `loaded`. For a run
/// with an address from the environment. Rewritten, or split into workspace, owner and repo, it would read as the
/// user's own and be saved (#3073). Pure.
inline void NormaliseTouchedSiteFields(const TrackerAddresses& loaded, const TrackerAddresses& typed,
                                       TrackerConfig& cfg) {
    struct Field {
        std::string TrackerAddresses::* Text;
        std::string TrackerConfig::* Value;
    };
    static const Field kFields[] = {{&TrackerAddresses::Domain, &TrackerConfig::Domain},
                                    {&TrackerAddresses::PlaneUrl, &TrackerConfig::PlaneUrl},
                                    {&TrackerAddresses::GitHubBaseUrl, &TrackerConfig::GitHubBaseUrl},
                                    {&TrackerAddresses::LinearBaseUrl, &TrackerConfig::LinearBaseUrl}};
    for (const Field& f : kFields) {
        if (typed.*f.Text == loaded.*f.Text) {
            (cfg.*f.Value).clear();
        }
    }
    NormaliseTrackerSiteFields(cfg);
    for (const Field& f : kFields) {
        if (typed.*f.Text == loaded.*f.Text) {
            cfg.*f.Value = loaded.*f.Text;
        }
    }
}

/// True when the Jira Domain text means something else than the saved value (#2848). SiteInputText rewrites the text
/// to the bare host once the caret leaves, so a site saved as "https://acme.atlassian.net/" must not read as edited
/// when an edit is typed back. Only the spellings the client itself accepts in a saved value count as the same (an
/// `https://` prefix, trailing slashes, letter case of the host): the client uses the saved text as it is, so a saved
/// page URL replaced by its host is a repair the user has to be able to save. Pure.
inline bool JiraDomainTextDiffers(const std::string& saved, const std::string& typed) {
    if (saved == typed) {
        return false;
    }
    using TrackerInputNormalise::NormaliseSiteField;
    using TrackerInputNormalise::SiteField;
    const TrackerInputNormalise::SiteUrlParse savedSite = NormaliseSiteField(saved, SiteField::JiraDomain);
    const TrackerInputNormalise::SiteUrlParse typedSite = NormaliseSiteField(typed, SiteField::JiraDomain);
    if (!savedSite.Ok || !typedSite.Ok || savedSite.Value != typedSite.Value) {
        return true;
    }
    std::string plain = saved.compare(0, 8, "https://") == 0 ? saved.substr(8) : saved;
    while (!plain.empty() && plain.back() == '/') {
        plain.pop_back();
    }
    return ToLowerAsciiCopy(plain) != ToLowerAsciiCopy(savedSite.Value);
}

#if defined(SMATCHET_WITH_AI)
/// The AI-related `TrackerConfig` fields the Assistant Preferences tab edits.
/// Copies just these from `src` into `dst`, leaving every non-AI field of `dst`
/// untouched. Used to (a) seed the tab's working copy from `cfg` on open /
/// Discard and (b) commit the working copy back into `cfg` on Save. Pure — no
/// ImGui / no session state — so it is bucket-E/-A testable in isolation.
inline void CopyAssistantAiFields(const TrackerConfig& src, TrackerConfig& dst) {
    dst.AiProviderKind = src.AiProviderKind;
    smatchet::SecureAssign(dst.AiApiKey, src.AiApiKey);
    smatchet::SecureAssign(dst.AiAnthropicApiKey, src.AiAnthropicApiKey);
    smatchet::SecureAssign(dst.AiDeepSeekApiKey, src.AiDeepSeekApiKey);
    dst.AiBaseUrl = src.AiBaseUrl;
    dst.AiOllamaBaseUrl = src.AiOllamaBaseUrl;
    dst.AiDeepSeekBaseUrl = src.AiDeepSeekBaseUrl;
    dst.AiModelOpenAi = src.AiModelOpenAi;
    dst.AiModelAnthropic = src.AiModelAnthropic;
    dst.AiModelOllama = src.AiModelOllama;
    dst.AiModelDeepSeek = src.AiModelDeepSeek;
    dst.AiReasoningEffort = src.AiReasoningEffort;
    dst.AiAllowCustomEndpointOpenAi = src.AiAllowCustomEndpointOpenAi;
    dst.AiAllowCustomEndpointAnthropic = src.AiAllowCustomEndpointAnthropic;
    dst.AiAllowCustomEndpointDeepSeek = src.AiAllowCustomEndpointDeepSeek;
    dst.AiAllowCustomEndpointOllama = src.AiAllowCustomEndpointOllama;
    dst.AgentsMdGlobalPath = src.AgentsMdGlobalPath;
    dst.ProjectAgentsMdPath = src.ProjectAgentsMdPath;
    dst.AgentsMdAutoDiscoverProject = src.AgentsMdAutoDiscoverProject;
}

/// True when any AI field the Assistant tab edits differs between `a` and `b`.
/// Drives the `Assistant *` dirty-tab marker + the Save/Discard enable state.
/// Pure — bucket-E/-A testable in isolation.
inline bool AssistantAiFieldsDiffer(const TrackerConfig& a, const TrackerConfig& b) {
    return a.AiProviderKind != b.AiProviderKind || a.AiApiKey != b.AiApiKey ||
           a.AiAnthropicApiKey != b.AiAnthropicApiKey || a.AiDeepSeekApiKey != b.AiDeepSeekApiKey ||
           a.AiBaseUrl != b.AiBaseUrl || a.AiOllamaBaseUrl != b.AiOllamaBaseUrl ||
           a.AiDeepSeekBaseUrl != b.AiDeepSeekBaseUrl || a.AiModelOpenAi != b.AiModelOpenAi ||
           a.AiModelAnthropic != b.AiModelAnthropic || a.AiModelOllama != b.AiModelOllama ||
           a.AiModelDeepSeek != b.AiModelDeepSeek || a.AiReasoningEffort != b.AiReasoningEffort ||
           a.AiAllowCustomEndpointOpenAi != b.AiAllowCustomEndpointOpenAi ||
           a.AiAllowCustomEndpointAnthropic != b.AiAllowCustomEndpointAnthropic ||
           a.AiAllowCustomEndpointDeepSeek != b.AiAllowCustomEndpointDeepSeek ||
           a.AiAllowCustomEndpointOllama != b.AiAllowCustomEndpointOllama ||
           a.AgentsMdGlobalPath != b.AgentsMdGlobalPath || a.ProjectAgentsMdPath != b.ProjectAgentsMdPath ||
           a.AgentsMdAutoDiscoverProject != b.AgentsMdAutoDiscoverProject;
}

/// True when the Assistant settings hold staged edits the in-tab Save has not committed. `seeded`
/// is UiDrawSession::assistantPrefsWorkingSeeded: until the tab has drawn once this open session
/// the working copy is a default-constructed TrackerConfig, which differs from any real cfg, so an
/// unseeded copy must read clean. Drives the close gate (a close with staged edits routes through
/// the guard modal rather than discarding them) and the nav marker. Pure — bucket-A testable.
inline bool AssistantPrefsWorkingCopyDirty(bool seeded, const TrackerConfig& working, const TrackerConfig& cfg) {
    return seeded && AssistantAiFieldsDiffer(working, cfg);
}

/// #1706 — reset the Assistant-tab seed latches when the Preferences window
/// closes (Discard-on-close). Clearing `workingSeeded` makes the working COPY
/// re-seed from cfg on reopen; setting `forceReseed` makes SeedAssistantBuffers
/// overwrite the function-static InputText buffers (s_bufs) from that reverted
/// copy — WITHOUT it, s_bufs.aiBufsSeeded/agentsBufsSeeded persist across close
/// and the fields keep displaying the discarded edit text. Both latches must move
/// together (the explicit Discard button — DiscardAssistantWorking — sets the
/// same `forceReseed`); operates on the two bools so it stays pure + bucket-A
/// testable in isolation (no UiDrawSession dependency).
inline void ResetAssistantPrefsSeedLatchesOnClose(bool& workingSeeded, bool& forceReseed) {
    workingSeeded = false;
    forceReseed = true;
}
#endif // SMATCHET_WITH_AI

/// True when any MCP field the Connections › MCP section stages in the UI buffers differs from
/// the saved config (#2133). The section normally commits itself as soon as a typed field is
/// no longer being edited (#2110), so this only reads true for an edit the section never got
/// to commit — the field still held focus while the section was collapsed or filtered out, so
/// its body did not draw on the closing frame. Drives the close gate so that edit routes through
/// the guard modal instead of being dropped. Pure — bucket-A testable. Deliberately NOT guarded by
/// SMATCHET_WITH_AI (unlike its Assistant-tab sibling above): the caller gates it on
/// SMATCHET_WITH_MCP alone, so a build with MCP on and AI off must still be able to call this.
inline bool McpPrefsFieldsDiffer(bool enabled, int port, bool allowRemote, bool allowLuaExecution,
                                 const std::string& authToken, const TrackerConfig& cfg) {
    return enabled != cfg.McpEnabled || port != cfg.McpPort || allowRemote != cfg.McpAllowRemote ||
           allowLuaExecution != cfg.McpAllowLuaExecution || authToken != cfg.McpAuthToken;
}

/// Which sentence the unsaved-changes guard modal shows. One per dirty-domain combination that
/// has its own wording; anything involving the Assistant plus another domain gets the generic one.
enum class PrefsCloseGuardKind { Tracker, Mcp, TrackerAndMcp, Assistant, Generic };

/// Picks the guard-modal wording from the per-domain dirty flags. "Nothing dirty" maps to Tracker:
/// the modal can outlive the edit that opened it (the buffers re-matched while it was up), and the
/// Tracker sentence was the fallback before the Assistant joined the gate. Pure — bucket-A testable,
/// and deliberately not feature-gated so the mapping is covered in every build.
inline PrefsCloseGuardKind PickPrefsCloseGuardKind(bool trackerDirty, bool mcpDirty, bool assistantDirty) {
    if (assistantDirty) {
        return (trackerDirty || mcpDirty) ? PrefsCloseGuardKind::Generic : PrefsCloseGuardKind::Assistant;
    }
    if (mcpDirty) {
        return trackerDirty ? PrefsCloseGuardKind::TrackerAndMcp : PrefsCloseGuardKind::Mcp;
    }
    return PrefsCloseGuardKind::Tracker;
}

} // namespace SmatchetPreferencesUiDetail

// Lazy-load flags for the template lists drawn by DrawEditingPreferencesTab.
// Declared here so drawPreferencesWindow can reset them on window close.
struct SmatchetPreferencesUiTemplateFlags {
    bool suggestionsLoaded = false;
    bool templatesLoaded = false;
    bool quickTemplatesLoaded = false;
    bool annotateTemplatesLoaded = false;
    bool descriptionTemplatesLoaded = false;
};

#if defined(SMATCHET_WITH_AI)
void DrawAssistantPreferencesTab(AppController& app, UiDrawSession& d);
/// Commits the Assistant working copy into cfg and persists it — the in-tab Save button's action,
/// exposed so the window-level save paths (close-guard modal, Ctrl+S) can run it. UI-thread-only.
void CommitAssistantPrefsWorkingCopy(AppController& app, UiDrawSession& d);
#endif

/// "Unreal" tab — quick-create engine-context prefill toggles. Surfaced only when
/// embedded in Unreal (call site is #ifdef'd); the TU compiles in both targets.
void DrawQuickCreatePreferencesTab(UiDrawSession& d);

/// General category page: Updates, Language & region, Storage, Local database.
/// Defined in SmatchetPreferencesUi_General.cpp.
void DrawGeneralPreferencesTab(const IAppMeta& meta, IAppSync& sync, UiDrawSession& d);

void DrawAppearancePreferencesTab(UiDrawSession& d);

/// Ticket-change-monitor body. Lives in SmatchetPreferencesUi_Local.cpp for
/// history but belongs to Tracker > Notifications, so the Tracker page owns the
/// surrounding PrefsSection and calls this for the body.
void DrawTrackerNotificationsSectionBody(UiDrawSession& d);
void DrawKeybindingsPreferencesTab(SmatchetUI& ui, IAppCommands& app, UiDrawSession& d);
void DrawEditingPreferencesTab(UiDrawSession& d, SmatchetPreferencesUiTemplateFlags& flags);

/// Opens Preferences > Tracker and asks the Jira block to bring the row of `authority` into view (the Jira link
/// gesture). Writes no domain buffer, no row and no configuration. Defined in SmatchetPreferencesUi_Shell.cpp.
void OpenPreferencesAtJiraSite(UiDrawSession& d, const std::string& authority);
/// True once, for the row whose configured domain reduces to the requested authority; the request is then
/// cleared and the caller scrolls that row into view.
bool ConsumePreferencesRevealRow(UiDrawSession& d, const std::string& rowDomain);
/// A site the link gesture added to the configuration: when the Preferences buffers are loaded, appends its row
/// (domain only, empty e-mail and token) so a later Save keeps it.
void PreferencesNoteJiraSiteAdded(UiDrawSession& d, const std::string& authority);
