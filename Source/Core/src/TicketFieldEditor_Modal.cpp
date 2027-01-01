#include "TicketFieldEditor.h"
#include "DraftStore.h"
#include "TicketFieldEditor_detail.h"

#include "Commands/IAppThreading.h"
#include "CppSyntaxHighlight.h"
#include "DictationInsertionRouter.h"
#include "ITrackerBackend.h"
#include "ITrackerIssueReader.h"
#include "Interfaces/IAppTicketMutations.h" // LatchDrawingPaneTarget
#include "Logger.h"
#include "PendingActionTypes.h" // PendingActionTarget: the pane an open acts for
#include "SmatchetFieldRender.h"
#include "MarkdownConvert.h"
#include "MarkdownPreviewRender.h"
#include "SmatchetLocalization.h"
#include "SmatchetThemedTextEditorPalette.h"
#include "TextEditor.h"
#include "TicketFieldEditorLongTextPure.h"
#include "TrackerFieldSchema.h"

#include "Json/BoundedJsonParse.h"
#include "Tracker/TrackerFieldOptionLookup.h"
#include "Ui/DialogKeysPure.h"
#include "Ui/GestureKeys.h"
#include "Ui/MarkdownFormatPure.h"
#include "Ui/BulkFieldEditPure.h"
#include "Ui/SmatchetDialogScope.h"

#include "Ui/SmatchetModalPopupOpen.h"
#include "Ui/SmatchetRequiredMark.h"
#include "Ui/SmatchetSubmitKeys.h"
#include "Ui/SmatchetToast.h"
#include "Ui/SmatchetUiSession.h"

#include <nlohmann/json.hpp>

