#pragma once

// The composer helper: attached to an existing description or comment box (it does not replace it, and the host keeps
// its fixed buffer), it draws a bar above the box — Template picker, Preview toggle, the Markdown hint — swaps the
// box for a rendered preview on request, and lists people while an `@name` is being typed. Everything it produces is
// ordinary text in the host's buffer, so drafts, the offline queue, copy and paste carry it with no new storage.
//
// Host contract. Each box has one ComposerAssistState, a file-static in the host TU. Every frame the host calls
// BeginFrame before reading its own keys (Ctrl+P toggles the preview there), then DrawBar above the box (true means a
// template rewrote the buffer). While PreviewActive is true it calls DrawPreview in place of the box. Otherwise it
// gives the box the caret when ConsumeFocusInput says so, draws the box, and calls NoteInput right after it.
// For the people popup the box also carries ImGuiInputTextFlags_CallbackAlways, InputCallback() and
// CallbackUserData(state) (without the flag an accepted row inserts nothing), DrawMentionPopup follows NoteInput, the
// host skips its own read of a key PopupOwnsKey names, and every text it sends goes through TextForSend (or, when the
// send runs on a worker, through MentionTextForSend there with the pane's latched mention state, so the configuration
// is read off the UI thread). Text it puts into the box from a store (a kept draft, a queued create) goes through
// MentionTextFromStore first, and the host calls LatchPane as the box opens, so the latched pane is the one that text
// was checked against. A token the user pastes or types by hand is taken as the latched pane's: nothing in the text
// says which site it came from. Plan: input-ux-w3-description-templates, Shared UI contract.

#include "KeyedLookupCache.h"
#include "MarkdownPreviewRender.h"
#include "SmatchetResult.h"
#include "TrackerError.h"
#include "Ui/MarkdownFormatPure.h"
#include "Types/ConnectivityTypes.h"
#include "Ui/ComposerMentionPure.h"

#include "imgui.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

struct CommentTemplate;
struct TrackerConfig;

namespace smatchet {
namespace ui {
namespace composer {

/// Which helpers a host turns on.
struct ComposerOptions {
    bool templates = false;
    bool preview = false;
    bool mentions = false;
};

/// The people popup's part of a box's state.
struct MentionPopupState {
    using SearchCache = smatchet::offline::KeyedLookupCache<std::vector<TrackerUser>>;

    /// The pane whose people are listed, latched when the composer opens (empty = not latched yet).
    std::string BackendKey;
    bool Supported = false;

    MentionTrigger Trigger; ///< what the input callback saw at the caret
    int TriggerFrame = -1;  ///< the ImGui frame it saw it
    int Caret = 0;
    bool PinCaret = false; ///< this frame's Up / Down moved the highlight: the callback keeps the caret where it was
    MentionSplice Splice;

    bool Open = false;
    bool Dismissed = false; ///< Esc closed it for the `@` at DismissedAt
    std::size_t DismissedAt = 0;
    MentionKeyClaim Claim; ///< keys taken this frame
    std::size_t Highlight = 0;
    bool TextFull = false; ///< the accepted row did not fit the box
    bool AnchorSet = false;
    ImVec2 Anchor; ///< top-left of the caret's line on screen
    float AnchorHeight = 0.0f;

    std::string Query; ///< the query Rows was ranked for
    double QueryChangedAt = 0.0;
    std::vector<MentionCandidate> Rows;
    const void* RosterData = nullptr;
    std::size_t RosterSize = 0;
    bool RankedWithAnswer = false;
    textmatch::Scratch Scratch;