#include "imgui.h"
#include "imgui_internal.h"
#include "SmatchetLocalizedImGui.h"
// Routes all ImGui::* calls in this TU through the localization/wrapper namespace.
#define ImGui SmatchetLocalizedImGui

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace {

using LongTextRichKind = TicketFieldEditorLongTextPure::LongTextRichKind;

/// Singleton state for the long-text / ADF field modal editor. Decoupled from `SpreadsheetState`
/// so the modal survives the originating cell scrolling out of view: the cell triggers
/// `JustOpened`, then the top-level `RenderLongTextModal` owns the lifecycle.
struct ActiveLongTextEditorState {
    std::string IssueId;
    TrackerField Field;
    std::string FieldLabel;
    std::string OriginalStrippedValue;
    /// Markdown that seeded the buffer (converted from `OriginalRichValue`). Used for
    /// "did the user change anything?" detection on save against the editor surface.
    std::string OriginalMarkdown;
    /// Rich payload (ADF JSON or HTML) at modal-open time. Empty for legacy tickets
    /// that had no cached rich value.
    std::string OriginalRichValue;
    LongTextRichKind RichKind = LongTextRichKind::None;
    /// True when HtmlSubsetToMarkdown tripped the fallback — modal shows a banner and
    /// edits the raw HTML directly.
    bool RawMode = false;
    /// What the Markdown leaves out: ADF node types (panels, ...) and formatting (underline, textColor, ...).
    std::vector<std::string> DroppedAdfNodeTypes;
    /// True once the user ticks the "I understand" acknowledgement for a formatting-loss save.
    /// Reset on every Open. Gates the Save action while AssessLongTextSaveFidelity().RequireAck holds.
    bool LossAcknowledged = false;
    /// Pretty-printed original rich payload (ADF JSON re-indented, or raw HTML) for the read-only
    /// source pane. Computed once at Open; empty when there is nothing worth showing.
    std::string OriginalRichPretty;
    /// The save-fidelity part of the round trip below: gates Save and feeds the on-save toast.
    bool LastFidelityRequireAck = false;
    bool LastFidelityLossPossible = false;
    std::string LastFidelitySummary;

    static constexpr size_t kBufferSize = 64 * 1024;
    std::vector<char> Buffer;
    /// True when the seed (OriginalMarkdown, or OriginalRichValue in RawMode) exceeded
    /// kBufferSize - 1 and had to be truncated to fit Buffer. CommitLongTextEdit diffs
    /// against BufferSeedShown (the truncated copy actually loaded into Buffer) rather
    /// than the full untruncated seed, so an unmodified over-limit document is never
    /// re-saved — that would silently overwrite the tracker field with truncated text.
    bool SeedTruncated = false;
    /// Exact string written into Buffer at seed time (== seed, or as many whole characters of it
    /// as fit when SeedTruncated). The Save-diff baseline — see SeedTruncated.
    std::string BufferSeedShown;
    bool Active = false;
    bool JustOpened = false;
    /// The popup was dismissed around unsaved text (the title-bar X, or another popup replacing it):
    /// the next frame puts the editor back with the discard confirm up instead of dropping the text.
    bool ReopenForDiscardConfirm = false;
    /// Frame of the last such re-open. A second dismissal right after it means something keeps
    /// closing the popup; the editor then closes rather than re-opening every frame.
    int ReopenFrame = -1;
    /// Give the text editor the keyboard on its next draw: set when the editor opens and when the
    /// discard confirm is answered with "keep editing", so typing carries on without a click.
    bool FocusEditorPending = false;
    /// Three-way preview mode. Ctrl+P cycles Edit -> Split -> Preview -> Edit.
    enum class PreviewModeT { EditOnly, Split, PreviewOnly };
    PreviewModeT PreviewMode = PreviewModeT::EditOnly;
    /// Editor's fraction of the horizontal pane area in Split mode. Clamped to [0.15, 0.85].
    float SplitterRatio = 0.5f;
    /// Last frame's scroll positions — used to mirror the pane the user scrolled in Split mode.
    float LastEditorScrollY = 0.0f;
    float LastPreviewScrollY = 0.0f;
    /// Round trip of the buffer through the save converter: Markdown -> ADF/HTML -> Markdown. One result for the
    /// preview pane, the acknowledgement gate and the on-save toast (RefreshRoundTrip): recomputed when typing
    /// pauses, and always before a save.
    std::string LastRoundTripInput;
    std::string LastRoundTripOutput;
    bool LastRoundTripLossy = false;
    bool RoundTripValid = false;
    /// The buffer changed and typing goes on: the text last seen, and when to convert it if it stays the same.
    bool RoundTripWaiting = false;
    std::string RoundTripWaitingFor;
    std::chrono::steady_clock::time_point RoundTripFireAt{};
    /// The last change did not fit the buffer and was taken back; says so until a change fits.
    bool ChangeRefusedTooLong = false;
    /// Pillar 2 — set while a worker thread computes the Markdown seed from a large rich value.
    /// Buffer holds a placeholder until the worker posts back via MainThreadDispatcher.
    bool LoadingMarkdown = false;
    /// The text editor is one instance for every field: its caret and selection are still the last field's until the
    /// first draw of this open puts the caret at the start.
    bool CaretToStart = true;
    /// Item id the dictation router knows the editor by, from its first draw to CloseLongTextEditor.
    ImGuiID DictationId = 0;
    /// Generation token of this open. Worker compares against current LoadGen on post-back and
    /// discards if the user opened a different editor since dispatch.
    int LoadGen = 0;
    /// The buffer was filled from an unsaved edit kept by an earlier open (DraftStore, surface "longtext").
    bool DraftRestored = false;
    /// That kept edit started from text that is not what the editor was seeded with this time: the saved
    /// value changed in between.
    bool DraftBaseChanged = false;
    /// RawMode as the seed needs it. A restored draft can switch RawMode; "Use saved text" puts this back.
    bool SeedRawMode = false;
    /// The restored draft did not fit the buffer (as HTML it is longer than the Markdown that was typed).
    bool DraftTruncated = false;
    /// The pane this open acts for, latched once at the open (OpenLongTextEditor's `owner`). The draft scope
    /// names its tracker site and Save is bound to it, whichever pane hosts the modal (#2504). Reset by
    /// CloseLongTextEditor, so its backend handle never outlives the open.
    PendingActionTarget Target;
    /// LongTextDraftScope of Target. Empty when the target has no tracker site: nothing is kept or put back.
    std::string DraftScope;
    /// A draft kept before drafts named their site may be brought back by this open: every live pane context
    /// was on Target's site when it opened (LegacyLongTextDraftAdoptable).
    bool LegacyDraftAdoptable = false;
};

ActiveLongTextEditorState s_ActiveLongTextState;
/// Source of LoadGen. Kept outside the state because a close resets the state: counting from there
/// would hand the next open the same number, and a late seed for the editor just closed would
/// land in the new one.
int s_LongTextLoadGenCounter = 0;

#if defined(SMATCHET_BUILD_UI_TESTS)
// Latched by RenderLongTextModal for SmatchetTest_GetLongTextEditorSnapshot: a popup can only be
// asked about from the window that opened it.
bool s_LongTextDiscardConfirmOpenForTests = false;
// Latched by CommitLongTextEdit when it hands an edit to the grid pipeline; reset by each open.
std::string s_LongTextLastCommitTargetBackendKeyForTests;
std::string s_LongTextLastCommitTargetPaneIdForTests;
int s_LongTextRoundTripRunsForTests = 0;
#endif

constexpr const char* kLongTextModalPopupId = "EditLongTextModal";
// "###": the id stays stable while the visible title is translated.
constexpr const char* kLongTextDiscardPopupId = "Discard changes?###LongTextDiscardConfirm";
// A dismissal this soon after a guarded re-open is not the user: give up instead of looping.
constexpr int kLongTextReopenSettleFrames = 2;
// The buffer must stay unchanged this long before its round trip is converted again: 15-28 ms for 40-64 KB of text,
// too slow for every key press (#3004).
constexpr int kLongTextRoundTripPauseMs = 250;

using TicketFieldEditorLongTextPure::ClassifyRichValue;

/// Pillar 2 — rich values above this size are parsed on a worker thread. 32 KB keeps normal
/// cases (sub-50 KB descriptions) on the sync path while gating pathological payloads (>1 MB ADF).
constexpr size_t kAsyncRichSeedThresholdBytes = 32 * 1024;

using TicketFieldEditorLongTextPure::ComputeLongTextSeed;
using TicketFieldEditorLongTextPure::ComputeRoundTripPreview;
using TicketFieldEditorLongTextPure::RoundTripPreview;

// Per-frame layout + mode snapshot for the long-text modal sections. Computed once in
// RenderLongTextModal and threaded into the editor / splitter / preview / footer helpers so the
// positional-ImGui pairs stay inside one helper each (the documented DrawCtx pattern).
struct LongTextModalCtx {
    ActiveLongTextEditorState::PreviewModeT EffectiveMode = ActiveLongTextEditorState::PreviewModeT::EditOnly;
    bool CtrlDown = false;
    /// The discard confirm was up when this frame began: the editor's own shortcuts stand down.
    bool DiscardConfirmOpen = false;
    /// Hand the keyboard to the text editor this frame (see FocusEditorPending).
    bool FocusEditor = false;
    float SplitterW = 6.0f;
    float PanesW = 0.0f;
    float EditorW = 0.0f;
    float PreviewW = 0.0f;
    float InputH = 0.0f;
    ImGuiID EditorId = 0;
};

// Pretty-print the original rich payload for the read-only source pane: ADF JSON is re-indented
// (falling back to the raw bytes when it will not parse), HTML is shown verbatim. Non-throwing.
std::string ComputeOriginalRichPretty(LongTextRichKind kind, const std::string& rich) {
    if (rich.empty() || kind == LongTextRichKind::None) {
        return {};
    }
    if (kind == LongTextRichKind::Adf) {
        // Route through the depth/node/byte-bounded parser (rich values are external, untrusted
        // input): a deeply-nested payload would otherwise stack-overflow the recursive ~json DOM
        // teardown. ParseBoundedOrDiscarded returns a discarded json on any failure.
        const nlohmann::json j = smatchet::json_safe::ParseBoundedOrDiscarded(rich);
        if (j.is_discarded()) {
            return rich; // malformed / oversized — show the raw bytes rather than nothing.
        }
        return j.dump(2);
    }
    return rich; // Html — verbatim.
}

// Draws a collapsible, read-only view of the ORIGINAL rich payload (pretty ADF JSON or raw HTML)
// so the user can consult the source the Markdown editor was derived from on high-risk paths —
// the raw-HTML fallback, or an ADF document with nodes dropped from the Markdown. Read-only: the
// buffer is never written back (ImGuiInputTextFlags_ReadOnly), and the flag also keeps the
// display-only field off the dictation router.
void DrawLongTextSourcePane() {
    const ActiveLongTextEditorState& st = s_ActiveLongTextState;
    // Only meaningful when there is an original payload AND a fidelity concern to inspect.
    const bool concern = st.RawMode || !st.DroppedAdfNodeTypes.empty();
    if (st.OriginalRichPretty.empty() || !concern) {
        return;
    }
    const char* label = st.RichKind == LongTextRichKind::Adf ? "Original source (read-only ADF JSON)"
                                                             : "Original source (read-only HTML)";
    if (ImGui::CollapsingHeader(label)) {
        const float paneH = ImGui::GetTextLineHeight() * 8.0f;
        ::ImGui::InputTextMultiline("##LongTextOriginalSource", const_cast<char*>(st.OriginalRichPretty.c_str()),
                                    st.OriginalRichPretty.size() + 1, ImVec2(-FLT_MIN, paneH),
                                    ImGuiInputTextFlags_ReadOnly);
        ImGui::Separator();
    }
}

// Draws the required-field marker and the loading / raw-HTML / dropped-ADF-nodes fidelity banners
// at the top of the modal. Extracted verbatim from RenderLongTextModal; behaviour byte-identical.
// ---- Kept edit (docs/plans/input-ux-w2-drafts-undo.md): an unsaved edit survives a close, a restart and
// a crash, per tracker site, issue and field (#2504). The draft is the buffer plus the seed it started from.
constexpr const char* kLongTextDraftSurface = "longtext";
// Edits typed in raw mode. The surface is what says that the text is HTML: guessing it from the text would turn
// Markdown that shows markup into live markup. A scope has a draft on one of the two surfaces at most.
constexpr const char* kLongTextRawDraftSurface = "longtext_html";

const char* LongTextDraftSurface(bool rawMode) { return rawMode ? kLongTextRawDraftSurface : kLongTextDraftSurface; }

// Stores a draft on the surface of its mode, in place of one on the other. False: over a bound, nothing changed.
bool PutLongTextDraft(bool rawMode, const std::string& scope, const std::string& text, const std::string& base) {
    if (!smatchet::drafts::Put(LongTextDraftSurface(rawMode), scope, text, base)) {
        return false;
    }
    smatchet::drafts::Erase(LongTextDraftSurface(!rawMode), scope);
    return true;
}

void EraseLongTextDraft() {
    const std::string& scope = s_ActiveLongTextState.DraftScope;
    if (!scope.empty()) {
        smatchet::drafts::Erase(kLongTextDraftSurface, scope);
        smatchet::drafts::Erase(kLongTextRawDraftSurface, scope);
    }
}

// Keeps the buffer as the draft while it differs from the seed; erases the draft when it does not (a
// value typed back to the original is no edit). Never while the value is still loading, and never for an
// open with no tracker site to name (empty DraftScope).
void SaveLongTextDraft() {
    const ActiveLongTextEditorState& st = s_ActiveLongTextState;
    if (!st.Active || st.LoadingMarkdown || st.Buffer.empty() || st.DraftScope.empty()) {
        return;
    }
    const std::string text(st.Buffer.data());
    if (text == st.BufferSeedShown) {
        EraseLongTextDraft();
    } else {
        PutLongTextDraft(st.RawMode, st.DraftScope, text, st.BufferSeedShown);
    }
}

// A draft kept before drafts named their site that this open may not bring back stays in the store (and in
// smatchet_drafts.json); say so once per draft, so the text can be recovered by hand. UI thread only.
void LogHiddenLegacyLongTextDraftOnce(const std::string& legacyScope) {
    static std::set<std::string> s_logged;
    if (!s_logged.insert(legacyScope).second) {
        return;
    }
    LOG_INFO("LongTextDraft: an unsaved edit of %s field '%s' was kept before drafts named their tracker site, "
             "and the open panes are not all on this editor's site, so it is not offered (#2504). It stays in "
             "smatchet_drafts.json (surface \"%s\", scope \"%s\").",
             s_ActiveLongTextState.IssueId.c_str(), s_ActiveLongTextState.Field.Id.c_str(), kLongTextDraftSurface,
             legacyScope.c_str());
}

// Moves a draft kept under the site-less scope (before #2504) to this open's scope when only this site is
// open, so it comes back here and on no other site. Leaves it where it is otherwise.
bool AdoptLegacyLongTextDraft(smatchet::drafts::DraftEntry& out) {
    const ActiveLongTextEditorState& st = s_ActiveLongTextState;
    const std::string legacy = TicketFieldEditorLongTextPure::LegacyLongTextDraftScope(st.IssueId, st.Field.Id);
    smatchet::drafts::DraftEntry kept;
    if (!smatchet::drafts::Get(kLongTextDraftSurface, legacy, kept)) {
        return false;
    }
    kept.Text = TicketFieldEditorLongTextPure::NormalizeLineEndings(std::move(kept.Text));
    if (!st.LegacyDraftAdoptable) {
        LogHiddenLegacyLongTextDraftOnce(legacy);
        return false;
    }
    if (kept.Text.empty() || kept.Text == st.BufferSeedShown) {
        return false; // nothing to bring back
    }
    if (!smatchet::drafts::Put(kLongTextDraftSurface, st.DraftScope, kept.Text, kept.Base)) {
        return false; // over a bound: leave the old entry where it is
    }
    smatchet::drafts::Erase(kLongTextDraftSurface, legacy); // moved: it belongs to this site only now
    // The move cannot be undone, so it is logged: a draft typed on a site whose pane has since closed would land
    // here unwarned when both sites hold the same field text.
    LOG_INFO("LongTextDraft: adopted an unsaved edit of %s field '%s' kept before drafts named their tracker site "
             "(#2504); it now belongs to scope \"%s\" (surface \"%s\").",
             st.IssueId.c_str(), st.Field.Id.c_str(), st.DraftScope.c_str(), kLongTextDraftSurface);
    out = kept;
    return true;
}

// After the buffer holds the seed: puts back the edit kept for this site, issue and field, when there is one.
void RestoreLongTextDraft() {
    ActiveLongTextEditorState& st = s_ActiveLongTextState;
    st.DraftRestored = false;
    st.DraftBaseChanged = false;
    st.DraftTruncated = false;
    st.SeedRawMode = st.RawMode;
    if (st.Buffer.empty() || st.DraftScope.empty()) {
        return;
    }
    smatchet::drafts::DraftEntry draft;
    bool rawDraft = smatchet::drafts::Get(kLongTextRawDraftSurface, st.DraftScope, draft);
    const bool found = rawDraft || smatchet::drafts::Get(kLongTextDraftSurface, st.DraftScope, draft) ||
                       AdoptLegacyLongTextDraft(draft);
    draft.Text = TicketFieldEditorLongTextPure::NormalizeLineEndings(std::move(draft.Text));
    draft.Base = TicketFieldEditorLongTextPure::NormalizeLineEndings(std::move(draft.Base));
    if (!found || draft.Text.empty()) {
        return;
    }
    // Drafts of raw edits had no surface of their own at first: one that started from this very HTML is one.
    rawDraft = rawDraft || (st.RawMode && draft.Base == st.BufferSeedShown);
    if (draft.Text == st.BufferSeedShown && rawDraft == st.RawMode) {
        // The save of this text went through but its result was not seen (the app closed first): nothing to bring
        // back, now or over a later change of the field.
        EraseLongTextDraft();
        return;
    }
    const TicketFieldEditorLongTextPure::LongTextDraftFit fit =
        TicketFieldEditorLongTextPure::FitDraftToEditor(std::move(draft.Text), rawDraft, st.RawMode);
    st.RawMode = fit.RawMode;
    const TicketFieldEditorLongTextPure::LongTextSeedPlan plan =
        TicketFieldEditorLongTextPure::PlanSeedCopy(fit.Text, ActiveLongTextEditorState::kBufferSize);
    std::memcpy(st.Buffer.data(), plan.Shown.data(), plan.Shown.size());
    st.Buffer[plan.Shown.size()] = '\0';
    st.DraftTruncated = plan.Truncated;
    if (st.RawMode && !plan.Truncated) {
        // Kept as shown, on the raw surface, so that a save of it finds and erases it. A cut text does not replace
        // the whole one until it is edited.
        PutLongTextDraft(true, st.DraftScope, plan.Shown, draft.Base);
    }
    st.DraftRestored = true;
    st.DraftBaseChanged = draft.Base != st.BufferSeedShown;
}

// "Use saved text": the buffer goes back to the seed and the kept edit is dropped.
void DropRestoredLongTextDraft() {
    ActiveLongTextEditorState& st = s_ActiveLongTextState;
    EraseLongTextDraft();
    st.RawMode = st.SeedRawMode;
    st.DraftTruncated = false;
    st.DraftRestored = false;
    st.DraftBaseChanged = false;
    if (st.Buffer.empty()) {
        return;
    }
    const std::size_t copy = (std::min)(st.BufferSeedShown.size(), ActiveLongTextEditorState::kBufferSize - 1);
    std::memset(st.Buffer.data(), 0, st.Buffer.size());
    std::memcpy(st.Buffer.data(), st.BufferSeedShown.data(), copy);
}

void DrawLongTextBanners() {
    ImGui::Text("Edit %s — %s", s_ActiveLongTextState.FieldLabel.c_str(), s_ActiveLongTextState.IssueId.c_str());
    // Required-field marker: red asterisk with tooltip, mirrors the inline-glyph in new-issue draft rows.
    if (s_ActiveLongTextState.Field.IsRequired) {
        ImGui::SameLine();
        smatchet::ui::DrawRequiredMark();
    }

    // Pillar 2 — async-seed banner shown while worker computes the Markdown seed.
    if (s_ActiveLongTextState.LoadingMarkdown) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.6f, 0.85f, 1.0f, 1.0f));
        ImGui::TextUnformatted("Loading description...");
        ImGui::PopStyleColor();
    }

    if (s_ActiveLongTextState.DraftRestored && !s_ActiveLongTextState.LoadingMarkdown) {
        ImGui::TextWrapped("%s", SmatchetLocalization::T("longtext.draft_restored",
                                                         "Restored your unsaved edit from an earlier session."));
        if (s_ActiveLongTextState.DraftBaseChanged) {
            ImGui::TextWrapped("%s",
                               SmatchetLocalization::T("longtext.draft_base_changed",
                                                       "The saved text changed since you started this edit; saving "
                                                       "replaces it with yours."));
        }
        if (ImGui::SmallButton(SmatchetLocalization::T("longtext.draft_use_saved", "Use saved text"))) {
            DropRestoredLongTextDraft();
        }
    }

    // Content exceeds the editor's fixed buffer — anything past kBufferSize - 1 bytes is not
    // loaded and is NOT part of the Save diff baseline (BufferSeedShown), so editing and saving
    // here will drop the untruncated tail. See CPP_CODE_AUDIT.md #1.
    if (s_ActiveLongTextState.SeedTruncated || s_ActiveLongTextState.DraftTruncated) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.35f, 0.35f, 1.0f));
        ImGui::TextWrapped("This description is too large for the editor (over 64 KB) — only the "
                           "first 64 KB is shown. Saving will overwrite the tracker field with just "
                           "the truncated text below; edit elsewhere for the full document.");
        ImGui::PopStyleColor();
    }

    if (s_ActiveLongTextState.ChangeRefusedTooLong) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.7f, 0.2f, 1.0f));
        ImGui::TextWrapped(
            "%s", SmatchetLocalization::T("longtext.too_long",
                                          "This change does not fit, so it was not made: this editor holds up to 64 KB "
                                          "of text. Shorten the text first, or edit it in the tracker."));
        ImGui::PopStyleColor();
    }

    // Format-fidelity banners. RawMode is the strongest signal — editing raw HTML directly.
    // DroppedAdfNodeTypes is informational: Markdown is missing some constructs but still editable.
    if (s_ActiveLongTextState.RawMode) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.7f, 0.2f, 1.0f));
        ImGui::TextWrapped("Editing raw HTML — the source contains tags this build doesn't yet "
                           "translate to Markdown. Save will store your edits verbatim.");
        ImGui::PopStyleColor();
    } else if (!s_ActiveLongTextState.DroppedAdfNodeTypes.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.85f, 0.4f, 1.0f));
        std::string list;
        for (size_t i = 0; i < s_ActiveLongTextState.DroppedAdfNodeTypes.size() && i < 5; ++i) {
            if (!list.empty())
                list += ", ";
            list += s_ActiveLongTextState.DroppedAdfNodeTypes[i];
        }
        if (s_ActiveLongTextState.DroppedAdfNodeTypes.size() > 5)
            list += ", ...";
        ImGui::TextWrapped("Note: this document contains constructs not in our Markdown subset (%s) — "
                           "they are not shown here, and saving your edit removes them.",
                           list.c_str());
        ImGui::PopStyleColor();
    }
    ImGui::Separator();
}

// Handles the Ctrl+P preview-mode cycle (Edit -> Split -> Preview -> Edit), disabled in raw mode.
// Extracted from RenderLongTextModal; mutates s_ActiveLongTextState.PreviewMode in place.
void HandleLongTextPreviewModeHotkey(bool ctrlDown) {
    using PreviewModeT = ActiveLongTextEditorState::PreviewModeT;
    if (!s_ActiveLongTextState.RawMode && ctrlDown && ImGui::IsKeyPressed(ImGuiKey_P, false)) {
        switch (s_ActiveLongTextState.PreviewMode) {
        case PreviewModeT::EditOnly:
            s_ActiveLongTextState.PreviewMode = PreviewModeT::Split;
            break;
        case PreviewModeT::Split:
            s_ActiveLongTextState.PreviewMode = PreviewModeT::PreviewOnly;
            break;
        case PreviewModeT::PreviewOnly:
            s_ActiveLongTextState.PreviewMode = PreviewModeT::EditOnly;
            break;
        }
    }
}

// The editor's text without the '\n' that TextEditor::GetText appends.
std::string LongTextEditorText(const TextEditor& editor) {
    std::string text = editor.GetText();
    if (!text.empty() && text.back() == '\n') {
        text.pop_back();
    }
    return text;
}

// Copies edited text into the modal buffer, cut to its size, and keeps it as the draft.
void StoreLongTextEdit(const std::string& text) {
    const TicketFieldEditorLongTextPure::LongTextSeedPlan plan =
        TicketFieldEditorLongTextPure::PlanSeedCopy(text, ActiveLongTextEditorState::kBufferSize);
    std::memcpy(s_ActiveLongTextState.Buffer.data(), plan.Shown.data(), plan.Shown.size());
    s_ActiveLongTextState.Buffer[plan.Shown.size()] = '\0';
    SaveLongTextDraft();
}

// After a change by the user: copies the editor's text to the buffer. A change that does not fit is taken back whole,
// not cut: the end of the text would be lost and Save would write what is left (#3002).
void TakeLongTextEditorChange(TextEditor& editor) {
    ActiveLongTextEditorState& st = s_ActiveLongTextState;
    constexpr std::size_t kMaxText = ActiveLongTextEditorState::kBufferSize - 1;
    std::string text = LongTextEditorText(editor);
    st.ChangeRefusedTooLong = text.size() > kMaxText;
    while (text.size() > kMaxText && editor.CanUndo()) {
        editor.Undo();
        text = LongTextEditorText(editor);
    }
    if (text.size() > kMaxText) {
        return; // no step to take back: the next frame loads the buffer into the editor again
    }
    StoreLongTextEdit(text);
}

// Ctrl+B and Ctrl+I mark the editor's selection, as in the composer boxes (Ui/MarkdownFormatPure.h). True when
// the text changed.
bool ToggleFormatOnKeys(TextEditor& editor) {
    const bool bold = ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_B);
    if (!editor.WasFocusedAtLastRender() || (!bold && !ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_I))) {
        return false;
    }
    std::size_t start = 0;
    std::size_t end = 0;
    editor.GetSelectionBytes(start, end);
    const smatchet::ui::FormatEdit edit = smatchet::ui::ToggleInlineFormat(
        editor.GetText(), start, end, bold ? smatchet::ui::InlineFormat::Bold : smatchet::ui::InlineFormat::Italic);
    if (edit.Changed) {
        editor.ReplaceBytes(edit.Begin, edit.End, edit.Text, edit.SelStart, edit.SelEnd);
    }
    return edit.Changed && !editor.IsReadOnly();
}