    std::shared_ptr<SearchCache> Search; ///< shared with the search worker, which may outlive this state
    std::string RunningKey;
};

/// Per-box, session-only state.
struct ComposerAssistState {
    /// Text of the template this box last applied: an unedited template is replaced by the next one, not appended to.
    std::string lastAppliedTemplate;
    /// The host's input item, as NoteInput saw it last frame (0 before the first draw).
    ImGuiID inputId = 0;
    bool inputActive = false;
    bool previewOn = false;
    bool previewFocused = false;
    int previewDrawnFrame = -1; ///< ImGui frame the preview last drew; previewFocused holds only for the next frame
    bool focusPreviewPending = false;
    bool focusInputPending = false;
    /// The parsed preview, rebuilt only when the text it was built from changes.
    MarkdownPreviewRender::PreviewPlanPtr plan;
    std::uint64_t planHash = 0;
    bool planValid = false;
    MentionPopupState mention;
    /// Ctrl+B or Ctrl+I was pressed in the box: the input callback changes the text on this frame's draw.
    bool formatPending = false;
    InlineFormat format = InlineFormat::Bold;
};

/// Called before the host's own key reads: Ctrl+B and Ctrl+I in the box mark the selection (Ui/MarkdownFormatPure.h),
/// for a host that gives the box InputCallback(). Ctrl+P while the box holds the caret, or while the preview has the
/// focus, toggles the preview. While the people popup is open it also takes the popup's keys, so neither the box nor
/// the host sees them.
void BeginFrame(ComposerAssistState& state);

/// Template picker (when `opts.templates`), Preview toggle (when `opts.preview`) and the Markdown hint. A picked
/// template is applied to `buf` (bufSize bytes, NUL included) by the replace-or-append rule, with any mention token in
/// it as plain `@Name` (a template belongs to no site); text that would not fit is refused with a toast. Returns true
/// when `buf` changed: the host then stores the new text where it keeps it.
bool DrawBar(ComposerAssistState& state, const ComposerOptions& opts, const std::vector<CommentTemplate>& templates,
             char* buf, std::size_t bufSize, const std::string& projectKey);

/// Whether the box should be replaced by the preview this frame.
bool PreviewActive(const ComposerAssistState& state);

/// The rendered preview of `buf`, in a focusable child the size of the box.
void DrawPreview(ComposerAssistState& state, const char* buf, const ImVec2& size);

/// True once after the preview is turned off: the host calls ImGui::SetKeyboardFocusHere() before drawing its box,
/// so the caret goes back to it.
bool ConsumeFocusInput(ComposerAssistState& state);

/// Called right after the host draws its box: records the item id and whether it holds the caret.
void NoteInput(ComposerAssistState& state);

/// Whether a composer box held the caret on the last frame it drew. The keybinding dispatcher, which runs before any
/// window draws, then leaves Ctrl+B and Ctrl+I to the box.
bool AnyBoxHasCaret();

/// Whether BeginFrame took `key` for the people popup this frame. The host skips its own read of that key.
bool PopupOwnsKey(const ComposerAssistState& state, ImGuiKey key);

/// The callback the host gives its box together with ImGuiInputTextFlags_CallbackAlways. It reads the caret and
/// inserts an accepted person.
ImGuiInputTextCallback InputCallback();
void* CallbackUserData(ComposerAssistState& state);

/// What the people popup needs to know about the focused pane this frame.
struct MentionPane {
    std::string BackendKey;
    bool SupportsMentions = false;
    const std::vector<TrackerUser>* SavedPeople = nullptr;
    TrackerConnectivityState Connectivity = TrackerConnectivityState::Unknown;
    /// Runs on a worker: the people of `backendKey` matching `query`, refused when another pane has the focus.
    std::function<Result<std::vector<TrackerUser>, TrackerError>(const std::string& backendKey,
                                                                 const std::string& query)>
        Search;
    std::function<void(std::function<void()>)> LaunchWorker;
};

/// The people popup, at the caret. Called right after NoteInput. No popup unless `opts.mentions` is set and the pane's
/// tracker turns a mention token into a mention.
void DrawMentionPopup(const MentionPane& pane, ComposerAssistState& state, const ComposerOptions& opts);

/// Latches the pane the box opened on: the first non-empty key stays until Reset. Whether its tracker has mentions may
/// turn true later, since a pane has its key before its first sync installs a backend.
void LatchPane(ComposerAssistState& state, const std::string& backendKey, bool supportsMentions);
/// Replaces the latched pane while the box stays open: its tracker was set up only now, so its key changed.
void RelatchPane(ComposerAssistState& state, const std::string& backendKey, bool supportsMentions);

/// Nothing for the popup to do this frame: no `@name` is at the caret or was just left.
bool MentionIdle(const ComposerAssistState& state);

/// The same for a host that holds the AppController. A template, so the composer itself does not depend on it.
template <class App> void DrawMentionPopup(App& app, ComposerAssistState& state, const ComposerOptions& opts) {
    if (!opts.mentions) {
        return;
    }
    if (!state.mention.Supported) {
        LatchPane(state, app.FocusedCacheBackendKey(), app.FocusedBackendSupportsMentions());
    }
    if (!state.mention.Supported || MentionIdle(state)) {
        return;
    }
    MentionPane pane;
    pane.BackendKey = app.FocusedCacheBackendKey();
    pane.SupportsMentions = app.FocusedBackendSupportsMentions();
    pane.SavedPeople = &app.GetAvailableUsers();
    pane.Connectivity = app.GetLastTrackerConnectivityState();
    pane.Search = [&app](const std::string& backendKey, const std::string& query) {
        /* PILLAR2_WORKER_ONLY */ // est-latency: 300ms
        return app.SearchUsersForBackendTyped(backendKey, query);
    };
    pane.LaunchWorker = [&app](std::function<void()> task) { app.LaunchBackgroundTask(std::move(task)); };
    DrawMentionPopup(static_cast<const MentionPane&>(pane), state, opts);
}

/// `text` as it may be sent to the pane `sendBackendKey`: mention tokens stay tokens only for the site whose people
/// were listed, and become plain `@Name` for any other. `cfg` names the Jira site a send reaches: after a site switch
/// the pane keeps its old key until it has synced, and its tokens must not go to the new site.
std::string TextForSend(const ComposerAssistState& state, const std::string& text, const std::string& sendBackendKey,
                        const TrackerConfig& cfg);

/// Turn the preview off and forget the applied template and the latched pane (the host's reset / close path).
void Reset(ComposerAssistState& state);

/// Reset for a host that stays open on the same pane with an emptied box (the next issue of a "Create another" run).
void ResetForNextText(ComposerAssistState& state);

} // namespace composer
} // namespace ui
} // namespace smatchet