// Text dictated into the editor, once. It waits while the value is loading, which would replace it, and while
// "Discard changes?" is up, which the editor taking the focus would close.
std::string TakeLongTextDictation(const LongTextModalCtx& ctx) {
    if (s_ActiveLongTextState.LoadingMarkdown || ctx.DiscardConfirmOpen) {
        return std::string();
    }
    return g_dictationRouter.TakeStringTargetText(s_ActiveLongTextState.DictationId);
}

// The part of `dictated` that fits in the modal buffer next to `keptBytes` of its text. Says so when that is not all:
// StoreLongTextEdit would otherwise drop the end of the document.
std::string FitLongTextDictation(const std::string& dictated, std::size_t keptBytes) {
    std::string fits =
        TicketFieldEditorLongTextPure::FitInsertion(dictated, keptBytes, ActiveLongTextEditorState::kBufferSize);
    if (fits.size() < dictated.size()) {
        LOG_WARN("Long-text editor: dropped %zu dictated bytes that do not fit", dictated.size() - fits.size());
        SmatchetToastManager::Instance().Push(
            SmatchetLocalization::T("longtext.dictation_cut.title", "Dictated text cut short"),
            SmatchetLocalization::T("longtext.dictation_cut.body", "The text has reached the editor's size limit."),
            ToastType::Warning);
    }
    return fits;
}

// Puts dictated text into the editor at its caret or over its selection.
void InsertLongTextDictation(TextEditor& editor, const LongTextModalCtx& ctx) {
    const std::string dictated = TakeLongTextDictation(ctx);
    if (dictated.empty()) {
        return;
    }
    std::size_t start = 0;
    std::size_t end = 0;
    editor.GetSelectionBytes(start, end);
    // GetText() ends in a newline the buffer does not hold.
    const std::size_t shown = editor.GetText().size();
    const std::size_t replaced = 1 + (end - start);
    const std::string fits = FitLongTextDictation(dictated, shown > replaced ? shown - replaced : 0);
    if (!fits.empty()) {
        const std::size_t caret = start + fits.size();
        editor.ReplaceBytes(start, end, fits, caret, caret);
    }
}

// Draws the Markdown text-editor pane (ImGuiColorTextEdit), syncing both ways against the modal
// buffer per frame (async seed in, user typing and dictation copied out) and swapping the
// language definition for callstack fields. Extracted from RenderLongTextModal; byte-identical.
void DrawLongTextEditorPane(const LongTextModalCtx& ctx) {
    // Long-text edit mode renders via ImGuiColorTextEdit TextEditor with the Markdown LD.
    // Synced both ways against s_ActiveLongTextState.Buffer per frame:
    //   - Before render: Buffer c_str differs from editor text and IsTextChanged() didn't
    //     fire last frame → external change (async seed, restored draft). Reseed editor.
    //   - After render: dictated text goes in at the caret, then IsTextChanged() fires for it and
    //     for typing. Copy GetText() to Buffer.
    static TextEditor s_LongTextEditor;
    static bool s_LongTextEditorInitialized = false;
    if (!s_LongTextEditorInitialized) {
        s_LongTextEditorInitialized = true;
        s_LongTextEditor.SetShowWhitespaces(false);
        s_LongTextEditor.SetShowLineNumbers(false);
        s_LongTextEditor.SetLanguageDefinition(TextEditor::LanguageDefinition::Markdown());
        s_LongTextEditor.SetColorizerEnable(true);
    }
    // Slice 7 of code-syntax-coloring-and-tooltips — swap to C++ LD when
    // the active field is the configured callstack field. SetLanguageDefinition swaps the
    // table pointer; applied per-frame because the same editor instance hosts both kinds.
    static bool s_LongTextEditorIsCallstackLd = false;
    const bool wantCallstackLd = IsCallstackFieldId(s_ActiveLongTextState.Field.Id);
    if (wantCallstackLd != s_LongTextEditorIsCallstackLd) {
        s_LongTextEditor.SetLanguageDefinition(wantCallstackLd ? TextEditor::LanguageDefinition::CPlusPlus()
                                                               : TextEditor::LanguageDefinition::Markdown());
        s_LongTextEditorIsCallstackLd = wantCallstackLd;
        // Re-arm the colorizer after LD swap. SetLanguageDefinition calls Colorize() but
        // against the previous field's mLines. SetText below rebuilds mLines and colorizes
        // again. This is a belt-and-suspenders guard for the case where the buffer already
        // matches the editor, so SetText is skipped, yet the LD just changed.
        s_LongTextEditor.Colorize(0, -1);
    }
    {
        const std::string bufferAsStr(s_ActiveLongTextState.Buffer.data());
        if (bufferAsStr != LongTextEditorText(s_LongTextEditor)) {
            s_LongTextEditor.SetText(bufferAsStr);
            s_LongTextEditor.Colorize(0, -1);
            // SetText keeps the selection, which may now reach past the text.
            const TextEditor::Coordinates caret = s_LongTextEditor.GetCursorPosition();
            s_LongTextEditor.SetSelection(caret, caret);
        }
        if (s_ActiveLongTextState.CaretToStart) {
            s_ActiveLongTextState.CaretToStart = false;
            s_LongTextEditor.SetSelection(TextEditor::Coordinates(), TextEditor::Coordinates());
            s_LongTextEditor.SetCursorPosition(TextEditor::Coordinates());
        }
    }
    // Apply theme-aware palette per-frame. Without this the TextEditor uses its built-in
    // dark palette; same pattern as Lua console + AI chat editor.
    s_LongTextEditor.SetPalette(SmatchetTheme::GetThemedLuaConsolePalette());
    // While the value is still loading the pane shows a placeholder the loaded text will replace,
    // so typing into it would be thrown away (or saved on top of the placeholder).
    s_LongTextEditor.SetReadOnly(s_ActiveLongTextState.LoadingMarkdown);
    if (ctx.FocusEditor) {
        // The editor is a child window that reads keys only while that window has focus, and a
        // child is not a focusable item, so the focus request has to name the window itself.
        ImGui::SetNextWindowFocus();
    }
    // Render() forgets a change made before it, so this one is remembered here.
    const bool formatted = !s_ActiveLongTextState.RawMode && !s_LongTextEditorIsCallstackLd &&
                           !ctx.DiscardConfirmOpen && ToggleFormatOnKeys(s_LongTextEditor);
    s_LongTextEditor.Render("##LongTextEditorBuf", ImVec2(ctx.EditorW, ctx.InputH), false);
    // After Render, which clears the changed flag as it starts.
    InsertLongTextDictation(s_LongTextEditor, ctx);
    if (formatted || s_LongTextEditor.IsTextChanged()) {
        TakeLongTextEditorChange(s_LongTextEditor);
    }
}

// Draws the draggable Split-mode pane divider and updates SplitterRatio on drag. Extracted from
// RenderLongTextModal; byte-identical. Caller invokes only in Split mode.
void DrawLongTextSplitter(const LongTextModalCtx& ctx) {
    ImGui::SameLine(0.0f, 0.0f);
    ImGui::InvisibleButton("##LongTextSplitter", ImVec2(ctx.SplitterW, ctx.InputH));
    const bool splitterHover = ImGui::IsItemHovered();
    const bool splitterActive = ImGui::IsItemActive();
    if (splitterHover || splitterActive) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
    }
    // The divider moves with the mouse, or one step (5% of the panes) per ui.splitter.grow / ui.splitter.shrink
    // while the editor has the keyboard.
    float dx = 0.0f;
    // keyboard-equivalent: ui.splitter.grow, ui.splitter.shrink
    if (splitterActive && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 0.0f)) {
        dx = ImGui::GetIO().MouseDelta.x;
    }
    if (smatchet::ui::TakeGestureKeyForCurrentWindow(smatchet::ui::GestureKey::SplitterGrow)) {
        dx += ctx.PanesW * 0.05f;
    }
    if (smatchet::ui::TakeGestureKeyForCurrentWindow(smatchet::ui::GestureKey::SplitterShrink)) {
        dx -= ctx.PanesW * 0.05f;
    }
    if (dx != 0.0f) {
        if (ctx.PanesW > 0.0f) {
            float r = s_ActiveLongTextState.SplitterRatio + dx / ctx.PanesW;
            if (r < 0.15f)
                r = 0.15f;
            if (r > 0.85f)
                r = 0.85f;
            s_ActiveLongTextState.SplitterRatio = r;
        }
    }
    // Faint vertical bar — brighter on hover/drag.
    const ImVec2 sMin = ImGui::GetItemRectMin();
    const ImVec2 sMax = ImGui::GetItemRectMax();
    const ImU32 col = ImGui::GetColorU32(splitterActive  ? ImGuiCol_SeparatorActive
                                         : splitterHover ? ImGuiCol_SeparatorHovered
                                                         : ImGuiCol_Separator);
    ImGui::GetWindowDrawList()->AddRectFilled(sMin, sMax, col);
    ImGui::SameLine(0.0f, 0.0f);
}

// Brings the round trip (what the save would store, shown again as Markdown) and the save-fidelity verdict up to date
// with the buffer. While the text keeps changing the last result stands until typing pauses; `now` converts at once,
// which a save needs. The unchanged case is one compare of the buffer, without a copy.
void RefreshRoundTrip(bool now) {
    ActiveLongTextEditorState& st = s_ActiveLongTextState;
    const char* buf = st.Buffer.data();
    if (st.RoundTripValid && st.LastRoundTripInput == buf) {
        st.RoundTripWaiting = false;
        return;
    }
    if (st.RoundTripValid && !now) {
        const std::chrono::steady_clock::time_point time = std::chrono::steady_clock::now();
        if (!st.RoundTripWaiting || st.RoundTripWaitingFor != buf) {
            st.RoundTripWaiting = true;
            st.RoundTripWaitingFor = buf;
            st.RoundTripFireAt = time + std::chrono::milliseconds(kLongTextRoundTripPauseMs);
            return;
        }
        if (time < st.RoundTripFireAt) {
            return;
        }
    }
#if defined(SMATCHET_BUILD_UI_TESTS)
    ++s_LongTextRoundTripRunsForTests;
#endif
    st.LastRoundTripInput = buf;
    RoundTripPreview rt = ComputeRoundTripPreview(st.RichKind, st.LastRoundTripInput);
    // Raw mode saves the text as it is, also when a raw draft came back over content shown as Markdown before.
    static const std::vector<std::string> kNothingLost;
    TicketFieldEditorLongTextPure::LongTextSaveFidelity f = TicketFieldEditorLongTextPure::AssessLongTextSaveFidelity(
        st.RawMode, st.RawMode ? kNothingLost : st.DroppedAdfNodeTypes, rt.Lossy, st.SeedTruncated || st.DraftTruncated,
        rt.ConversionFailed);
    st.LastRoundTripOutput = std::move(rt.Rendered);
    st.LastRoundTripLossy = rt.Lossy;
    st.LastFidelityRequireAck = f.RequireAck;
    st.LastFidelityLossPossible = f.LossPossible;
    st.LastFidelitySummary = std::move(f.ToastSummary);
    st.RoundTripValid = true;
    st.RoundTripWaiting = false;
}

// Draws the preview pane: the round trip of the buffer through the save converter (RefreshRoundTrip), lossy
// banner, markdown (or callstack) render, and Split-mode scroll mirroring. Extracted from
// RenderLongTextModal; byte-identical. Caller invokes only when the mode shows a preview.
void DrawLongTextPreviewPane(const LongTextModalCtx& ctx) {
    using PreviewModeT = ActiveLongTextEditorState::PreviewModeT;
    ImGui::BeginChild("##LongTextPreview", ImVec2(ctx.PreviewW, ctx.InputH), true,
                      ImGuiWindowFlags_HorizontalScrollbar);
    // Capture the preview window pointer while it's current — BeginChild munges the name
    // so FindWindowByName won't match the literal id.
    ::ImGuiWindow* previewWin = ::ImGui::GetCurrentWindow();
    // The buffer as the save would store it: any conversion loss shows here before the user clicks Save.
    RefreshRoundTrip(false);
    if (s_ActiveLongTextState.LastRoundTripLossy) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.75f, 0.3f, 1.0f));
        ImGui::TextUnformatted("(lossy round-trip — some constructs will be dropped on save)");
        ImGui::PopStyleColor();
        ImGui::Separator();
    }
    // Slice 7 of code-syntax-coloring-and-tooltips — when the active field
    // is the configured callstack field, render via the semantic callstack tokenizer instead
    // of the markdown-prose pipeline. Use the raw buffer rather than LastRoundTripOutput:
    // the ADF/HTML converter mangles callstack punctuation, losing the tokens the colorizer needs.
    if (IsCallstackFieldId(s_ActiveLongTextState.Field.Id)) {
        DrawColoredCallstackText(s_ActiveLongTextState.Buffer.data());
    } else {
        MarkdownPreviewRender::Options previewOpts;
        previewOpts.selectableId = "##LongTextPreviewSel";
        MarkdownPreviewRender::Render(s_ActiveLongTextState.LastRoundTripOutput, previewOpts);
    }
    const float previewScroll = ImGui::GetScrollY();
    const float previewScrollMax = ImGui::GetScrollMaxY();
    ImGui::EndChild();

    // Scroll-sync: in Split mode, mirror whichever pane's scroll changed this frame onto the
    // other. Editor scroll comes from the multi-line text child, looked up by id. The editor
    // wins on ties, since typing-driven scroll is the common case.
    if (ctx.EffectiveMode == PreviewModeT::Split) {
        ::ImGuiWindow* editorWin = ::ImGui::FindWindowByID(ctx.EditorId);
        const float editorScroll = editorWin ? editorWin->Scroll.y : 0.0f;
        const float editorScrollMax = editorWin ? editorWin->ScrollMax.y : 0.0f;

        const bool editorChanged = std::fabs(editorScroll - s_ActiveLongTextState.LastEditorScrollY) > 0.5f;
        const bool previewChanged = std::fabs(previewScroll - s_ActiveLongTextState.LastPreviewScrollY) > 0.5f;

        if (editorChanged && previewWin && editorScrollMax > 0.0f && previewScrollMax > 0.0f) {
            const float r = editorScroll / editorScrollMax;
            previewWin->Scroll.y = r * previewScrollMax;
        } else if (previewChanged && editorWin && editorScrollMax > 0.0f && previewScrollMax > 0.0f) {
            const float r = previewScroll / previewScrollMax;
            editorWin->Scroll.y = r * editorScrollMax;
        }

        s_ActiveLongTextState.LastEditorScrollY = editorWin ? editorWin->Scroll.y : 0.0f;
        s_ActiveLongTextState.LastPreviewScrollY = previewWin ? previewWin->Scroll.y : previewScroll;
    } else {
        s_ActiveLongTextState.LastPreviewScrollY = previewScroll;
    }
}

// Commits the edited buffer (diffed against the seed to skip null edits) into pendingEdits, raises
// a formatting-loss warning toast when the save may drop constructs, then closes the modal.
void CommitLongTextEdit(std::vector<PendingFieldEdit>& pendingEdits) {
    const std::string newValue(s_ActiveLongTextState.Buffer.data());
    // Diff against BufferSeedShown — exactly what was loaded into Buffer at seed time (the
    // seeded markdown, or raw HTML in RawMode), truncated the same way if the seed exceeded
    // kBufferSize - 1. Diffing against the untruncated OriginalMarkdown/OriginalRichValue
    // instead would make an unmodified over-limit document always look "changed" (it can never
    // equal its own untruncated seed), queuing a save that overwrites the tracker field with
    // truncated text purely because it was opened and closed — see CPP_CODE_AUDIT.md #1.
    const std::string& seed = s_ActiveLongTextState.BufferSeedShown;
    if (TicketFieldEditorLongTextPure::ShouldQueueLongTextEdit(newValue, seed)) {
        PendingFieldEdit edit;
        edit.IssueId = s_ActiveLongTextState.IssueId;
        edit.Field = s_ActiveLongTextState.Field;
        edit.Values = {newValue};
        edit.Preformatted = s_ActiveLongTextState.RawMode;
        smatchet::grid::bulk::CaptureLongTextBase(s_ActiveLongTextState.OriginalRichValue,
                                                  s_ActiveLongTextState.OriginalStrippedValue, edit);
        edit.LongTextDraftScope = s_ActiveLongTextState.DraftScope;
        edit.LongTextDraftBase = seed;
        // Bound to the pane that opened the editor, with or without a tracker: the grid loop stamps only
        // unbound edits, so this one goes to the site the draft was kept for, whichever pane hosts the
        // modal (#2504). A pane with no tracker fails the send instead of moving to another pane.
        if (!s_ActiveLongTextState.Target.PaneId.empty()) {
            edit.Target = s_ActiveLongTextState.Target;
        }
#if defined(SMATCHET_BUILD_UI_TESTS)
        s_LongTextLastCommitTargetBackendKeyForTests = edit.Target.BackendKey;
        s_LongTextLastCommitTargetPaneIdForTests = edit.Target.PaneId;
#endif
        pendingEdits.push_back(std::move(edit));
        // The text stays in the draft store until the write is through (EraseSavedLongTextDraft), so a refused save,
        // or the app closing before the answer, does not lose it (#3003).
        SaveLongTextDraft();

        // Warn on save when the stored value may lose formatting. The footer brought the round trip up to date
        // with this exact buffer before it let the save through.
        if (s_ActiveLongTextState.LastFidelityLossPossible) {
            SmatchetToastManager::Instance().Push(
                SmatchetLocalization::T("toast.longtext_lossy_title", "Saved with formatting loss"),
                s_ActiveLongTextState.FieldLabel + ": " + s_ActiveLongTextState.LastFidelitySummary + ".",
                ToastType::Warning);
        }
    } else {
        EraseLongTextDraft();
    }
    ImGui::CloseCurrentPopup();
    CloseLongTextEditor();
}

// IsPopupOpen hashes the id it is given, while the localized OpenPopup / BeginPopupModal hash the
// translated title: ask with the same transform so the answer holds in every locale.
bool LongTextPopupOpen(const char* popupId) {
    return ImGui::IsPopupOpen(SmatchetLocalization::WindowTitleFromSource(popupId));
}

// True when closing now would drop text the user typed (same baseline as the Save diff).
bool LongTextHasUnsavedEdit() {
    const ActiveLongTextEditorState& st = s_ActiveLongTextState;
    if (!st.Active || st.Buffer.empty()) {
        return false;
    }
    return TicketFieldEditorLongTextPure::ShouldConfirmLongTextDiscard(std::string(st.Buffer.data()),
                                                                       st.BufferSeedShown, st.LoadingMarkdown);
}

// The "discard your changes?" confirm, drawn inside the editor popup, on the dialog scope's destructive
// footer: Discard changes is red, Keep editing has the keyboard, and Esc keeps too, so no single stray key
// discards. The Esc that opened the confirm is not read as its answer (the scope reads Esc only once the
// confirm has had the keyboard for a frame). Returns true when the user chose to discard.
bool DrawLongTextDiscardConfirm() {
    static smatchet::ui::DialogScopeState s_discardDialog;
    const smatchet::dialogkeys::ConfirmPick pick =
        smatchet::ui::DiscardQuestion(s_discardDialog, kLongTextDiscardPopupId,
                                      SmatchetLocalization::T("longtext.discard_confirm.body",
                                                              "You have unsaved changes in this field. Discard them?"),
                                      SmatchetLocalization::T("longtext.discard_confirm.discard", "Discard changes"),
                                      SmatchetLocalization::T("longtext.discard_confirm.keep", "Keep editing"));
    if (pick == smatchet::dialogkeys::ConfirmPick::Cancel) {
        s_ActiveLongTextState.FocusEditorPending = true; // ConfirmFooter closed the confirm
    }
    return pick == smatchet::dialogkeys::ConfirmPick::Primary;
}

// Draws the footer hint, the formatting-loss acknowledgement gate, Save / Cancel buttons, and the
// Edit/Split/Preview segmented control, then applies the save (Ctrl+Enter / Save) or cancel
// (Esc / Cancel) action. Save is disabled until the loss acknowledgement is ticked when required.
// Cancel with unsaved text asks first (DrawLongTextDiscardConfirm); a clean buffer closes at once.
void DrawLongTextFooter(const LongTextModalCtx& ctx, std::vector<PendingFieldEdit>& pendingEdits) {
    // Ctrl+Enter saves; Esc cancels. Both work even when the textarea is focused. While the discard
    // confirm is up the keys belong to it: Esc there keeps editing, and nothing saves behind it.
    // This editor reads Esc itself instead of through smatchet::ui::DialogReadKeys on purpose: a dirty cancel
    // already asks, and Keep editing puts the caret back, so no Esc loses text. The scope's layered rule
    // (the first Esc only leaves the field) would add a key press to every dirty cancel and protect nothing
    // more. To adopt it, move this modal from BeginPopupModal to BeginDialog / EndDialog (the scope records its
    // last-frame keyboard state in EndDialog, without which the first Esc reads as "nothing being typed in")
    // and pass `nothingTyped = !ShouldConfirmLongTextDiscard(...)` to DialogReadKeys.
    const bool discardWasOpen = ctx.DiscardConfirmOpen;
    const bool ctrlEnter = !discardWasOpen && ctx.CtrlDown && ImGui::IsKeyPressed(ImGuiKey_Enter, false);
    const bool escPressed = !discardWasOpen && ImGui::IsKeyPressed(ImGuiKey_Escape, false);

    const char* footerHint = s_ActiveLongTextState.RawMode ? "raw HTML mode (Markdown disabled)"
                                                           : "Markdown — **bold**, *em*, # heading, - list, ```code```";
    const char* footerKeys = s_ActiveLongTextState.RawMode
                                 ? "Ctrl+Enter to save · Esc to cancel · "
                                 : "Ctrl+Enter to save · Esc to cancel · Ctrl+P preview mode · ";
    ImGui::TextDisabled("%s%s", smatchet::ui::ForKeyboard(footerKeys, ""), footerHint);

    // Formatting-loss acknowledgement gate. When the save would drop constructs (truncation,
    // dropped ADF nodes, a lossy round-trip, or a converter failure) require an explicit "I
    // understand" tick before Save is enabled. While the user types this follows the text with a short delay; a
    // save checks the exact text first. Raw-HTML verbatim saves warn via toast but never gate here
    // (RequireAck=false).
    RefreshRoundTrip(ctrlEnter);
    const bool blockSave = s_ActiveLongTextState.LoadingMarkdown ||
                           (s_ActiveLongTextState.LastFidelityRequireAck && !s_ActiveLongTextState.LossAcknowledged);
    if (s_ActiveLongTextState.LastFidelityRequireAck) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.7f, 0.2f, 1.0f));
        ImGui::Checkbox("I understand — save anyway (some formatting will be lost)",
                        &s_ActiveLongTextState.LossAcknowledged);
        ImGui::PopStyleColor();
        if (ImGui::IsItemHovered() && !s_ActiveLongTextState.LastFidelitySummary.empty()) {
            ImGui::SetTooltip("%s", s_ActiveLongTextState.LastFidelitySummary.c_str());
        }
    }

    bool save = ctrlEnter && !blockSave;
    bool cancel = escPressed;
    if (blockSave)
        ImGui::BeginDisabled();
    if (ImGui::Button("Save", ImVec2(100, 0))) {
        save = true;
    }
    if (blockSave)
        ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button("Cancel", ImVec2(100, 0))) {
        cancel = true;
    }
    // Three-way segmented control: Edit / Split / Preview. Disabled in RawMode. Ctrl+P cycles modes.
    ImGui::SameLine();
    if (s_ActiveLongTextState.RawMode)
        ImGui::BeginDisabled();
    auto segBtn = [](const char* label, ActiveLongTextEditorState::PreviewModeT mode) {
        const bool active = s_ActiveLongTextState.PreviewMode == mode;
        if (active) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
        }
        if (ImGui::Button(label, ImVec2(80, 0))) {
            s_ActiveLongTextState.PreviewMode = mode;
        }
        if (active) {
            ImGui::PopStyleColor();
        }
    };
    segBtn("Edit", ActiveLongTextEditorState::PreviewModeT::EditOnly);
    ImGui::SameLine(0.0f, 2.0f);
    segBtn("Split", ActiveLongTextEditorState::PreviewModeT::Split);
    ImGui::SameLine(0.0f, 2.0f);
    segBtn("Preview", ActiveLongTextEditorState::PreviewModeT::PreviewOnly);
    if (smatchet::ui::KeyHelpHovered()) {
        ImGui::SetTooltip("Ctrl+P to cycle Edit / Split / Preview");
    }
    if (s_ActiveLongTextState.RawMode)
        ImGui::EndDisabled();

    if (save) {
        RefreshRoundTrip(true);
        if (!s_ActiveLongTextState.LastFidelityRequireAck || s_ActiveLongTextState.LossAcknowledged) {
            CommitLongTextEdit(pendingEdits);
            return;
        }
        // The text just typed loses formatting: the acknowledgement shows from the next frame, nothing is saved yet.
    }
    bool closeNow = false;
    if (cancel) {
        if (LongTextHasUnsavedEdit()) {
            ImGui::OpenPopup(kLongTextDiscardPopupId);
        } else {
            closeNow = true;
        }
    }
    if (DrawLongTextDiscardConfirm()) {
        EraseLongTextDraft(); // the user chose to throw the edit away
        closeNow = true;
    }
    if (closeNow) {
        ImGui::CloseCurrentPopup();
        CloseLongTextEditor();
    }
}

// Copies `seed` into Buffer, truncating to kBufferSize - 1 if needed, and records exactly
// what was written (BufferSeedShown) plus whether truncation occurred (SeedTruncated). Buffer
// must already be sized (assign'd) by the caller before this runs. The truncation rule lives
// in TicketFieldEditorLongTextPure::PlanSeedCopy so it stays unit-tested.
void SeedLongTextBuffer(const std::string& seed) {
    const TicketFieldEditorLongTextPure::LongTextSeedPlan plan = TicketFieldEditorLongTextPure::PlanSeedCopy(
        TicketFieldEditorLongTextPure::NormalizeLineEndings(seed), ActiveLongTextEditorState::kBufferSize);
    std::memcpy(s_ActiveLongTextState.Buffer.data(), plan.Shown.data(), plan.Shown.size());
    s_ActiveLongTextState.Buffer[plan.Shown.size()] = '\0';
    s_ActiveLongTextState.SeedTruncated = plan.Truncated;
    s_ActiveLongTextState.BufferSeedShown = plan.Shown;
    s_ActiveLongTextState.RoundTripValid = false; // another document, maybe with other dropped nodes
}

// Latches the pane this open acts for and the draft scope that names its tracker site (#2504). Runs before
// the seed, so both RestoreLongTextDraft paths (inline and the worker post-back) read this open's scope.
void BindLongTextOwner(const PendingActionTarget& owner, const std::vector<std::string>& liveSiteKeys,
                       const std::string& issueId, const std::string& fieldId) {
    ActiveLongTextEditorState& st = s_ActiveLongTextState;
    st.Target = owner;
    st.DraftScope = TicketFieldEditorLongTextPure::LongTextDraftScope(owner.BackendKey, issueId, fieldId);
    st.LegacyDraftAdoptable =
        TicketFieldEditorLongTextPure::LegacyLongTextDraftAdoptable(liveSiteKeys, owner.BackendKey);
#if defined(SMATCHET_BUILD_UI_TESTS)
    s_LongTextLastCommitTargetBackendKeyForTests.clear();
    s_LongTextLastCommitTargetPaneIdForTests.clear();
    s_LongTextRoundTripRunsForTests = 0;
#endif
}

} // namespace

PendingActionTarget LatchDrawingPaneTarget(const IAppTicketMutations& mutations) {
    // The grid cells open the editor from inside their pane's draw, so this is the pane whose cell was used,
    // even while focus has not followed the click yet. Same rule as the worklog dialog's target.
    const GridPane* drawingPane = g_ui.activePaneForDraw;
    return drawingPane != nullptr ? mutations.LatchPendingActionTargetForPane(drawingPane->id)
                                  : mutations.LatchPendingActionTarget();
}

std::string ResolveDrawingPaneDisplayValue(const IAppTicketMutations& mutations, const std::string& fieldId,
                                           const TrackerField* field, const std::string& value) {
    // GitHub turns the mentions of a description into logins, which costs time by the byte, every frame. Only a
    // description typed here needs it, until the next sync; a long one can be a stranger's and is drawn as stored.
    constexpr std::size_t kMaxResolvedDescriptionBytes = 4096;
    if (fieldId == "description" && value.size() > kMaxResolvedDescriptionBytes) {
        return value;
    }
    // One latch per pane and frame, not per cell. Weak, so a tracker that was switched away is not kept alive.
    struct Latched {
        const IAppTicketMutations* Source = nullptr;
        int Frame = -1;
        std::string PaneId;
        std::weak_ptr<ITrackerBackend> Backend;
    };
    static Latched s_Latched;
    static const std::string kNoPane;
    const std::string& paneId = g_ui.activePaneForDraw != nullptr ? g_ui.activePaneForDraw->id : kNoPane;
    const int frame = ::ImGui::GetFrameCount();
    if (s_Latched.Source != &mutations || s_Latched.Frame != frame || s_Latched.PaneId != paneId) {
        s_Latched.Source = &mutations;
        s_Latched.Frame = frame;
        s_Latched.PaneId = paneId;
        s_Latched.Backend = LatchDrawingPaneTarget(mutations).Backend;
    }
    // UI thread. The Pillar 2 scan reads any lock() as a mutex; this weak_ptr one only checks a reference count.
    /* PILLAR2_WORKER_ONLY */ // est-latency: 0.001ms
    const std::shared_ptr<ITrackerBackend> backend = s_Latched.Backend.lock();
    std::string shown = backend ? backend->Reader().ResolveDisplayValue(fieldId, field, value) : value;
    // A pane that took its catalog from another pane of the same site has a client that fetched no lists of its own,
    // so it hands a status or sprint id back unchanged. The catalog the cell was given still names it. Only these two:
    // their lists are short, and scanning a user list for every cell of every frame costs milliseconds.
    if (field != nullptr && (field->Id == "status" || field->Id == "sprint") && !value.empty() && shown == value) {
        const TrackerFieldOption* option = tracker_field_options::FindById(field->AllowedValueOptions, value);
        if (option != nullptr && !option->Value.empty()) {
            shown = option->Value;
        }
    }
    return shown;
}

void OpenLongTextEditor(IAppThreading& app, const PendingActionTarget& owner,
                        const std::vector<std::string>& liveSiteKeys, const std::string& issueId,
                        const TrackerField& field, const std::string& label, const std::string& currentStrippedValue,
                        const std::string& currentRichValue) {
    s_ActiveLongTextState.IssueId = issueId;
    s_ActiveLongTextState.Field = field;
    BindLongTextOwner(owner, liveSiteKeys, issueId, field.Id);
    s_ActiveLongTextState.FieldLabel = label.empty() ? field.Id : label;
    s_ActiveLongTextState.OriginalStrippedValue = currentStrippedValue;
    s_ActiveLongTextState.OriginalRichValue = currentRichValue;
    s_ActiveLongTextState.RichKind = ClassifyRichValue(currentRichValue);
    s_ActiveLongTextState.RawMode = false;
    s_ActiveLongTextState.DraftTruncated = false;
    // Seed the default view mode from the persisted preference. Preview opens the
    // rendered pane; Edit (default) opens the text editor. Ctrl+P still cycles
    // Edit/Split/Preview at runtime. RawMode (set later for non-round-trippable
    // HTML) forces EditOnly regardless via effectiveMode.
    s_ActiveLongTextState.PreviewMode = g_ui.cfg.DefaultLongTextEditorPreview
                                            ? ActiveLongTextEditorState::PreviewModeT::PreviewOnly
                                            : ActiveLongTextEditorState::PreviewModeT::EditOnly;
    s_ActiveLongTextState.DroppedAdfNodeTypes.clear();
    s_ActiveLongTextState.LoadingMarkdown = false;
    s_ActiveLongTextState.LossAcknowledged = false;
    s_ActiveLongTextState.ReopenForDiscardConfirm = false;
    s_ActiveLongTextState.ReopenFrame = -1;
    s_ActiveLongTextState.DraftRestored = false;
    s_ActiveLongTextState.DraftBaseChanged = false;
    s_ActiveLongTextState.FocusEditorPending = true;
    s_ActiveLongTextState.CaretToStart = true;
    s_ActiveLongTextState.OriginalRichPretty.clear();
    // Reset the round trip so no assessment leaks in from the previously-edited document.
    s_ActiveLongTextState.LastRoundTripInput.clear();
    s_ActiveLongTextState.LastRoundTripOutput.clear();
    s_ActiveLongTextState.LastRoundTripLossy = false;
    s_ActiveLongTextState.RoundTripValid = false;
    s_ActiveLongTextState.RoundTripWaiting = false;
    s_ActiveLongTextState.ChangeRefusedTooLong = false;
    s_ActiveLongTextState.LoadGen = ++s_LongTextLoadGenCounter;

    // Large rich values are parsed on a worker to keep the UI thread responsive; small ones stay inline.
    const bool deferSeed = currentRichValue.size() > kAsyncRichSeedThresholdBytes &&
                           (s_ActiveLongTextState.RichKind == LongTextRichKind::Adf ||
                            s_ActiveLongTextState.RichKind == LongTextRichKind::Html);

    if (!deferSeed) {
        std::string seed =
            ComputeLongTextSeed(s_ActiveLongTextState.RichKind, currentRichValue, currentStrippedValue,
                                s_ActiveLongTextState.DroppedAdfNodeTypes, s_ActiveLongTextState.RawMode);
        s_ActiveLongTextState.OriginalMarkdown = seed;
        // Small payload — pretty-print the source pane inline (cheap; kept off the worker path).
        s_ActiveLongTextState.OriginalRichPretty =
            ComputeOriginalRichPretty(s_ActiveLongTextState.RichKind, currentRichValue);
        s_ActiveLongTextState.Buffer.assign(ActiveLongTextEditorState::kBufferSize, '\0');
        SeedLongTextBuffer(seed);
        RestoreLongTextDraft();
    } else {
        // Show a placeholder so the modal renders immediately; worker replaces it on post-back.
        const std::string placeholder = "Loading description...";
        s_ActiveLongTextState.OriginalMarkdown.clear();
        s_ActiveLongTextState.Buffer.assign(ActiveLongTextEditorState::kBufferSize, '\0');
        SeedLongTextBuffer(placeholder);
        s_ActiveLongTextState.LoadingMarkdown = true;
        const int capturedGen = s_ActiveLongTextState.LoadGen;
        const std::string capturedIssueId = issueId;
        const LongTextRichKind capturedKind = s_ActiveLongTextState.RichKind;
        const std::string capturedRich = currentRichValue;
        const std::string capturedStripped = currentStrippedValue;
        app.LaunchBackgroundTask([&app, capturedGen, capturedIssueId, capturedKind, capturedRich, capturedStripped]() {
            std::vector<std::string> droppedNodes;
            bool rawMode = false;
            std::string seed = ComputeLongTextSeed(capturedKind, capturedRich, capturedStripped, droppedNodes, rawMode);
            // Pretty-print the (potentially large) source pane here on the worker — parsing +
            // dumping a >32 KB ADF payload must not run synchronously on the UI thread (Pillar 2).
            std::string pretty = ComputeOriginalRichPretty(capturedKind, capturedRich);
            app.PostToMainThread([capturedGen, capturedIssueId, seed = std::move(seed),
                                  droppedNodes = std::move(droppedNodes), pretty = std::move(pretty),
                                  rawMode]() mutable {
                // Discard if user opened a different editor since dispatch — LoadGen increases monotonically.
                if (!s_ActiveLongTextState.Active || s_ActiveLongTextState.LoadGen != capturedGen ||
                    s_ActiveLongTextState.IssueId != capturedIssueId) {
                    return;
                }
                s_ActiveLongTextState.OriginalMarkdown = seed;
                s_ActiveLongTextState.DroppedAdfNodeTypes = std::move(droppedNodes);
                s_ActiveLongTextState.OriginalRichPretty = std::move(pretty);
                s_ActiveLongTextState.RawMode = rawMode;
                s_ActiveLongTextState.Buffer.assign(ActiveLongTextEditorState::kBufferSize, '\0');
                SeedLongTextBuffer(seed);
                s_ActiveLongTextState.LoadingMarkdown = false;
                RestoreLongTextDraft();
            });
        });
    }
    s_ActiveLongTextState.Active = true;
    s_ActiveLongTextState.JustOpened = true;
}

void CloseLongTextEditor() {
    g_dictationRouter.UnregisterStringTarget(s_ActiveLongTextState.DictationId);
    s_ActiveLongTextState = ActiveLongTextEditorState{};
}

void EraseSavedLongTextDraft(const PendingFieldEdit& edit) {
    if (!edit.LongTextDraftScope.empty() && !edit.Values.empty()) {
        smatchet::drafts::EraseIfText(LongTextDraftSurface(edit.Preformatted), edit.LongTextDraftScope,
                                      edit.Values.front());
    }
}

void KeepUnsavedLongTextEdit(const PendingFieldEdit& edit) {
    if (edit.LongTextDraftScope.empty() || edit.Values.empty()) {
        return;
    }
    smatchet::drafts::DraftEntry newer;
    if (smatchet::drafts::Get(kLongTextDraftSurface, edit.LongTextDraftScope, newer) ||
        smatchet::drafts::Get(kLongTextRawDraftSurface, edit.LongTextDraftScope, newer)) {
        if (newer.Text != edit.Values.front()) {
            // Typed or saved after this edit: the newer text stays, and it started from this one.
            LOG_INFO("LongTextDraft: the edit of %s field '%s' was not saved; a newer unsaved text of it is kept",
                     edit.IssueId.c_str(), edit.Field->Id.c_str());
        }
        return;
    }
    if (!PutLongTextDraft(edit.Preformatted, edit.LongTextDraftScope, edit.Values.front(), edit.LongTextDraftBase)) {
        LOG_WARN("LongTextDraft: the edit of %s field '%s' was not saved and is too large to keep (%zu bytes)",
                 edit.IssueId.c_str(), edit.Field->Id.c_str(), edit.Values.front().size());
    }
}

#if defined(SMATCHET_BUILD_UI_TESTS)
LongTextEditorTestSnapshot SmatchetTest_GetLongTextEditorSnapshot() {
    LongTextEditorTestSnapshot snap;
    snap.Active = s_ActiveLongTextState.Active;
    snap.Dirty = LongTextHasUnsavedEdit();
    snap.DiscardConfirmOpen = snap.Active && s_LongTextDiscardConfirmOpenForTests;
    snap.DraftRestored = s_ActiveLongTextState.DraftRestored;
    snap.DraftBaseChanged = s_ActiveLongTextState.DraftBaseChanged;
    snap.RawMode = s_ActiveLongTextState.RawMode;
    snap.NeedsLossAck = s_ActiveLongTextState.LastFidelityRequireAck;
    if (!s_ActiveLongTextState.Buffer.empty()) {
        snap.Buffer = s_ActiveLongTextState.Buffer.data();
    }
    snap.DraftScope = s_ActiveLongTextState.DraftScope;
    snap.LastCommitTargetBackendKey = s_LongTextLastCommitTargetBackendKeyForTests;
    snap.LastCommitTargetPaneId = s_LongTextLastCommitTargetPaneIdForTests;
    snap.RoundTripRuns = s_LongTextRoundTripRunsForTests;
    return snap;
}
#endif // SMATCHET_BUILD_UI_TESTS

void TicketFieldEditor::RenderLongTextModal(std::vector<PendingFieldEdit>& pendingEdits) {
    if (!s_ActiveLongTextState.Active) {
        return;
    }

    // OpenPopup must be called at the same window-depth as BeginPopupModal. Both live here,
    // outside the table, so ImGui can correctly anchor the popup to this window.
    const bool reopenForConfirm = s_ActiveLongTextState.ReopenForDiscardConfirm;
    smatchet::ui::OpenOrBringBackModalPopup(kLongTextModalPopupId, s_ActiveLongTextState.JustOpened, reopenForConfirm,
                                            0.6f, 0.65f);

    // The title-bar close (X) is driven by p_open, the same affordance as every other window. When
    // the user clicks it ImGui clears the open flag and dismisses the popup inside BeginPopupModal,
    // on that same frame, so the X cannot be vetoed in place. The dismissed branch below gives it the
    // same semantics as Esc and the Cancel button: a clean buffer closes, unsaved text comes back
    // next frame with the discard confirm up.
    bool modalOpen = true;
    if (ImGui::BeginPopupModal(kLongTextModalPopupId, &modalOpen,
                               ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings)) {
        if (reopenForConfirm) {
            s_ActiveLongTextState.ReopenForDiscardConfirm = false;
            s_ActiveLongTextState.ReopenFrame = ImGui::GetFrameCount();
            ImGui::OpenPopup(kLongTextDiscardPopupId);
        }
        // Read before the footer can open it, so the key that opens the confirm is not also its answer.
        const bool discardConfirmOpen = LongTextPopupOpen(kLongTextDiscardPopupId);
        DrawLongTextBanners();
        // Read-only original-source pane (collapsed by default) for raw-HTML / dropped-node paths.
        // Drawn before the input-size reservation so an expanded pane shrinks the editor, not the footer.
        DrawLongTextSourcePane();

        // Reserve room for the footer (status line + button row).
        const float footerH = ImGui::GetFrameHeightWithSpacing() + ImGui::GetTextLineHeightWithSpacing() +
                              ImGui::GetStyle().ItemSpacing.y;
        const ImVec2 inputSize(-FLT_MIN, ImGui::GetContentRegionAvail().y - footerH);

        // The keyboard goes to the text editor once nothing is in front of it. In Preview mode there
        // is no editor to take it, so the request waits until the editor pane is shown.
        const bool focusEditorWanted = s_ActiveLongTextState.FocusEditorPending && !discardConfirmOpen;

        // Modifier state — declared up here so the Ctrl+P preview-mode shortcut sees it
        // before we render the panes. Ctrl+Enter / Esc are checked again below for save/cancel.
        const bool ctrlDown = ImGui::IsKeyDown(ImGuiKey_LeftCtrl) || ImGui::IsKeyDown(ImGuiKey_RightCtrl);
        if (!discardConfirmOpen) {
            HandleLongTextPreviewModeHotkey(ctrlDown);
        }

        // Preview is disabled in raw-HTML mode — force EditOnly there regardless of the user's choice.
        using PreviewModeT = ActiveLongTextEditorState::PreviewModeT;
        LongTextModalCtx ctx;
        ctx.EffectiveMode = s_ActiveLongTextState.RawMode ? PreviewModeT::EditOnly : s_ActiveLongTextState.PreviewMode;
        ctx.CtrlDown = ctrlDown;
        ctx.DiscardConfirmOpen = discardConfirmOpen;
        ctx.FocusEditor = focusEditorWanted && ctx.EffectiveMode != PreviewModeT::PreviewOnly;
        if (ctx.FocusEditor) {
            s_ActiveLongTextState.FocusEditorPending = false;
        }
        ctx.InputH = inputSize.y;

        // Pane layout for Split mode: [editor] [splitter] [preview].
        // EditOnly / PreviewOnly: visible pane gets -FLT_MIN (fills the popup).
        // Split: explicit pixel widths so the splitter sits between two real columns.
        const float totalW = ImGui::GetContentRegionAvail().x;
        ctx.PanesW = (ctx.EffectiveMode == PreviewModeT::Split) ? (totalW - ctx.SplitterW) : totalW;
        const float splitEditorW = ctx.PanesW * s_ActiveLongTextState.SplitterRatio;
        const float splitPreviewW = ctx.PanesW - splitEditorW;
        ctx.EditorW = (ctx.EffectiveMode == PreviewModeT::Split) ? splitEditorW : -FLT_MIN;
        ctx.PreviewW = (ctx.EffectiveMode == PreviewModeT::Split) ? splitPreviewW : -FLT_MIN;
        ctx.EditorId = ImGui::GetID("##LongTextEditorBuf");
        // The editor is a child window, never ImGui's active item, so it claims the dictated text as its owner.
        s_ActiveLongTextState.DictationId = ctx.EditorId;
        g_dictationRouter.RegisterStringTarget(ctx.EditorId, true, ImGui::GetFrameCount());

        if (ctx.EffectiveMode != PreviewModeT::PreviewOnly) {
            DrawLongTextEditorPane(ctx);
        } else {
            // No caret to see: the text goes to the end, and the preview shows it.
            const std::string dictated = TakeLongTextDictation(ctx);
            if (!dictated.empty()) {
                const std::string text(s_ActiveLongTextState.Buffer.data());
                StoreLongTextEdit(text + FitLongTextDictation(dictated, text.size()));
            }
        }
        if (ctx.EffectiveMode == PreviewModeT::Split) {
            DrawLongTextSplitter(ctx);
        }
        if (ctx.EffectiveMode != PreviewModeT::EditOnly) {
            DrawLongTextPreviewPane(ctx);
        }

        DrawLongTextFooter(ctx, pendingEdits);
#if defined(SMATCHET_BUILD_UI_TESTS)
        s_LongTextDiscardConfirmOpenForTests = LongTextPopupOpen(kLongTextDiscardPopupId);
#endif

        ImGui::EndPopup();
    } else {
#if defined(SMATCHET_BUILD_UI_TESTS)
        s_LongTextDiscardConfirmOpenForTests = false;
#endif
        if (LongTextPopupOpen(kLongTextModalPopupId)) {
            // Still open, just not drawn this frame (clipped, e.g. a minimised host): nothing was
            // dismissed, so the editor and its text stay as they are.
            return;
        }
        // Dismissed without the footer's say: the title-bar X, or another popup took its place.
        // Unsaved text is kept and asked about next frame. A dismissal right after such a re-open
        // means something keeps closing the popup, so that one closes for good rather than loop.
        if (smatchet::dialogkeys::DismissedPopupComesBack(LongTextHasUnsavedEdit(), reopenForConfirm,
                                                          ImGui::GetFrameCount(), s_ActiveLongTextState.ReopenFrame,
                                                          kLongTextReopenSettleFrames)) {
            s_ActiveLongTextState.ReopenForDiscardConfirm = true;
        } else {
            CloseLongTextEditor();
        }
    }
}
