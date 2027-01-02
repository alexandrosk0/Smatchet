#pragma once

// This header needs only the leaf types below (hoisted out of AppController and re-exported
// there via using-aliases) — NOT the full AppController.h. Keeping the include out stops
// SmatchetUiSession.h transitively spreading AppController.h into every Ui TU that includes
// it; TUs that really use AppController methods must (and do) include it directly.
#include "Types/AppUpdateTypes.h"       // AppUpdateInfo (by-value member + std::future<AppUpdateInfo>)
#include "Types/AttachmentTypes.h"      // AttachmentDescriptor
#include "Types/FieldEditTypes.h"       // FieldEditResult
#include "Types/TransitionsTypes.h"     // TransitionsQuery (the bulk-edit status picker's per-row queries)
#include "StatusComboOptionsPure.h"     // StatusOptionsSource (the bulk-edit status picker's cached list)
#include "Types/CatalogFetchTypes.h"    // GridCatalogFetchLatch (the grid's catalog fetch, latched at launch)
#include "PendingActionTypes.h"         // PendingActionTarget (the pane a grid edit was made in)
#include "Sync/SyncTypes.h"             // TrackerIssueFetchPack, TrackerConnectivityBannerForUi (::Level member init)
#include "Config/CacheBackendKeyPure.h" // ShownLinearRows
#include "ConfigManager.h"
#include "Diagnostics/ReportDocument.h" // ReportDocument (the open problem report)
#include "GridPane.h"
#include "SmatchetDefaults.h"
#include "CancelToken.h"

// Use json_fwd here rather than the full json.hpp: the complete json type is
// needed only at the few use sites and the out-of-line UiDrawSession destructor,
// which include it directly. Keeps json off this 75-includer header. See debt
// entry json-fwd-swap-by-value-carriers.
#include <nlohmann/json_fwd.hpp>
#include "IssueCreatePipeline.h"
#include "IssueDraft.h"
#include "IssueTableSerializer.h"
#include "TrackerGridFieldDisplay.h"
#include "NavigationHistory.h"
#include "PreferencesFilter.h"
#include "SpreadsheetState.h"
#include "FieldCatalogCache.h"
#include "TrackerFieldSchema.h"
#include "QuerySuggestTypes.h"
#include "SmatchetProjectPicker.h"
#include "AsyncLoadGatePure.h"       // LaunchIntoSlot / TakeFromSlot for the cached-projects read
#include "Sync/PendingOverlayPure.h" // PendingOverlay (the grid's pending-edit cue)
#include "Ui/CachedProjectsPure.h"   // RemoveForgottenProjects (a stale read must not resurrect a Forget)
#include "Ui/ActionKeysPure.h"       // KeyboardStamp (which window had the keyboard on the last frame)
#include "Ui/BulkFieldEditPure.h"    // BulkFieldEditJob (the bulk field-edit jobs of this session)
#include "Ui/BulkImportStatusPure.h" // SetAsideHandoffs (rows already sent that the import preview does not show)
#include "Ui/DialogScopeState.h"     // the keyboard state of the bulk confirm dialog and the bulk picker
#include "Ui/GridUndoPure.h"         // History (the grid's undoable cell writes)
#include "Ui/SavedToastRunPure.h"    // SavedToastRun (what the "saved" toast stands for)
#include "Ui/LinkGestureSession.h"   // Session (the link gesture's stages and first-fetch watches)
#include "SmatchetFocusRequest.h"
#include "SmatchetWindowExpand.h"
#if defined(SMATCHET_WITH_AI)
#include "AiTypes.h"
#include "AiOutboundConsent.h"
#endif

#include "imgui.h"

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace smatchet {
namespace diagnostics {
struct SubmitResult; // log-a-bug-github — held by shared_ptr in UiDrawSession
struct AboutInfo;    // about-dialog-help-menu — held by shared_ptr in UiDrawSession
} // namespace diagnostics
namespace ui {
struct LayoutSnapshot; // Ui/SmatchetLayoutUndo.h
} // namespace ui
} // namespace smatchet

struct AttachmentCollectionRequest {
    std::vector<AttachmentDescriptor> Attachments;
};

struct AttachmentPreviewUpdate {
    std::string LocalPath;
    std::string MimeType;
    std::string Filename;
    std::string Url;
    /// Non-empty when the preview download FAILED (P2-H7): applied as the entry's
    /// PreviewError instead of a local path, and the request latch is released so
    /// re-selecting the attachment retries.
    std::string Error;
};

struct AttachmentWindowEntry {
    std::string Filename;
    std::string Url;
    std::string MimeType;
    std::string LocalPath;
    int ImageWidth = 0;
    int ImageHeight = 0;
    std::string PreviewError;
    bool PreviewRequestIssued = false;
    ImTextureData* ThumbnailTextureData = nullptr;
    // S5: a thumbnail decode→upload task is currently in flight for this entry. Set when the
    // decode is launched, cleared by the dispatcher upload callback. Prevents double-kicking the
    // same entry while its decode runs, and lets a rate-limited (saturated) skip retry on a later
    // frame instead of the thumbnail silently never loading.
    bool ThumbnailDecodeInFlight = false;
    /// Pillar 2 (Issue #1925): an off-thread image-header parse is in flight for `LocalPath`.
    /// Set when the parse is kicked, cleared by the dispatcher post-back. Dedupes the per-frame
    /// kick the same way ThumbnailDecodeInFlight does for the decode.
    bool DimensionParseInFlight = false;
    /// A dimension parse for the current `LocalPath` has landed (success OR failure). Gates the
    /// thumbnail decode kick so a parse failure still suppresses the decode, preserving the
    /// ordering the old synchronous parse-then-kick had. Reset whenever `LocalPath` changes.
    bool DimensionParseDone = false;
    /// Bumped every time a download re-assigns `LocalPath`. The parse worker captures it at kick
    /// time and its post-back drops a result whose value moved. Comparing paths alone is not
    /// enough: a re-download to the SAME path is invisible to that comparison, yet its bytes —
    /// and so its dimensions — can differ, and the superseded result would latch
    /// DimensionParseDone and block the re-parse.
    unsigned int DimensionParseGeneration = 0;
};

/// A catalog field that many queued edits share: a bulk job makes one edit per row, and a field with hundreds of
/// options copied into each froze the UI (#2999). Immutable, copied by reference count, and never null.
class SharedTrackerField {
  public:
    SharedTrackerField() : m_field(Empty()) {}
    SharedTrackerField(TrackerField field) : m_field(std::make_shared<const TrackerField>(std::move(field))) {}
    const TrackerField& operator*() const { return *m_field; }
    const TrackerField* operator->() const { return m_field.get(); }

  private:
    static const std::shared_ptr<const TrackerField>& Empty() {
        static const std::shared_ptr<const TrackerField> s_empty = std::make_shared<const TrackerField>();
        return s_empty;
    }
    std::shared_ptr<const TrackerField> m_field;
};

namespace smatchet {
namespace grid {
namespace commit {
struct SuspendSave; // SmatchetGridFieldEditPipeline.cpp
class KeptEditRows; // Ui/KeptEditRows.h
} // namespace commit
} // namespace grid
} // namespace smatchet

struct PendingFieldEdit {
    std::string IssueId;
    SharedTrackerField Field;
    std::vector<std::string> Values;
    /// The long-text editor was in raw mode: `Values[0]` is HTML as the user typed it, not Markdown. The commit request
    /// marks it (TicketFieldEditorLongTextPure::ValuesToSend); here it stays the text the draft store holds.
    bool Preformatted = false;
    /// Original rich payload (ADF JSON or HTML) at the time the user opened the editor.
    /// Persisted alongside the offline queue entry so replay can perform a real 3-way merge:
    ///   base = OriginalRichValue, mine = queued payload, theirs = current server content.
    /// Empty for non-ADF/HTML fields and for edits made before this field was introduced.
    std::string OriginalRichValue;
    /// Long-text editor edits only: the draft scope of the text (empty otherwise) and the text the edit started from.
    /// An edit that could not be saved goes back to the draft store under them (KeepUnsavedLongTextEdit).
    std::string LongTextDraftScope;
    std::string LongTextDraftBase;
    /// Original scalar DISPLAY value (CachedTicket::GetFieldValue) the edit was made from — the
    /// scalar twin of OriginalRichValue. Persisted with the offline queue entry so replay can
    /// detect a concurrent server change for non-rich fields (base vs re-fetched display). Empty
    /// for rich fields (which use OriginalRichValue) and for edits with no captured base. ADR-0016.
    std::string OriginalValue;
    /// True when OriginalValue is a CAPTURED scalar base (even if blank), distinguishing a genuinely
    /// empty captured base from "no base captured" so replay still conflict-checks it. Set at the
    /// QueueEdit choke point for scalar edits, and by a long-text save when the tracker had no rich value; stays
    /// false for an edit with a rich base. See ADR-0016.
    bool HasOriginalValue = false;
    /// The display value the edit replaces, when a refresh changed the cell under its open editor: OriginalValue is
    /// then older, and an undo puts this one back. Only read when HasReplacedValue is set. Never persisted.
    std::string ReplacedValue;
    bool HasReplacedValue = false;
    /// The pane the edit was made in, latched when its pane enqueues it (#2260): the edit is sent to,
    /// queued for and applied in that pane even if focus moves first. Empty = the focused pane at dispatch.
    PendingActionTarget Target;
    /// The bulk field-edit job (UiDrawSession::bulkFieldEditJobs) this row belongs to; 0 = a plain single-cell
    /// edit. The commit result folds back into the job, and the row reports through the job's summary toast
    /// instead of one toast per row. Never persisted: an offline-queue replay reports through the replay path.
    std::uint64_t BulkJobId = 0;
    /// True for the inverse edit an undo queues: its commit pushes no second undo toast, and its success toast reads
    /// "Undone". Never persisted.
    bool IsUndo = false;
    /// True for the edit a redo queues: its success toast reads "Redone" and offers Undo. Never persisted. Neither
    /// an undo's nor a redo's edit ends the pane's redo chain.
    bool IsRedo = false;
    /// The grid undo history entry (UiDrawSession::gridUndo) this edit belongs to; 0 = not recorded. Stamped when the
    /// entry is pushed so the commit result finds it (an empty display after a clear cannot serve as the marker).
    std::uint64_t UndoEntryId = 0;
};

/// The grid's "Set <Field> for N rows" popup (SmatchetBulkFieldEditPopup.cpp): filled by the cell context menu,
/// drawn by the pane the click came from. In-memory only; one request at a time (a modal popup).
struct BulkEditPopupRequest {
    enum class Stage { Pick, Confirm };
    bool Active = false;
    bool OpenPending = false;    ///< the popup was just requested: open it on the next draw
    bool ConfirmPending = false; ///< the confirm popup is to be opened on the next draw
    Stage CurrentStage = Stage::Pick;
    std::string PaneId;                 ///< the pane the user acted in
    std::string ClickedIssueId;         ///< the row whose cell was right-clicked (its project scopes the option list)
    TrackerField Field;                 ///< the clicked column's catalog field
    std::string FieldCatalogProjectKey; ///< the project Field's catalog was fetched for ("" = unscoped), copied with it
    std::vector<std::string> IssueIds;  ///< the selected issues, resolved when the menu item was clicked
    std::string PaneCacheKey; ///< the pane's cache backend key (the recent-picks scope), copied from the menu ctx
    // Draw-time state, rebuilt when the popup opens.
    smatchet::grid::bulk::BulkFieldEditJob Preview; ///< rows with before-values and pre-flight skips; no values yet
    smatchet::grid::bulk::BulkMode Mode = smatchet::grid::bulk::BulkMode::Replace;
    std::vector<std::string> Picked;        ///< multi-value fields: the ticked option ids
    std::vector<std::string> PendingValues; ///< the values waiting for the confirm step
    bool EmptiesCells = false;              ///< the write waiting for the confirm step empties a cell (EmptiesAnyCell)
    bool Clear = false;                     ///< the pending apply clears the field
    bool RequiredOnRows = false;            ///< a row's issue type requires the field, so it cannot be cleared
    std::string FreeText;                   ///< date / text / number / duration fields: the typed value ("" clears)
    smatchet::ui::DialogScopeState Scope;   ///< the picker dialog's keyboard state (Esc cancels, the caret returns)
    smatchet::ui::DialogScopeState ConfirmScope; ///< the confirm step's, a dialog of its own
    std::vector<std::string> LabelSuggestions;   ///< labels fields: the labels offered, refreshed while open
    std::vector<std::string> LabelProjectKeys;   ///< labels fields: the projects the selected rows are in
    /// The status field only: one transitions query per row the job will touch, taken when the popup opens (project,
    /// issue type and current status of the row), so the picker offers the moves every one of them allows.
    std::vector<TransitionsQuery> StatusQueries;
    /// The status picker's list, recomputed every few frames rather than every frame (a selection can hold
    /// thousands of rows): the statuses every row can move to, and where the least live row's list came from.
    struct StatusPickCache {
        bool Valid = false;          ///< computed at least once since the popup opened
        bool Applicable = false;     ///< the tracker has transitions; false = the catalog's list stands
        int Frame = 0;               ///< ImGui frame of the last recompute
        std::size_t FetchCursor = 0; ///< next row a live fetch may start from (rows take turns)
        /// The pane snapshot the row queries were last rebuilt from (held; the same snapshot needs no rebuild).
        std::shared_ptr<const void> QuerySnapshot;
        /// Large selections: the one row per (project, issue type, status) group whose live fetch teaches the rest.
        std::unordered_map<std::string, std::string> GroupRep;
        std::vector<TrackerFieldOption> Options;
        smatchet::statuscombo::StatusOptionsSource From = smatchet::statuscombo::StatusOptionsSource::Live;
        smatchet::offline::DataFreshness Freshness = smatchet::offline::DataFreshness::Fresh;
    };
    StatusPickCache StatusCache;
};

/// A keyboard bulk write (Ctrl+Enter, fill-down, a paste) waiting for its "Apply to N rows?" answer: parked by
/// RequestBulkFieldEdit, drawn by DrawGridBulkDialogs in the pane it came from. In-memory only; one at a time.
struct PendingBulkConfirm {
    bool Active = false;
    bool OpenPending = false; ///< the dialog was just requested: open it on the next draw
    std::string PaneId;
    std::vector<smatchet::grid::bulk::BulkColumnWrite> Columns;
    int ToWrite = 0;     ///< cells that will be written, as of the request
    int Skipped = 0;     ///< cells that will be left alone, as of the request
    int NotUndoable = 0; ///< cells whose old value Ctrl+Z could not write back
    bool Clears = false; ///< a cell is emptied (EmptiesAnyCell), as of the request
    smatchet::ui::DialogScopeState Scope;
};

struct FieldEditCommitResult {
    enum class Kind { Failed, SavedOnline, QueuedOffline };
    Kind CommitKind = Kind::Failed;
    bool Ok = false;
    std::string Error;
    FieldEditResult ApplyResult;
    /// QueuedOffline only: a live request failed with a retryable error first (the tracker just
    /// dropped), so the UI asks for a connectivity probe now.
    bool QueuedAfterTransportFailure = false;
    /// Failed only: the tracker may have applied the edit, or may still (FieldEditCommitOutcome::Unconfirmed).
    bool Unconfirmed = false;
    std::int64_t QueueId = 0;    ///< QueuedOffline only: the row in the offline queue
    bool HeldForAccount = false; ///< QueuedOffline only: see FieldEditCommitOutcome
    bool HeldForSite = false;    ///< QueuedOffline only: see FieldEditCommitOutcome
};

struct FieldCatalogFetchResult {
    bool Ok = false;
    std::string BackendKey;
    /// Project key this catalog was scoped to (resolved from the active-view JQL). The grid
    /// completion hands it to AppController::ApplyGridFieldCatalogResult, which keys the snapshot by it
    /// (the project-scoped cache entry carries component options) and pins it with the catalog.
    /// Empty when the JQL resolves no project (unscoped fetch).
    std::string ProjectKey;
    std::vector<TrackerField> Fields;
    std::vector<TrackerComponent> Components;
    std::vector<TrackerIssueTypeCreateMeta> IssueTypeMeta;
    std::vector<TrackerUser> Users;
    /// Users serialized for the lookup cache on the fetch worker (Pillar 6), so the UI thread only
    /// hands the string to a save worker; empty when there is nothing to save.
    std::string UsersPayloadJson;
    /// Cache backend namespace of the pane that started the fetch (where the users are saved).
    std::string CacheBackendKey;
    std::string Error;
    /// Transport-shaped failure per the fetch TrackerError's IsRetryable() — drives the
    /// snapshot-restore vs hard-clear branch in HandleFieldCatalogError. Stays false for the
    /// backend-missing / unsupported / exception paths (config- and bug-class).
    bool ErrorTransient = false;
    std::string Warning;
};

/// The grid's catalog fetch: fills `result`, which the UI thread applies. Sends requests, so it runs on a worker only.
void FetchGridFieldCatalogInto(FieldCatalogFetchResult& result, const TrackerConfig& fetchCfg,
                               const std::string& activeViewJql, const std::shared_ptr<ITrackerBackend>& latchedBackend,
                               const std::string& cacheBackendKey);

/** Worker-built snapshot for Backend Audit window (applied on UI thread). */
struct AuditDisplayCachePayload {
    std::vector<nlohmann::json> Events;
    std::vector<std::string> FullJson;
    std::vector<std::string> DataJson;
    std::vector<std::string> SearchLower;
    std::string ReadError;
};

enum class CellWriteState { Saving, Success, Error };

/// Appearance change that requires a full window-layout reset (Panel Position / Move
/// Primary Side Bar). None: a plain reset. Namespace-scope (not nested in UiDrawSession) so SmatchetUI.h can
/// name it in member signatures against the forward-declared session.
enum class PendingLayoutResetAction { None, PanelBottom, PanelRight, SwapPrimarySideBar };

/// Which Preferences category the left nav rail (or the narrow-width combo)
/// has selected. Set by the rail/combo click handler in drawPreferencesWindow;
/// the right pane switches on it to draw that category's sections. Values are
/// the 8 categories of SmatchetPrefsSchema::Categories(); the enumerator order
/// is NOT the rail order (the rail's own entry table owns that) — Tracker leads
/// here only so the zero value is the first-run backend gate's category.
enum class PreferencesCategory : std::uint8_t {
    Tracker = 0,
    General,
    Appearance,
    Connections,
    AiVoice,
    Editing,
    Shortcuts,
    Annotate,
};

struct CellWriteFeedback {
    CellWriteState State = CellWriteState::Saving;
    std::string Message;
    int FramesRemaining = 0;
    /// On Error: the value the user typed (the edit's first value), so reopening the cell puts it back in the editor
    /// with the message under it instead of losing it. Cleared by the next commit or Esc on that cell.
    std::string RejectedValue;
};

/// What an undo needs that the pure history does not carry: the pane's target and the tracker field of each change.
/// Keyed by the history entry id; dropped once the entry leaves the history.
class AppController;

struct GridUndoContext {
    PendingActionTarget Target;
    TrackerField Field;
    AppController* App =
        nullptr; ///< the controller that made the edit; the bulk summary toast's Undo needs it (non-owning)
    std::uint64_t ToastUndoId = 0; ///< the live toast's Undo button for this entry (0 = none); taken off with it
};

/// Reusable JQL/filter editor state — buffer + autocomplete bookkeeping for one
/// query-input surface. The dashboard Views editor owns
/// an independent instance so their in-flight async user-search request-ids never
/// collide (a shared id let one surface's stale completion clobber the other's).
struct JqlEditorState {
    /// Grows with the query (SmatchetInput::GrowingText draws it), so a long one is never cut.
    std::string buf;
    /** Last cursor/selection from JQL InputText callback (for autocomplete). */
    int jqlAcpLastCursor = 0;
    int jqlAcpLastSelectionStart = 0;
    int jqlAcpLastSelectionEnd = 0;
    /** Pending replace from autocomplete (applied inside InputText callback). */
    int jqlAcpReplaceStart = -1;
    int jqlAcpReplaceEnd = -1;
    std::string jqlAcpReplaceText;
    bool jqlAcpApplyReplace = false;
    /** If >= 0, override the post-insert cursor to this many bytes INTO the replace text
     *  (used by JQL function suggestions like `membersOf("…")` so the caret lands between
     *  the parens). -1 = default behaviour (cursor at end of inserted text). */
    int jqlAcpReplaceCaretOffset = -1;
    int jqlAcpListSelected = -1;
    /** Set after JQL apply from popup; next frame: refocus JQL so typing continues. */
    bool jqlAcpWantsJqlInputFocus = false;
    bool jqlAcpScrollToSelected = false;
    /** After inline apply: force cursor to BufTextLen for N more CallbackAlways passes so ImGui scrolls to end. */
    int jqlAcpCaretSnapFramesRemaining = 0;
    /** Set from JQL InputText callback when Enter pressed with no autocomplete rows; UI runs Apply JQL. */
    bool jqlWantsApplyFromEnter = false;
    /** Esc closed suggestion list until focus leaves input. */
    bool jqlAcpListDismissed = false;
    /** The queued replacement is a whole query: once it is in the buffer, apply it. */
    bool jqlAcpCommitAfterReplace = false;
    /** Screen rectangle of the suggestion popup as drawn this frame; both zero while it is closed. */
    ImVec2 jqlAcpPopupMin;
    ImVec2 jqlAcpPopupMax;
    /** Debounced Jira user search (hybrid async on main thread). */
    uint64_t jqlAcpUserSearchRequestId = 0;
    double jqlAcpUserSearchFireAt = 0.0;
    uint64_t jqlAcpUserSearchArmedId = 0;
    std::string jqlAcpUserSearchQuery;
    std::vector<QuerySuggestion> jqlAcpAsyncUserItems;
    std::string jqlAcpAsyncUserError;
    /** The user search for the typed value is held because the tracker is offline. */
    bool jqlAcpUserSearchPaused = false;

    /// JQL @-mention worker-thread search (Pillar 2 — finding #3). When set, the result of
    /// `SearchUsersByQuery` is pending in `jqlAcpUserSearchFuture`; polled per-frame via
    /// `wait_for(0ms)` and reduced into the items vector on completion.
    /// `jqlAcpUserSearchInFlightId` identifies which request the future belongs to so a
    /// stale completion (user typed a new query) is discarded.
    struct JqlUserSearchResult {
        bool Ok = false;
        /// The box's pane had lost the focus when the search ended: a failure is no answer, and the search is sent
        /// again.
        bool PaneLeft = false;
        std::vector<TrackerUser> Users;
        std::string Error;
    };
    std::future<JqlUserSearchResult> jqlAcpUserSearchFuture;
    uint64_t jqlAcpUserSearchInFlightId = 0;

    /// Users named by a completed @-mention search, kept past the popup so the readable
    /// echo under the query bar can still name an account the cached catalog never held
    /// (the search reaches the whole site; the catalog only holds the project's users).
    /// Bounded — oldest entries drop once the cap is hit.
    std::vector<TrackerUser> jqlAcpSearchResolvedUsers;
    /// By-accountId resolve for the readable echo (same worker-thread pattern as the
    /// @-mention search above). A saved view restored at startup, or a pasted clause,
    /// carries ids no session search has named and the project catalog may not hold —
    /// this side-channel asks the backend for exactly those ids. `jqlIdResolveAttempted`
    /// keeps ids we already asked about (found or not) so an id the backend does not know
    /// is fetched once per session, not once per keystroke; `jqlIdResolveScanSource`
    /// memoises the per-frame scan the same way the name-rewrite memo does.
    std::future<JqlUserSearchResult> jqlIdResolveFuture;
    bool jqlIdResolveInFlight = false;
    std::vector<std::string> jqlIdResolveAttempted;
    std::string jqlIdResolveScanSource;
    bool jqlIdResolveScanValid = false;
    /// Failure handling: a failed lookup un-attempts its ids and retries with backoff —
    /// the FIRST tick often races backend init at startup, and giving up there would leave
    /// a restored view's ids unnamed all session. Bounded so a genuinely broken config
    /// stops costing an HTTP call: after `kJqlIdResolveMaxFailures` the ids stay attempted.
    std::vector<std::string> jqlIdResolveInFlightIds;
    /// The lookup in flight was started for an earlier owner or site of this editor: drop its answer.
    bool jqlIdResolveDiscard = false;
    double jqlIdResolveRetryAt = 0.0;
    int jqlIdResolveFailures = 0;
    std::string jqlIdResolvePaneKey; ///< the pane key the fields above belong to

    /// Memo for the in-place id→name buffer rewrite. `jqlNameRewriteSource` is the exact
    /// (post-rewrite) buffer content the last pass ran on; the `jqlNameRewriteCatalog*` /
    /// `jqlNameRewriteFields*` pairs identify the user- and field-catalog snapshots it
    /// resolved against (fields gate WHICH value positions rewrite), so the transform runs
    /// on a real change only and a steady frame costs one string compare plus scalar
    /// compares (Pillar 1). The search-resolved list is not keyed here — it clears
    /// `jqlNameRewriteValid` directly when it changes. `jqlBufSemanticRewrite` latches when
    /// a rewrite actually mutated `buf`; the views dirty-compare consumes (reads + clears)
    /// it so the cosmetic rewrite never marks the view dirty.
    std::string jqlNameRewriteSource;
    const void* jqlNameRewriteCatalogData = nullptr;
    size_t jqlNameRewriteCatalogSize = 0;
    const void* jqlNameRewriteFieldsData = nullptr;
    size_t jqlNameRewriteFieldsSize = 0;
    bool jqlNameRewriteValid = false;
    bool jqlBufSemanticRewrite = false;
};

/// Per-edge-panel drag-to-hide / drag-to-reveal state (SmatchetBottomPanelDrag.cpp). One
/// instance per panel the driver serves (bottom panel, Views column, primary and secondary
/// side bars). "Extent" is the panel's size along its drag axis: height for the bottom
/// panel, width for the side columns.
struct EdgePanelDragState {
    /// Layout keys of the panel tabs that were open when the panel was hidden, so
    /// revealing it restores the same tab set (empty -> the bottom panel reveals its Log;
    /// a side column has no fallback and shows no reveal grip).
    std::vector<std::string> restoreKeys;
    /// Panel extent (px) captured at hide time, re-applied on reveal.
    float restoreExtent = 0.0f;
    /// Extent (px) to write into the node's SizeRef while the countdown below runs.
    float pendingExtent = 0.0f;
    /// Frames left to (re)apply pendingExtent after a reveal — the node is rebuilt
    /// asynchronously over a couple of frames (same idea as layoutForceDefaultsFrames).
    int applyFrames = 0;
    /// ImGuiID of the dock splitter directly before the panel while the user drags it
    /// (0 when no such drag is live).
    ImGuiID splitterDragId = 0;
    /// True while the live splitter drag sits inside the hide band — releasing now hides
    /// the panel (the release-to-hide overlay hint is up).
    bool hideArmed = false;
    /// True while a reveal-grip drag is resizing the freshly reopened panel; cleared on
    /// mouse release.
    bool revealDragActive = false;
    /// Largest extent the live reveal drag reached — release-in-band only cancels the
    /// reveal when the drag genuinely opened the panel first (see
    /// SmatchetBottomPanelDragPure::ShouldCollapseOnRevealRelease).
    float revealPeakExtent = 0.0f;
    /// Mouse position along the drag axis at reveal-grip press, for the open-threshold test.
    float revealDragStart = 0.0f;
    /// Side columns: mouse position across the drag axis at press, for the
    /// horizontal-vs-vertical commit test (SmatchetBottomPanelDragPure::RevealDragCommits).
    float revealDragStartCross = 0.0f;
    /// Side columns: a press landed in the reveal strip and the drag has not committed yet.
    bool revealArmed = false;
    /// Stamp from UiDrawSession::edgePanelCollapseCounter when this panel last hid tabs;
    /// among coincident reveal grips the most recently collapsed panel wins.
    unsigned collapseSeq = 0;
};

/// The text of the tracker connection fields: domain, email, token, tracker type, Plane URL, workspace and key.
using TrackerConnectionText = std::array<std::string, 7>;

struct UiDrawSession {
    bool cfgInitialized = false;
    TrackerConfig cfg;

    // ---- Dual-UI mode (dual-ui-mode-desktop-mobile plan) ----
    // Resolved once per frame at the top of SmatchetUI::Draw via drawResolveUiMode.
    // `effectiveUiMode` is the single source of truth AND the hysteresis carry: in
    // Auto mode it survives across frames so the 720/860 dead band holds the last
    // decision instead of flapping. mobilePage/mobileDrawerOpen are the mobile
    // shell's per-session view state; the two *Seeded flags reset on the
    // Mobile->Desktop edge so re-entering Mobile re-applies the saved/seeded layout.
    EffectiveUiMode effectiveUiMode = EffectiveUiMode::Desktop;
    MobilePage mobilePage = MobilePage::Grid;
    bool mobileDrawerOpen = false;
    bool mobilePageSeeded = false;
    // The Details pane of the mobile Grid page: shown, asked for by a tap on a ticket's key cell (it opens once the
    // finger is up), and the frames left in which the list keeps that ticket in view while it shrinks.
    bool mobileDetailsOpen = false;
    bool mobileDetailsRequested = false;
    int mobileDetailsRevealFrames = 0;
    // mobileDockSeeded doubles as the "mobile ini session active" latch: set true on the
    // Desktop->Mobile edge when the shell detaches io.IniFilename (so ImGui stops auto-saving
    // the desktop imgui.ini) and routes WantSaveIniSettings to imgui_mobile.ini; cleared at
    // END-OF-FRAME on the Mobile->Desktop edge after the desktop ini is re-attached + reloaded,
    // so desktop windows first submit on the next frame against a live dock tree. See slice 5.
    bool mobileDockSeeded = false;
    // True between mobile entry and the first MobileContentDock submit when the saved imgui_mobile.ini
    // has no docked ticket list: triggers the one-shot DockBuilder seed (grid list / detail vertical split).
    bool mobileDockNeedsSeed = false;
    // Host-owned desktop imgui.ini path pointer captured on the Desktop->Mobile edge so the exact
    // pointer is restored to io.IniFilename on the way back (re-attaches ImGui's desktop auto-save).
    const char* savedDesktopIniFilename = nullptr;

    /// Merge-conflict resolution modal for offline field edits. See docs/plans/rich-text-editing-v2-remaining.md PR-F.
    bool showConflictResolveModal = false;
    std::int64_t conflictResolveDbId = 0; ///< DB id of the pending_field_edit with the conflict.
    std::string conflictContextJson;      ///< JSON blob: {base,mine,theirs,richKind}
    std::string conflictBackendKey;       ///< Tracker site key the conflicted edit was queued for.
    std::string conflictEditKey;          ///< Hash of site, issue, field and payload: tells queued edits apart.
    /// Editor buffer for the "resolved" pane in the conflict modal (~64 KB, lazy-allocated).
    std::vector<char> conflictResolveBuf;
    std::string conflictResolveError; ///< Re-queue failure displayed without discarding the edited value.

    /// The appearance change the pending layout reset applies (Panel Position / Move Primary Side Bar — the
    /// targeted DockBuilder re-dock stays deferred).
    PendingLayoutResetAction pendingLayoutResetAction = PendingLayoutResetAction::None;

    bool showPreferences = false;
    /// Selected Preferences category (left nav rail / narrow-width combo).
    /// Persists across frames; defaults to Tracker.
    PreferencesCategory preferencesCategory = PreferencesCategory::Tracker;
    /// Jira site host whose Tracker row Preferences brings into view once ("" when none); in memory only.
    std::string preferencesRevealJiraHost;
    /// Settings-search box atop the Preferences window (UX critique M4). The query
    /// feeds prefsFilter, which hides non-matching widgets in place across every
    /// category — no jump chips, no per-tab keyword index.
    std::string prefsSearch;
    /// Live in-place settings filter, driven by prefsSearch each frame from
    /// drawPreferencesWindow. Inactive (shows everything) while the query is empty.
    PreferencesFilter prefsFilter;
    /// Does the live global query hit at least one keybinding row? Cached in
    /// drawPreferencesWindow (the answer is needed before the nav rail draws, and
    /// again later by the keybindings table itself). Recomputed only on the edges
    /// that can change it — a filter recompute (query edit / language switch) or a
    /// binding mutation (prefsKeybindRowsMatchDirty) — because the scan takes the
    /// command-registry lock and folds every row's label, which is real per-frame
    /// cost while a query is merely *held*. False while the filter is inactive.
    bool prefsKeybindRowsMatchQuery = false;
    /// Set by the keybindings editor whenever it mutates the binding list (rebind,
    /// clear, enable toggle, add, reset) so the cached scan above reruns next frame.
    bool prefsKeybindRowsMatchDirty = true;
    /// Last SmatchetUI::KeybindingRevision() the scan above ran against. Bindings are
    /// also mutated from OUTSIDE the Preferences editor — the toolbar / command-palette
    /// quick-bind — which never touches the flag above, so the cache went stale and the
    /// Shortcuts section disagreed with its own "showing N of M" readout. Comparing the
    /// revision each frame catches every mutation, since they all pass MarkKeybindingsDirty().
    unsigned int prefsKeybindRowsMatchRevision = 0;
    /// Collapsed PrefsSection ids, persisted as the comma-joined
    /// cfg.PreferencesCollapsedSections string. Parsed lazily on first
    /// Preferences draw (prefsCollapsedLoaded latch) — cfg is loaded after
    /// session construction.
    std::set<std::string> prefsCollapsedSections;
    bool prefsCollapsedLoaded = false;
    /// Nav presentation this frame: false = left rail, true = category combo
    /// (narrow width / mobile). Hysteresis state for ResolvePrefsNavUseCombo.
    bool prefsNavCombo = false;
    /// Set when the Preferences window is closed while the Tracker tab holds unsaved
    /// credential edits (P2-H3): the window reopens and this opens the Save & Sync /
    /// Discard / Keep-editing guard modal.
    bool prefsTrackerCloseGuardOpen = false;
    /// Tracker-tab "Test connection" probe state (P2-M12). InFlight set on the UI
    /// thread at click; cleared by the worker's PostToMainThread completion. Kind:
    /// 0 = none, 1 = ok, 2 = warning (transport), 3 = error (auth/config).
    bool trackerPrefsTestInFlight = false;
    std::string trackerPrefsTestResult;
    int trackerPrefsTestResultKind = 0;
    /// Probe generation: bumped on every probe start AND on Preferences close, so a
    /// completion from a superseded/abandoned probe can't overwrite fresh state.
    int trackerPrefsTestGen = 0;
    /// TrackerSetupPure::CredentialFingerprint of the credentials a probe last returned
    /// AuthenticatedReachable for. Written only on the Kind==1 completion; compared against
    /// a fresh fingerprint of the live buffers at Save & Sync, which clears first-run
    /// read-only ONLY on a match. Without it, probing green, then editing the token, then
    /// saving would unlock on an unverified value. Empty = nothing verified this session.
    std::string trackerPrefsTestVerifiedFingerprint;
    /// CredentialFingerprint of the values the last completed probe tested, whatever its
    /// verdict. Unlike the one-shot verified pin above it survives the save, so the Tracker
    /// page can say "Credentials changed since last test" under a verdict that no longer
    /// describes the fields on screen (INPUT_UX_AUDIT #76). Cleared with the verdict.
    std::string trackerPrefsTestProbedFingerprint;
    /// The running probe was started by "Connect" (first-run setup): a green verdict for
    /// the same probe generation sets trackerPrefsConnectSavePending (#76).
    bool trackerPrefsConnectAfterProbe = false;
    /// Set by a green Connect probe; drawPreferencesWindow consumes it after the body has
    /// drawn and runs the Save & Sync path when the buffers still match the verified pin.
    bool trackerPrefsConnectSavePending = false;
    /// "Skip for now (read-only)" was pressed this session (INPUT_UX_AUDIT #83). Never
    /// persisted and never written into BackendHasBeenReachable: it only lifts the first-run
    /// menu lock (TrackerSetupPure::FirstRunMenuLocked); tracker-dependent surfaces keep
    /// reading BackendHasBeenReachable.
    bool trackerSetupSkipped = false;
    /// One-frame focus latch for the Preferences window. Set true by the menu-bar
    /// item; the window consumer calls `ImGui::SetWindowFocus()` and clears it.
    /// Drives the always-reveal-on-menu-click contract (AGENTS.md).
    bool requestPreferencesFocus = false;
    /// Frames the latch above has been held while selectDockedTab kept missing (the
    /// window has not run its first Begin yet). Bounded by
    /// SmatchetUI::kFocusRequestRetryFrames — see Ui/SmatchetFocusRequest.h.
    int requestPreferencesFocusRetries = 0;
    bool showViewsDashboard = true;
    bool requestActiveProjectFocus = false;
    bool requestViewsDashboardFocus = false;
    bool showPerformance = false;
    /// One-frame focus latch for the Performance window. See `requestPreferencesFocus`.
    bool requestPerformanceFocus = false;
    bool showAnnotateAnalysis = false;
    bool showBulkImport = false;
    /// One-frame focus latch for the Bulk Import window. See `requestPreferencesFocus`.
    bool requestBulkImportFocus = false;
    bool showBulkExport = false;
    /// One-frame focus latch for the Bulk Export window. See `requestPreferencesFocus`.
    bool requestBulkExportFocus = false;
    bool showAuditTrail = false;
    /// Plan-doc viewer window. Toggled from Windows → Plan Docs and via
    /// `view.toggle.plan_doc_viewer`. Read-only markdown viewer backed by
    /// SmatchetPlanDocViewerUi over docs/plans/{active,shipped}/*.md + docs/adr/*.md, plus
    /// externally opened files (drag-and-drop / "Open..." dialog).
    bool showPlanDocViewer = false;
    /// One-frame focus latch for the Plan-doc viewer. See `requestPreferencesFocus`.
    bool requestPlanDocViewerFocus = false;
    /// One-frame request from the Plan-doc viewer's "Open..." button. Consumed at
    /// the DrawPlanDocViewer call site in SmatchetUI.cpp, which routes it through
    /// AppController::RequestOpenFilePaths (the viewer TU stays off the
    /// AppController fan-in list) and feeds picks to PlanDocViewerOpenExternalFiles.
    bool requestPlanDocOpenFileDialog = false;
    /// True once a host open-file-dialog handler is installed (Win32 today — see
    /// the SetOpenFilePathsHandler block in SmatchetUI.cpp). The viewer hides its
    /// "Open..." button while false, so platforms without a dialog never show a
    /// button that silently does nothing.
    bool openFileDialogAvailable = false;
    bool requestAuditTrailFocus = false;
    /// User Info window (SmatchetUserInfoUi). Opened from the grid right-click
    /// menu on user-type cells; dock tab X / Escape clears this.
    bool showUserInfo = false;
    /// One-frame focus latch for the User Info window. See `requestPreferencesFocus`.
    bool requestUserInfoFocus = false;
    /// Retry counter for the latch above. See `requestPreferencesFocusRetries`.
    int requestUserInfoFocusRetries = 0;
    /// Staged open/retarget request (SmatchetUserInfoUi::Open writes these;
    /// DrawWindow consumes them next frame via adoptPendingRequest).
    bool userInfoRequestPending = false;
    std::string userInfoSourcePaneId;
    std::string userInfoDisplayName;
    std::string userInfoEmail;
    std::string userInfoAccountId;
    /// Host-wired: "Add to view query" from the User Info window's issue-key
    /// context menu (paneId, issueKey) — SmatchetUI binds this to
    /// userInfoAddToQuery so the popup TU stays decoupled from view plumbing.
    std::function<void(const std::string& paneId, const std::string& issueKey)> onUserInfoAddToQuery;
    /** When false, the Log window is hidden (dock tab X sets this; reopen from Settings). */
    bool showLogWindow = true;
    /// One-frame focus latch for the Log window. See `requestPreferencesFocus`.
    bool requestLogFocus = false;
    /** Notification Center (toast-history log, ticket-change-monitor S3). Opened by the Windows
     *  menu, the `notifications` command, or a transient toast click (consumed in
     *  SmatchetUI::Draw via SmatchetToastManager::ConsumeOpenCenterRequest); closed via the X. */
    bool showNotificationCenterWindow = false;
    /// One-frame focus latch for the Notification Center. See `requestPreferencesFocus`.
    bool requestNotificationCenterFocus = false;
    /** Issues that left a view. Opened from the menu, `view.toggle.left_view_history`, or a departures toast. */
    bool showLeftViewHistory = false;
    /// One-frame focus latch for the left-view history. See `requestPreferencesFocus`.
    bool requestLeftViewHistoryFocus = false;
    int layoutForceDefaultsFrames = 0;
    std::unordered_set<std::string> pendingReDockWindows;
    /// Latch set when a layout reset is requested MID-FRAME (menu bar, command dispatch).
    /// The heavy dock work (LoadIniSettingsFromMemory + force-redock) must run at
    /// end-of-frame, never inline — a mid-frame LoadIni defers the node-tree rebuild to the
    /// next NewFrame while the same-frame redock corrupts the stale tree (orphans 0x02/0x04/
    /// 0x08). drawEndOfFramePersistence drains this via SmatchetUI_ApplyDeferredLayoutReset.
    bool pendingLayoutReset = false;
    bool pendingLayoutResetOffersUndo = true; ///< false for a reset the user did not ask for
    /// Set by the Undo of a layout reset; drained at the same end-of-frame point, for the same reason.
    std::shared_ptr<const smatchet::ui::LayoutSnapshot> pendingLayoutRestore;
    /// Per-window "expand over the whole workspace" toggle state (SmatchetWindowExpand.h).
    SmatchetWindowExpand::WindowExpandState windowExpand;

    // --- Edge-panel drag-to-hide / drag-to-reveal (SmatchetBottomPanelDrag.cpp) ---
    /// Bottom panel (restoreKeys empty -> the Log is revealed on a grip drag).
    EdgePanelDragState bottomPanelDrag;
    /// Right-hand columns: Views column, primary / secondary side bars. Each holds the tabbed
    /// set it hid; they have no fallback, so an empty restoreKeys means no reveal grip.
    EdgePanelDragState viewsColumnDrag;
    EdgePanelDragState primarySideBarDrag;
    EdgePanelDragState secondarySideBarDrag;
    /// Session-wide collapse counter feeding EdgePanelDragState::collapseSeq.
    unsigned edgePanelCollapseCounter = 0;

#if defined(SMATCHET_WITH_LUA_AUTOMATION)
    /** Scripting window; dock tab close clears this; reopen from Automation -> Scripts & Actions.... */
    bool showLuaAutomationWindow = true;
    bool requestLuaAutomationFocus = false;
    /** When true, the next draw selects the Scripts editor tab (not Tools & Actions). */
    bool requestScriptingEditorTabFocus = false;
#endif

#if defined(SMATCHET_WITH_MCP)
    /** MCP status / endpoints / activity; reopen from Automation -> Agent Bridge (MCP).... */
    bool showMcpServerWindow = false;
    bool requestMcpServerFocus = false;
#endif

#if defined(SMATCHET_WITH_AI)
    // Smatchet Assistant side panel. Hydrated from `cfg.AssistantPanelOpen` on
    // first frame and round-tripped through ConfigManager::Save on user toggles.
    // Stream/history/cancel state is per-process — never persisted. Dock side
    // (`cfg.AssistantPanelOnSecondarySide`) governs which side bar the docked
    // window attaches to; `assistantPendingSideSwap` is a one-frame latch driven
    // by the swap button so the next `ImGui::Begin` reseats the dock id.
    bool assistantPanelOpen = false;
    bool requestAssistantFocus = false;
    bool assistantPendingSideSwap = false;
    /// Session-only record of the side the panel ACTUALLY docked to when
    /// ApplyAssistantDocking's fallback fired (the requested side bar was not live).
    /// -1 = no fallback in effect. NEVER persisted — writing the fallback into
    /// cfg.AssistantPanelOnSecondarySide destroyed the user's stored preference with no
    /// UI path back, because the swap button is disabled in exactly that state. See
    /// AiAssistantSideFallbackAfterDock / AiAssistantEffectiveOnSecondary in
    /// Ui/SmatchetAiAssistantUi_detail.h.
    int assistantSideFallback = -1;
    std::vector<AiMessage> assistantHistory;
    /// Parallel to `assistantHistory`: `assistantHistoryRowIds[i]` is the SQLite row
    /// id assigned to `assistantHistory[i]` by `LocalCacheManager::AppendChatMessage`.
    /// Sentinel `-1` means "append in flight; worker hasn't reported the row id back
    /// yet". Pin-toggle posts no-op on `-1` (the row isn't durable yet); on the next
    /// hydrate the message reloads with its post-restart row id. Kept parallel by
    /// every `assistantHistory.push_back(...)` site — see Phase 3.6.
    std::vector<std::int64_t> assistantHistoryRowIds;
    /// False until `HydrateFromConfigOnce` (or its async tail) finishes loading
    /// persisted history from the SQLite cache. `dispatchSend` + pin-toggle no-op
    /// when false so a Send during the hydrate window doesn't interleave a new
    /// message into the about-to-be-replaced vector.
    bool assistantHistoryHydrated = false;
    /// The last read of the stored history failed: rows may exist that this session never showed, so clearing the
    /// conversation leaves all stored ones alone until a later read works.
    bool assistantHistoryLoadFailed = false;
    /// Pinned-bookmark scroll-to-message latch. `-1` = no pending jump; otherwise an
    /// index into `assistantHistory`. `DrawHistoryArea` reads + clears on consumption.
    /// (Phase 6 of ai-chat-claude-desktop-parity; Phase 3 only seeds the field so the
    /// dispatch_send + hydrate paths can compile against the post-Phase-6 shape.)
    int assistantScrollToMessageIndex = -1;
    /// `now < assistantCopyToastUntilMs` → render the 1-line copy-confirmation strip.
    /// Set by the Copy SmallButton; auto-dismisses on time-out. (Phase 7 surface;
    /// seeded here so the hydrate field cluster lives in one place.)
    std::int64_t assistantCopyToastUntilMs = 0;
    std::string assistantCopyToastLabel;
    std::string assistantInputBuf;
    std::string assistantStreamBuf;
    bool assistantInFlight = false;
    bool assistantLastTurnComplete = false; // IAiAssistantUiState::AssistantLastTurnComplete
    /// Cancel atom for the in-flight turn. UI thread sets to true via
    /// `AiAssistantController::Cancel`; worker's `WriteCallback` polls and
    /// aborts. Default-null; controller allocates a fresh atom per Submit.
    std::shared_ptr<std::atomic<bool>> assistantCancel;
    std::string assistantLastError;
    /// Stashed per-block rows for the first-send outbound-context consent modal,
    /// measured once when the gate fires (DispatchAiSend) and read each frame the
    /// modal is open. Empty when the modal is not pending. Drives the disclosure
    /// list + total-bytes line; the gate decision itself reads
    /// `cfg.AssistantOutboundConsentShown` via `ShouldRequireOutboundConsent`.
    std::vector<smatchet::ai::OutboundConsentBlockRow> assistantConsentRows;
    /// True while the history view is scrolled to the bottom — streaming new
    /// tokens auto-pin to tail; scrolling up releases the pin until the user
    /// scrolls back down.
    bool assistantAutoScrollAtTail = true;
    /// Monotonic per-turn id. Incremented on Send; the controller passes this
    /// value back through every MainThreadDispatcher callback so the UI thread
    /// can drop stale tokens (Cancel + immediate Send must not let the first
    /// turn's tail bytes corrupt the second turn's stream).
    std::uint64_t assistantTurnGen = 0;
    /// Per-session Model + Effort overrides (chat-window header Combos). Empty
    /// = use Preferences-saved value. Not persisted across runs — the user
    /// re-picks per session as a transient experiment. AiAssistantController
    /// reads these via the Submit() overload's modelOverride/effortOverride
    /// arguments at Send time.
    std::string assistantPerTurnModel;
    std::string assistantPerTurnEffort;

    // --- Assistant Preferences tab: Test-connection async probe state. ---
    // Mirrors Phase B's cancel-atom + MainThreadDispatcher hand-off shape. The
    // worker thread is detached; it constructs a fresh IAiClient, runs
    // ProbeReachability, and posts the result via MainThreadDispatcher with the
    // shared cancel atom captured by value. When the Preferences window closes
    // mid-probe, the UI sets `*assistantPrefsTestCancel = true` so the posted
    // callback short-circuits before touching the about-to-be-stale buffers.
    // All three fields are UI-thread-owned; the worker only reads its captured
    // shared_ptr copy of the cancel atom.
    bool assistantPrefsTestInFlight = false;
    /// Empty when no probe has run for the current edit. Re-armed to
    /// `"Testing..."` on click, then replaced with `"OK verified"` or
    /// `"FAIL <msg>"` by the posted callback. Cleared on any field edit to
    /// signal staleness.
    std::string assistantPrefsTestResult;
    /// Distinguishes display tints — Info (Testing), Success (verified), Error
    /// (failure). UI consumes this directly; toast paths bypass it.
    int assistantPrefsTestResultType = 0; // 0 info, 1 success, 2 error
    std::shared_ptr<std::atomic<bool>> assistantPrefsTestCancel;
    /// Probe-generation token: bumped on every probe launch AND on every field
    /// edit (ClearStaleTestResult), captured into the worker at launch. The
    /// posted result-commit callback drops its verdict when the counter moved
    /// mid-flight, so a provider/credential edit can't surface a stale
    /// Verified/Failed. UI-thread-only.
    std::uint64_t assistantPrefsTestGeneration = 0;
    /// Set by the Test-connection success callback when the probe used a
    /// fallback default URL (cfg base URL was empty). The next paint of the
    /// Assistant tab reseeds the static InputText buffers from the working copy
    /// so the just-persisted default value shows up in the field, then clears
    /// this flag. UI-thread-only.
    bool assistantPrefsForceBufferReseed = false;

    // --- Assistant Preferences tab: explicit Save / Discard working copy. ---
    // Unlike the other Preferences tabs (which write straight into `cfg` +
    // MarkPrefsDirty for a debounced autosave), the Assistant tab edits a
    // staging copy of the AI-related fields and only commits them into `cfg` on
    // an explicit Save. Discard reverts the staging copy back to `cfg`. The
    // validator banner + Test-connection probe read this working copy so they
    // reflect the unsaved edits the user is typing. Seeded from `cfg` on the
    // tab open-edge (see `assistantPrefsWorkingSeeded`). UI-thread-only.
    TrackerConfig assistantPrefsWorking;
    /// False until the working copy has been seeded from `cfg` for the current
    /// open session of the tab. Reset on window close so reopening re-seeds.
    bool assistantPrefsWorkingSeeded = false;
#endif

    bool fieldCatalogFetchStarted = false;
    bool fieldCatalogLoading = false;
    std::future<FieldCatalogFetchResult> fieldCatalogFuture;
    /// What fieldCatalogFuture's fetch latched when it started — the pane it is for and the configuration it runs
    /// with — so its result is applied to that pane under that configuration (#2328).
    GridCatalogFetchLatch fieldCatalogFetchLatch;
    TrackerConfig fieldCatalogFetchConfig;
    bool triggerCatalogRefetch = false;
    /// The startup fetch may be skipped once per process (the restored snapshot belongs to the startup tracker).
    bool catalogStartupSkipTried = false;
    /// Epoch second a skipped startup fetch must run after (the snapshot expires); 0 = none scheduled.
    std::int64_t catalogSnapshotRefreshAtUnix = 0;
    /// The catalog on screen is a saved snapshot still inside its lifetime (drawn with a "saved" cue).
    bool catalogServedFromSnapshot = false;
    std::string fieldCatalogWarning;

    bool appliedInitialView = false;
    /** First JQL fetch runs async so the UI thread is not blocked for multi-second Jira searches. */
    bool initialTicketSyncStarted = false;
    bool initialTicketSyncLoading = false;
    std::future<TrackerIssueFetchPack> initialTicketSyncFuture;

    /** Jira connectivity recovery: refetch issues for current view without blocking the UI thread. */
    bool connectivityRecoveryTicketResyncPending = false;
    bool connectivityRecoveryTicketFetchLoading = false;
    std::future<TrackerIssueFetchPack> connectivityRecoveryTicketFetchFuture;

    NavigationHistory navHistory;

    /// Read-only mode was toggled since Preferences opened: its row says the change is already saved (#2849).
    bool prefsReadOnlyToggled = false;
    std::string domainBuf;
    std::string emailBuf;
    std::string tokenBuf;
    /// Extra Jira origins edited in Preferences (JiraBackends[1+]). Empty email/token
    /// inherit from the first site at resolve time.
    struct JiraBackendEditRow {
        std::string domain;
        std::string email;
        std::string token;
        /// The saved host this row was loaded from ("" for a row added in this edit), so a save
        /// can tell a renamed row from a removed one (jira_backends::ReplaceExtras).
        std::string originalDomain;
    };
    std::vector<JiraBackendEditRow> extraJiraRows;
    std::string extraJiraAddDomainBuf;
    // No projectKeyBuf / planeProjectBuf — project is per-operation, not a saved
    // preference. The Preferences "Recently used projects" listbox reads
    // FieldCatalogCache::ListCachedProjects() directly (no edit buffer needed).
    std::string trackerTypeBuf;
    std::string planeUrlBuf;
    std::string planeWorkspaceBuf;
    std::string planeApiKeyBuf;
    std::string githubBaseUrlBuf;
    std::string githubPatBuf;
    std::string githubOwnerBuf;
    std::string githubRepoBuf;
    // Projects v2 board number under Owner; 0 = no board
    // (docs/plans/shipped/github-projects-v2-fields.md).
    int githubProjectNumber = 0;
    std::string linearApiKeyBuf;
    std::string linearBaseUrlBuf;
    std::string linearTeamKeyBuf;
    std::string linearTeamIdBuf;
    std::string linearWorkspaceUrlBuf;
    std::string newIssueInheritFieldsBuf;
    std::string newIssueInheritFieldsPlaneBuf;
    std::string newIssueInheritFieldsGitHubBuf;
    std::string newIssueInheritFieldsLinearBuf;
    // User Info window / VCS commit feed (docs/plans/user-info-window.md). Edited in the
    // Tracker tab; written immediately on change (MCP-style immediate-dirty, no Save button).
    std::string gitCommitReposBuf;
    std::string productionGroupKeywordBuf;
    int userActivityDayWindow = 30;
    int maxUserChanges = 50;
    int vcsFeedLayoutIndex = 0; // 0=unified, 1=separate
    bool mcpEnabled = false;
    int mcpPort = SmatchetDefaults::Mcp::kDefaultPort;
    bool mcpAllowRemote = false;
    bool mcpAllowLuaExecution = false;
    std::string mcpAuthTokenBuf;
    bool preferencesBuffersLoaded = false;
    /** A tracker connection field (site, login, type) was edited since the buffers loaded, even if typed back. */
    bool trackerConnectionTouched = false;
    /** Those fields as the buffers loaded them, or as the last Save & Sync wrote them. */
    TrackerConnectionText trackerConnectionLoaded;
    /** Those fields as the last frame drew them. */
    TrackerConnectionText trackerConnectionLastFrame;
    /** Integrations tab: brief "saved" line after MCP fields persist. */
    std::chrono::steady_clock::time_point mcpPrefsSavedHintUntil{};

    /// Snapshot-on-open of `FieldCatalogCache::ListCachedProjects()` (Pillar 2 — #767/#892).
    /// `ListCachedProjects()` does an ifstream + JSON parse + migrate + sort; calling it
    /// every frame a popup/tab is open blocks the render thread on disk I/O. Instead the
    /// open-edge of the JQL project-pill popup (#767) and the Preferences Tracker tab (#892)
    /// each refresh this snapshot once, and the per-frame draw reads the cached vector.
    /// `cachedProjectsSnapshotValid` gates the refresh: each surface tracks its own
    /// open-edge latch (`projectPillPopupWasOpen` / `prefsTrackerTabWasOpen`) and refreshes
    /// the shared snapshot on the closed→open transition. Stale data on reopen is accepted
    /// (these are LRU project lists — a refresh-on-reopen is fine; see plan § Risks).
    std::vector<FieldCatalogCache::CachedProjectEntry> cachedProjectsSnapshot;
    bool cachedProjectsSnapshotValid = false;
    /// Unconfirmed edits of the offline queues, indexed for the grid's per-row and per-cell "pending" cue. Rebuilt
    /// only when one of the two queue snapshots it was built from is replaced (RefreshPendingOverlay).
    smatchet::sync::PendingOverlay pendingOverlay;
    std::shared_ptr<const OfflineQueueSnapshot> pendingOverlayQueueSnap;
    std::shared_ptr<const PendingActionsSnapshot> pendingOverlayActionsSnap;
    /// The read behind the snapshot runs on a worker in a single slot (AsyncLoadGatePure.h); `Forget` clicks queue
    /// here and run in the next read, so the file is never written on the UI thread either.
    std::future<std::vector<FieldCatalogCache::CachedProjectEntry>> cachedProjectsFuture;
    bool cachedProjectsReadInFlight = false;
    bool cachedProjectsRereadPending = false;
    std::vector<FieldCatalogCache::CachedProjectEntry> cachedProjectsForgetPending;
    /// Open-edge latch for the JQL project-pill popup (#767). False while the popup is closed;
    /// the draw refreshes the snapshot on the frame it transitions to open.
    bool projectPillPopupWasOpen = false;
    /// Open-edge latch for the Preferences Tracker tab (#892). See `projectPillPopupWasOpen`.
    bool prefsTrackerTabWasOpen = false;

    /// Snapshot of Preferences → General → Storage's disk-resolved values (Pillar 2 — #2044).
    /// `ConfigManager::GetStoragePreference` stats + opens + parses `smatchet_storage_mode.txt`,
    /// and the two displayed paths re-resolve alongside it; doing that per frame while the
    /// section is expanded is sync I/O on the render thread. Resolved once whenever
    /// `smatchet::prefs_storage::StorageSnapshotStale` reports the cache stale — i.e. keyed on
    /// the runtime-asset dir, plus the explicit invalidations on Preferences-window close
    /// (`resetPreferencesWindowState`) and after a successful `SetStoragePreference`.
    bool storageSnapshotValid = false;
    /// Runtime-asset directory the snapshot below was resolved for — the cache key.
    std::string storageSnapshotRuntimeAssetDir;
    /// Combo index of the resolved preference: 0 = Portable, 1 = Shared.
    int storageSnapshotPrefIndex = 1;
    /// `ConfigManager::GetUserDataDirectory()` as of the snapshot.
    std::string storageSnapshotUserDataDir;
    /// `ConfigManager::GetStoragePreferenceFlagPath(runtimeAssetDir)` as of the snapshot.
    std::string storageSnapshotMarkerPath;
    /// The storage mode was changed in this session: Preferences offers a restart until one is started.
    bool storageModeChanged = false;

    /// ImGui text-input BACKING STORE for the Views editor title field — a display mirror
    /// of viewDraft.Name, not itself the source of truth. Written on draft load/discard;
    /// read back into viewDraft.Name on commit (Enter / deactivate). Same relationship as
    /// viewJqlEditor.buf below.
    std::string viewNameBuf;
    /// Dashboard Views JQL editor (buffer + autocomplete state), held in a reusable
    /// JqlEditorState. Its `.buf` is a display mirror of viewDraft.Jql — one write
    /// direction: buffer -> viewDraft.Jql on an edit frame (via
    /// TrackerQueryAcp_CanonicalQueryForApply), viewDraft.Jql -> buffer only on draft
    /// load/discard or when a rebase adopts a query saved elsewhere (SyncViewsEditorDraft). The grid
    /// header's per-pane search box keeps its text in GridPane::gridSearchBuf and its suggestion
    /// state in gridSearchAcp below.
    JqlEditorState viewJqlEditor;
    /// The recent queries the Views editor lists while its query is empty (the grid box's list for the
    /// focused pane's tracker). Read when the editor gains the caret; a pick fills the editor and does
    /// not apply, because Enter there saves the view.
    QuerySuggestBuild viewJqlRecentsBuild;
    /// The grid search box's suggestion state, one for every pane's box: only the box holding the
    /// caret uses it. It cannot live on GridPane, which is copied by value, because it owns two
    /// futures. When another pane's box takes it, or the owning pane moves to another tracker
    /// instance, it is cleared with TrackerQueryAcp_ResetForNewOwner and never replaced: destroying
    /// a running future would block the UI thread. Its `buf` mirrors the owning box's text (the
    /// shell writes it); the text itself stays in GridPane::gridSearchBuf.
    JqlEditorState gridSearchAcp;
    /// The pane whose box owns gridSearchAcp, and that pane's backend cache key when it took it.
    std::string gridSearchAcpPaneId;
    std::string gridSearchAcpCacheKey;
    /// The recent-query rows an empty box lists: refilled when a box gains the caret, so the
    /// recents store is read once per focus, not once per frame.
    QuerySuggestBuild gridSearchRecentsBuild;

    /// The Views editor's editing draft: a copy of the view open in the dashboard/mobile editor,
    /// keyed by `viewDraftId`. The editor edits three things through it — Name, Jql, and the
    /// column key sequence (Fields tab membership, Columns tab order) — and commits them with
    /// Apply & Sync / "Save & switch" (MergeDraftEditsOntoSaved). Layout (widths, sort,
    /// hide-parents, story-group) is written straight into the saved view by the grid and the
    /// Sort tab and autosaved; it is never an unsaved edit. "Unsaved" is derived, never stored:
    /// ViewDraftHasUnsavedEdits(viewDraft, *activeView). Every read goes through
    /// SyncViewsEditorDraft first, which reloads on a view switch and otherwise rebases the
    /// draft onto whatever the saved view became (RebaseViewDraft against viewDraftBase), so a
    /// grid-side change can neither read as unsaved nor be reverted by a later Apply.
    ViewDefinition viewDraft;
    /// The saved view `viewDraft` was last synced with — the common ancestor RebaseViewDraft
    /// diffs both sides against to tell a user edit from a change made underneath the draft.
    ViewDefinition viewDraftBase;
    /// Id of the view `viewDraft` was loaded from — empty means "no draft loaded". Distinct
    /// from `viewDraft.Id` (the SAME value once loaded) so a stale/missing draft is a single
    /// empty-string check rather than a null-view special case.
    std::string viewDraftId;
    char fieldSearchBuf[128]{};
    char auditSearchBuf[256]{};
    int auditActionFilter = 0; // 0 all, 1 creates, 2 updates/transitions, 3 comments, 4 attachments, 5 offline
    int auditResultFilter = 0; // 0 all, 1 success, 2 failure
    bool auditNewestFirst = true;
    int auditPage = 0;
    int auditRowsPerPage = 100;
    /** Filled when Backend Audit window reloads from disk (throttled — not every frame). */
    std::vector<nlohmann::json> auditCachedEvents;
    std::vector<std::string> auditCachedFullJson;
    std::vector<std::string> auditCachedDataJson;
    std::vector<std::string> auditCachedSearchLower;
    std::string auditCachedReadError;
    std::chrono::steady_clock::time_point auditLastFilePoll{};
    /** False while closed; opening the window forces one immediate audit file poll. */
    bool auditTrailWindowWasOpen = false;
    bool auditReloadInFlight = false;
    bool auditReloadPending = false;
    std::future<AuditDisplayCachePayload> auditReloadFuture;
    /// Selection/scroll cursor into whatever the Columns tab is currently rendering — an
    /// index into `viewDraft.Columns`, purely UI navigation state, no data of its own.
    int selectedColumnOrderIndex = -1;
    int scrollColumnOrderToIndex = -1;

    // Modern two-pane Views editor — sidebar + tab state, drag/keyboard reorder cursor.
    // 0 = Filter, 1 = Fields, 2 = Columns, 3 = Sort (matches ViewsEditorTab enum in the Views UI .cpp).
    int viewsActiveTab = 0;
    /// Grid-side flag ONLY (column-view-save-simplification): true while the active view's
    /// Jql was changed via applyQueryToPaneView (the grid search box / User-Info "add to
    /// query" path) but not yet persisted. Layout (widths/order/sort/hide-parents/story-
    /// group) autosaves and never sets this. The Views EDITOR has no dirty flag at all — its
    /// "unsaved" state is the derived ViewDraftHasUnsavedEdits(viewDraft, *activeView)
    /// compare, computed fresh every frame, never stored.
    bool viewsDirty = false;
    /// Frame-counted requests from the view.save_active / view.save_as_new / view.dashboard.* commands (the
    /// app-wide action keys, Ui/ActionKeysPure.h). The window that owns the action (the unsaved-query strip,
    /// the Views dashboard) consumes its request the frame it draws; SmatchetUI::dispatchKeybindings counts
    /// the rest down once a frame, so a request whose window is not drawn dies in a few frames instead of
    /// firing when that window next opens. Commands set kActionRequestFrames; 0 is no request.
    static constexpr int kActionRequestFrames = 3;
    int viewSaveRequestFrames = 0;
    int viewSaveAsRequestFrames = 0;
    int viewsDashboardNewRequestFrames = 0;
    int viewsDashboardApplyRequestFrames = 0;
    /// The last frame the Views dashboard window, and the Scripts & Actions window, had the keyboard.
    /// Dispatch runs before any window draws, so it reads these a frame late (KeyboardStamp::HeldAt).
    smatchet::ui::KeyboardStamp viewsDashboardKeyboard;
    smatchet::ui::KeyboardStamp scriptsKeyboard;
    int viewsKeyboardReorderRow = -1;
    // Sidebar search filter for the saved-views list.
    char viewsSidebarSearchBuf[128]{};
    // Row of that list the Up/Down keys in the search box highlight (-1: none). An index into the listed rows,
    // so a new search drops it (INPUT_UX_AUDIT.md #65).
    int viewsSidebarHighlight = -1;
    // One-shot: the highlight just moved, so bring its row into view this frame (every frame would fight the wheel).
    bool viewsSidebarScrollToHighlight = false;
    // Modal state: discard-changes confirm when switching views, and the "rename inline" buffer for the editor title.
    bool viewsShowDiscardConfirm = false;
    std::string viewsPendingActivateId;
    bool viewsTitleEditing = false;
    /// viewsTitleEditing as the title row last drew it: a rename starts where the two differ.
    bool viewsTitleWasEditing = false;
    // Grid-side ONLY (paired with viewsDirty above): snapshot of the active view taken by
    // applyQueryToPaneView right before it writes the new Jql, so the unsaved-QUERY strip's
    // Discard button can restore it. Captured lazily, on the transition into dirty.
    bool viewsHasOriginalSnapshot = false;
    ViewDefinition viewsOriginalSnapshot;
    /// One-frame deferred view-create latch (Pillar 3 — crash fix). Views::Create
    /// push_backs into store.Views: a mid-frame create from a click handler
    /// ("+ New" / Ctrl+N / "Duplicate" / the grid "Save as new" modal) reallocates
    /// the vector and dangles every ViewDefinition* resolved earlier in the frame
    /// (the dashboard's ctx.activeView, each pane's ActiveProjectDrawCtx
    /// .activeViewForGrid); the remainder of the frame then reads freed memory
    /// (observed crash: unhandled C++ exception -> std::terminate minidump).
    /// Click sites copy a full payload while their pointers are still valid and
    /// latch it here; SmatchetUI::Draw consumes the latch (applyPendingViewCreate)
    /// at the TOP of the next frame, BEFORE any view pointer is resolved.
    /// Consume-once; SINGLE-SLOT, LAST-WINS (a second latch in the same frame
    /// overwrites the first — reachable only by Ctrl+N + a same-frame click,
    /// where both payloads are identical anyway).
    bool viewsPendingCreate = false;
    ViewDefinition viewsPendingCreatePayload;
    std::string viewsPendingCreateToastTitle;
    int viewsPendingCreateToastMs = 1800;
    /// Same deferral for DELETE: Views::DeleteActive erases from the same vector
    /// (same invalidation class as Create — it was safe pre-latch only because the
    /// delete modal happened to be the frame's last view-pointer reader). Consumed
    /// by SmatchetUI::applyPendingViewDelete, immediately after the create latch.
    bool viewsPendingDeleteActive = false;
    std::string viewsPendingDeleteToastName;
    /// DR13b — the id of the view targeted by the delete latch. Set at
    /// right-click "Delete view" (the right-clicked row) or the editor-header Delete button
    /// (the active view). Lets deletion hit the right-clicked view regardless of which view is
    /// active or whether the active view's editor is dirty. Empty falls back to the active view.
    std::string viewsPendingDeleteId;
    /// Undo of a view delete (the "View deleted" toast; docs/plans/input-ux-w2-view-delete-undo.md). The
    /// toast's undo callback only latches the deleted definition here; SmatchetUI::applyPendingViewDelete
    /// re-creates it at the top of the next frame, before the delete latch, for the same reason as the
    /// create latch above. Consume-once, single-slot. All of it is captured at delete time: whether the
    /// deleted view was the active one, the views bucket it lived in (NormalizeViewsBackendKey; the
    /// restore is refused if the bucket changed), the ids of the grid panes that showed it, the view
    /// active right after the delete (where those panes fell back to) and the pane focused at the delete.
    bool viewsPendingRestore = false;
    ViewDefinition viewsPendingRestorePayload;
    ViewDefinition viewsPendingRestoreDraft; ///< the editor's unapplied edits of it; empty id = none
    bool viewsPendingRestoreWasActive = false;
    std::string viewsPendingRestoreBackendKey;
    std::vector<std::string> viewsPendingRestorePaneIds;
    std::string viewsPendingRestoreFallbackId;
    std::string viewsPendingRestoreFocusedPaneId;

    // ---- Grid panes (multi-grid-tabs Slice 2, ADR-0018) ----
    // The per-pane grid runtime that used to live here as singleton fields
    // (gridState / gridSearchBuf / sort+filter caches / lastGridActiveViewId /
    // lastGridContextSignature / wheel hysteresis / forceApplySortSpecs) migrated
    // into GridPane. Bootstrapped from smatchet_panes.json by the pane-window host
    // (SmatchetGridPaneWindows).
    std::vector<GridPane> gridPanes;
    /// SESSION-level backend bucket the views/catalog/initial-sync state was last
    /// loaded for. Deliberately NOT per-pane: the live context is session-scoped, so
    /// the backend-change session reset (drawViewStateAndConnectivity) must key on a
    /// session delta — per-pane tracking went blind on A→B→A pane-focus hops because
    /// the returning pane's own key never changed (review HIGH-4). Fires on host pane
    /// focus switches too, since a switch re-points cfg.TrackerType.
    std::string lastViewsBackendKey;
    /// Cache key (tracker site and account, #2268) of the focused context when the session last
    /// looked. A change that keeps the tracker kind (another Jira host or account, Plane workspace,
    /// GitHub repo, Linear team) resets the site-specific session state: the kind-keyed reset above
    /// does not fire for it.
    std::string lastCacheSiteKey;
    /// Whose Linear rows the windows may show, worked out from the settings once per frame (ADR 0028).
    smatchet::cache_keys::ShownLinearRows shownLinearRows;
    /// Consume-once latch set by the pane focus-switch path when it re-points
    /// cfg.TrackerType at a pane whose own GridLiveContext is already sync-live
    /// (Slice 3): the lastViewsBackendKey session reset above must still fire
    /// (catalog refetch, editor-buffer reset), but its downstream initial
    /// SyncWithBackend kick would be a redundant network re-fetch of data the
    /// pane's context already holds — the kick consumes this flag and skips it.
    bool suppressNextBackendSwitchInitialSync = false;
    /// Backend key the suppress latch above was set FOR: the
    /// consume site honours the latch only while the session tracker still matches,
    /// so a same-frame Preferences backend switch can't have its legitimate initial
    /// sync swallowed by a stale pane-focus suppression.
    std::string suppressNextBackendSwitchInitialSyncKey;
    /// One-frame latch: the HOST reassigned focusedPaneId outside the normal
    /// window-focus path (focused-pane close, "+" duplicate, bootstrap restore).
    /// Consumed by drawGridPaneWindows, which treats it as a real focus switch so
    /// the newly focused pane's saved viewId is activated — without it the
    /// steady-state pane↔view sync rebound the survivor to the CLOSED pane's view
    /// and persisted the loss (review HIGH-2 / MEDIUM-3).
    bool gridPaneFocusReassigned = false;
    /// Kinds for the deferred pane action latch below (multi-grid Slice 3,
    /// plan item 19 — extends Slice 2's refresh-only latch, review MEDIUM-2).
    enum class PaneDeferredActionKind {
        None,
        RefreshView,
        RefreshViewFull,
        NewIssueDraft,
        GridSearchCommit,
        GridSearchRevert, ///< Clear or Esc in the search box: also take back the query its Enter applied
        GridFacetApply,
    };
    /// Deferred action from a not-yet-focused pane ({paneId, kind}):
    /// acting on the click frame would target the still-focused pane's live context /
    /// active view. The host consumes this AFTER applying the focus/view switch;
    /// consume-once (a request whose pane didn't gain focus drops).
    std::string paneDeferredActionPaneId;
    PaneDeferredActionKind paneDeferredActionKind = PaneDeferredActionKind::None;
    /// Payload for GridSearchCommit: the search-box text as it read when Enter was pressed.
    /// Carried rather than re-read from the pane at consume time so a keystroke landing in
    /// the same frame cannot alter what the user committed.
    std::string paneDeferredSearchText;
    /// Payload for GridFacetApply (a facet chip edit; paneDeferredSearchText holds the new query): the query the
    /// chip was computed from and the id of the view it was read from. The replay drops the edit unless the pane
    /// still shows that view and the live view still holds that query.
    std::string paneDeferredFacetSource;
    std::string paneDeferredFacetViewId;
    /// Frames an edit of a pane's query has waited for its pane's focus switch to be adopted (at most a few).
    int paneDeferredWaitFrames = 0;
    /// The facet picker open in a grid pane's chip row (SmatchetGridFacetChipsUi.cpp). One popup is open at a time,
    /// so one picker serves every pane. Built once when the popup opens: the chip it edits (-1 = a new condition from
    /// "+ Filter"), the view and query it was read from, and the options. A tick-box list applies when it closes.
    struct GridFacetPicker {
        bool Open = false;
        bool Multi = false;
        bool Dirty = false; ///< a tick-box list was changed since it opened
        bool Negated = false;
        bool NoPeople = false; ///< a person field whose lists name nobody but the signed-in user
        int ChipIndex = -1;
        int Dialect = 0; ///< query_facets::FacetDialect the pane's query was read in
        std::string PaneId;
        std::string FieldId;
        std::string Source;
        std::string ViewId;
        std::string RecentsScope;
        std::string Title;
        std::vector<std::string> Original; ///< the values the edited chip held, in its order
        std::vector<std::string> Ids;
        std::vector<std::string> Labels;
        std::vector<std::string> Reasons; ///< why an option is disabled; empty = it can be picked
        std::vector<char> Checked;
    };
    GridFacetPicker gridFacetPicker;
    /// People the person pickers listed this session, by cache backend key and field: a filter on one person takes
    /// everybody else's rows away, and those rows are the only list of people a GitHub pane has.
    std::unordered_map<std::string, std::vector<std::string>> gridFacetPeopleSeen;
    std::string focusedPaneId;
    /// ticket-change-monitor: one-shot "scroll this ticket into view" latch. Set by
    /// FocusTicketInGrid (a Notification Center row click) alongside a focus reassignment to the
    /// owning pane; drained by drawActiveProjectGridRows on the focused pane when the matching row
    /// resolves, which pixel-scrolls to it and clears the latch. Empty = no pending focus.
    std::string pendingFocusIssueId;
    bool gridPanesLoaded = false;
    /// The panes are defaults because smatchet_panes.json could not be read (#2898): not saved over the user's.
    bool gridPanesFromUnreadableFile = false;
    /// Debounced smatchet_panes.json save latch (mirrors prefsDirty).
    bool gridPanesDirty = false;
    std::chrono::steady_clock::time_point gridPanesSaveDueAt{};
    /// Transient (one frame): pane id whose window reported ImGui focus this frame.
    /// Written inside the pane window's Begin/End scope, consumed by the host loop
    /// to detect focus switches (drives the Slice-2 focused-pane live-context swap).
    std::string paneWindowFocusedThisFrame;
    /// Previous frame's `paneWindowFocusedThisFrame`. A focus switch is only committed
    /// once the SAME pane has reported focus on two consecutive frames
    /// (ping-pong guard): adopting a focused pane rewrites the session-global
    /// cfg.TrackerType, and with two simultaneously-visible split panes on different
    /// backends that global churn perturbs ImGui nav focus, flipping the report to the
    /// sibling next frame — an infinite re-adopt loop. A genuine click holds focus for
    /// many frames (commits with 1-frame latency); a 1-frame nav bounce never reaches
    /// the two-frame threshold, so the rewrite never fires and focus settles.
    std::string lastPaneFocusReport;
    /// Transient (one frame): the "+" button / pane commands latch a pane-creation
    /// request applied AFTER the pane loop (gridPanes never mutates mid-iteration).
    /// sourceId.empty() = no request; see PaneAddRequest for field semantics.
    PaneAddRequest paneAddRequest;
    /// Id of the pane the last applied PaneAddRequest created ("" when none was made); the link gesture reads it.
    std::string lastPaneAddCreatedId;
    /// The link gesture (paste or drop of issue links): its stage, plan, consent and first-fetch watches.
    smatchet::linkgesture::Session linkGesture;
    /// Panes closed this session, newest last, at most kClosedPaneStackCap. `pane.reopen` pops one. Filled by
    /// the host after the close sweep (ApplyPaneAddAndCloseRequests); never persisted.
    std::vector<ClosedPaneDescriptor> closedPaneStack;
    /// Set by the pane-window host (RAII) to the pane currently being drawn so
    /// shared grid helpers (header toolbar, cell support, new-issue draft) reach
    /// the CURRENT pane through `pane()` without signature churn. Null outside
    /// the pane render loop — `pane()` then resolves to the focused pane, which
    /// is the permanent semantics for global actions (command palette, menus,
    /// MCP/Lua) per ADR-0018.
    GridPane* activePaneForDraw = nullptr;

    /// Focused pane (never null): resolves focusedPaneId, falls back to the first
    /// pane, and self-heals an empty vector with a default pane so pre-bootstrap
    /// reads (frame 1) and a corrupt panes file can never crash (Pillar 3).
    GridPane& focusedPane() {
        if (gridPanes.empty()) {
            GridPane fallback;
            fallback.id = "main";
            fallback.title = "Grid";
            gridPanes.push_back(fallback);
            focusedPaneId = "main";
        }
        if (GridPane* byId = FindGridPaneById(gridPanes, focusedPaneId)) {
            return *byId;
        }
        focusedPaneId = gridPanes.front().id;
        return gridPanes.front();
    }

    /// Read-only focused pane for const consumers (AI context build, exports). Cannot
    /// self-heal — returns a static empty pane when the vector is empty (pre-bootstrap).
    const GridPane& focusedPane() const {
        static const GridPane kEmptyPane;
        if (gridPanes.empty()) {
            return kEmptyPane;
        }
        if (const GridPane* byId = FindGridPaneById(gridPanes, focusedPaneId)) {
            return *byId;
        }
        return gridPanes.front();
    }

    /// The pane the current draw call targets: the pane being rendered inside the
    /// pane-window loop, the focused pane everywhere else. See activePaneForDraw.
    GridPane& pane() { return activePaneForDraw ? *activePaneForDraw : focusedPane(); }

    std::string gridEditError;
    std::string gridEditSuccess;
    /** Edge-trigger dedupe for tracker connectivity toasts (Active Project window). */
    TrackerConnectivityBannerForUi::Level lastToastedTrackerBannerKind = TrackerConnectivityBannerForUi::Level::None;
    std::string lastToastedTrackerBannerMessage;
    /** Suppress spurious offline toasts while probe is cold or live OK but banner text not yet cleared. */
    bool trackerWarningToastStartupGateInitialized = false;
    std::chrono::steady_clock::time_point trackerWarningToastStartupGraceUntil{};
    /** Green "TRACKER OK" chip: hide after `trackerOkChipHideAt` while banner clear and reachable. */
    bool trackerOkChipHideTimerArmed = false;
    std::chrono::steady_clock::time_point trackerOkChipHideAt{};
#if defined(SMATCHET_WITH_MCP)
    /** Grid header "MCP LIVE" chip: anchor for initial visibility window after enable. */
    std::chrono::steady_clock::time_point mcpLiveHeaderAnchorAt{};
    bool mcpLiveHeaderAnchorArmed = false;
    bool mcpLiveHeaderLastCfgEnabled = false;
    /** Previous-frame MCP header chip drawn (enabled or disabled) so hide always runs a fade. */
    bool mcpHeaderLastFrameChipShown = false;
    bool mcpHeaderFadeoutActive = false;
    std::chrono::steady_clock::time_point mcpHeaderFadeoutStartAt{};
#endif
    /** 0 none, 1 error, 2 success — mirrors single-slot gridEdit banner before it became toast-only. */
    int lastToastedGridBannerKind = 0;
    std::string lastToastedGridBannerMessage;
    std::deque<PendingFieldEdit> queuedFieldEdits;
    /// Bulk field-edit jobs of this session, by id (PendingFieldEdit::BulkJobId). In memory only; the oldest
    /// finished jobs are dropped when a new one starts (StartBulkFieldEdit).
    std::map<std::uint64_t, smatchet::grid::bulk::BulkFieldEditJob> bulkFieldEditJobs;
    std::uint64_t nextBulkJobId = 1;
    /// Grid cell writes that can be undone (Ui/GridUndoPure.h), and the pane target + field behind each entry.
    smatchet::grid::undo::History gridUndo;
    std::map<std::uint64_t, GridUndoContext> gridUndoContext;
    /// The "saved" toast that is up and the saved edits it stands for (Ui/SavedToastRunPure.h).
    smatchet::grid::SavedToastRun savedToastRun;
    BulkEditPopupRequest bulkEditPopupRequest;
    PendingBulkConfirm pendingBulkConfirm;
    bool hasInFlightEdit = false;
    PendingFieldEdit inFlightEdit;
    /// The bulk rows being saved together; null while `inFlightEdit` is a single edit's.
    std::shared_ptr<const std::vector<PendingFieldEdit>> inFlightBatch;
    /// By row of `inFlightBatch`: its result has been applied, so the ticket shows what became of it.
    std::vector<char> inFlightBatchApplied;
    /// Set by the in-flight edit's (or batch's) commit worker as it starts. A quit reads it after the workers are
    /// joined: a commit that never started was never sent or queued, so the shutdown queues it (#2448). Null when no
    /// worker was made.
    std::shared_ptr<std::atomic<bool>> inFlightCommitStarted;
    /// The queue rows that keep the in-flight edit (or batch, by row) in case the app is killed; its worker shares it.
    std::shared_ptr<smatchet::grid::commit::KeptEditRows> inFlightKeptRows;
    /// The same for the newer edits of cells whose earlier edit was in flight at the last save before suspend. Null
    /// once a frame runs again: they are in memory, and the pump removes their rows.
    std::shared_ptr<smatchet::grid::commit::KeptEditRows> waitingKeptRows;
    /// The waiting edits a save before suspend (SaveUnsentGridFieldEditsBeforeSuspend) gave to a worker that writes
    /// them to the offline queue, until their results are applied. While set, the pump sends nothing: an edit made
    /// after a resume must not overtake them. Null otherwise.
    std::shared_ptr<smatchet::grid::commit::SuspendSave> suspendSave;
    std::string inFlightOriginalEstimateSnapshot;
    std::string inFlightRemainingEstimateSnapshot;
    std::string inFlightIssueTypeKeySnapshot;
    int inFlightDelayFrames = 0;
    std::unordered_map<std::string, CellWriteFeedback> cellFeedbackByKey;

    bool newIssueDiscardAsyncCreateResult = false;
    bool logAutoScroll = true;

    /// True when this process was launched as a CLI-spawned ephemeral instance
    /// (`--ephemeral`, hidden window, forced MCP) — it exists only to serve one
    /// scripted command and then exit. Startup UI work whose completion frame is
    /// wall-clock- or network-dependent must be suppressed for the whole session:
    /// a scenario-state gate cannot do it, because the child boots and starts that
    /// work BEFORE the driver sends `scenario.run` over MCP. Set once at bootstrap.
    bool ephemeralSession = false;

    bool appUpdateStartupCheckStarted = false;
    bool appUpdateCheckInFlight = false;
    bool appUpdateCheckManual = false;
    bool appUpdateModalOpen = false;
    std::future<AppUpdateInfo> appUpdateFuture;
    AppUpdateInfo appUpdateInfo;
    std::string appUpdateActionStatus;

    /// Installer-download worker state for `DrawAppUpdateModal` (Pillar 2 — finding #4).
    /// `installerDownloadInFlight` gates re-issue while the worker is running; `installerDownloadCancel`
    /// is checked while the transfer runs and again before the installer is launched, so closing the modal or
    /// quitting the app aborts the update.
    bool installerDownloadInFlight = false;
    std::shared_ptr<std::atomic<bool>> installerDownloadCancel;

    /** One visual row per string (embedded newlines in messages are split). */
    std::vector<std::string> logViewLines;
    std::uint64_t lastSeenLogRevision = 0;
    /** After log refresh: scroll to bottom until layout reports a real scroll range. */
    bool logScrollToTailPending = false;
    std::uint64_t logScrollTailGiveUpFrame = 0;
    /** User scrolled up to read history; stay off tail until they scroll back to bottom or toggle auto-scroll. */
    bool logTailReleasedByUser = false;
    /// Debounced layout-autosave arm (column-view-save-simplification): the grid table
    /// write-back / DrawSortByPopupBody set this ~400ms out whenever a width/order/sort/
    /// hide-parents/story-group edit lands directly on the live active view; the
    /// end-of-frame drain in SmatchetUI.cpp calls ViewState.Save() once it elapses, then
    /// resets it back to `::max()`. `::max()` (never "due" — `now() >= max()` is never true
    /// in practice) is the disarmed sentinel; a DEFAULT-CONSTRUCTED time_point is epoch,
    /// which reads as "already due" on frame 1, so this must NOT be left default-initialized.
    std::chrono::steady_clock::time_point viewLayoutSaveAt = std::chrono::steady_clock::time_point::max();

    TrackerGridFieldAsyncState trackerGridAsync;

    bool newIssueDraftActive = false;
    /** After "+ New issue", scroll table once so Create/Queue/Cancel stay in view. */
    bool newIssueScrollDraftRowIntoViewPending = false;
    /** After "+ New issue" pressed: focus the Summary InputText on next frame. Cleared
     *  after SetKeyboardFocusHere runs, or when the draft is cancelled / discarded. */
    bool newIssueFocusSummaryPending = false;
    IssueDraft newIssueDraft;
    /** The text of each draft field whose input has drawn, live while the user types. Read it as a C string: the
     *  description's is NUL-padded to a fixed size. */
    std::unordered_map<std::string, std::string> newIssueDraftEditBufs;
    std::future<IssueCreateResult> newIssueCreateFuture;
    bool newIssueCreateInFlight = false;
    std::vector<std::string> newIssueMissingFieldIds;
    bool newIssueQueueFallbackVisible = false;
    std::string newIssueQueueFallbackError;
    /// Whose the failed create is (IssueCreateResult::QueuedAccount): "Queue offline" keeps it for that account.
    std::string newIssueQueueFallbackAccount;
    /// Cache key of the pane the last create was sent from: "Queue offline" keeps the draft for that site.
    std::string newIssueSendKey;
    // When the draft's ProjectKey diverges from this guard, the new-issue draft UI kicks an
    // async RefreshFieldCatalog so per-project required-fields/create-meta land before submit.
    std::string newIssueDraftLastFetchedProjectKey;

    // Project-picker state for the new-issue draft combo and the bulk-import modal.
    // Each has its own State because the lazy "All projects" fetch caches per call site.
    SmatchetProjectPicker::State newIssueProjectPickerState;
    SmatchetProjectPicker::State bulkImportProjectPickerState;
    // Bulk-import modal lifecycle: open=true while the modal is up; pendingChosenKey latches the
    // user's pick so the "Use this project" path can flow into ParseDrafts on confirm.
    bool bulkImportProjectModalOpen = false;
    std::string bulkImportProjectModalChosenKey;

    std::string bulkImportText;
    char bulkImportPathBuf[1024]{};
    int bulkImportFormatSel = 0;
    IssueTableSerializer::ImportResult bulkImportPreview;
    std::vector<std::string> bulkImportStatus;
    std::vector<std::future<IssueCreateResult>> bulkImportFutures;
    // WS-A cooperative cancel: each in-flight create captures this token (passed to
    // CreateIssueAsync); a `.clear()` (re-parse / re-run) signals it then moves the
    // still-valid futures into the graveyard so the UI frame never blocks on a
    // running create's destructor. The token is Reset() per fresh run.
    smatchet::ui::CancelToken bulkImportCancel;
    // Abandoned-but-still-running create futures, drained at app teardown
    // (DrainUiDrawSessionFuturesBeforeAppTeardown) while AppController is alive.
    std::vector<std::future<IssueCreateResult>> bulkImportFutureGraveyard;
    size_t bulkImportCompleted = 0;
    bool bulkImportRunning = false;
    // New source text (a file, the clipboard, another format) waits for the window to parse it.
    bool bulkImportParsePending = false;
    // The source text was edited after the preview was made from it.
    bool bulkImportPreviewStale = false;
    // The source text was replaced; its box drops the text it was editing at its next draw.
    bool bulkImportSourceReplaced = false;
    // Rows already sent that the current preview does not show, so that a later parse does not send them again.
    smatchet::ui::bulkimport::SetAsideHandoffs bulkImportSetAside;
    std::string bulkImportError;
    bool bulkImportWasOpen = false;

    char bulkExportPathBuf[1024]{};
    int bulkExportFormatSel = 1;
    std::string bulkExportFeedback;

    // Pillar 2 — bulk-tickets file I/O deferred via worker. The button stays disabled while a
    // load/save is in flight; result is posted back through MainThreadDispatcher. Cancel atom
    // is checked by the worker so a modal close (or app shutdown) short-circuits the post-back.
    bool bulkImportLoadInFlight = false; ///< a file is being read, or the source text parsed
    std::shared_ptr<std::atomic<bool>> bulkImportLoadCancel;
    bool bulkExportSaveInFlight = false;
    std::shared_ptr<std::atomic<bool>> bulkExportSaveCancel;

    std::mutex attachmentPreviewMutex;
    std::deque<AttachmentCollectionRequest> attachmentCollectionQueue;
    std::deque<AttachmentPreviewUpdate> attachmentPreviewUpdateQueue;
    /// Url of the attachment an async "Open selected" download is running for (P2-H8);
    /// empty when idle. Drives the button's disabled state + "Opening..." cue.
    std::string attachmentOpenInFlightUrl;
    bool attachmentPreviewCallbackRegistered = false;
    bool attachmentPreviewWindowOpen = false;
    std::vector<AttachmentWindowEntry> attachmentWindowEntries;
    int attachmentWindowSelectedIndex = 0;

    /** One-shot copy of startup legacy pending-drop banner from AppController. */
    bool offlineLegacyStartupBannerConsumed = false;
    std::string offlineLegacyStartupBannerText;
    std::string deadLetterPanelStatus;
    bool deadLetterPanelStatusHasClearDeadline = false;
    std::chrono::steady_clock::time_point deadLetterPanelStatusClearAt{};
    std::string offlineQueuePanelStatus;
    bool offlineQueuePanelStatusHasClearDeadline = false;
    std::chrono::steady_clock::time_point offlineQueuePanelStatusClearAt{};

    // ----- Scenario subsystem (see docs/plans/shipped/command-system-plan.md §Scenario) -----
    /// When true the active scenario drives the scroll position this frame.
    /// Written by ScenarioRunner::Tick; read by SmatchetActiveProjectGridUi.
    bool scenarioScrollActive = false;
    /// Pixel Y to set via ImGui::SetScrollY each frame while scenarioScrollActive=true.
    /// -1 = inactive (redundant guard; check scenarioScrollActive).
    int scenarioScrollTarget = -1;
    /// Pixel X to set via ImGui::SetScrollX on the focused pane each frame. -1 = inactive.
    /// Written directly by interaction-injection scenarios (no ScenarioRunner out-param —
    /// horizontal scroll has no CurrentScrollX runner hook); read by SmatchetActiveProjectGridUi.
    int scenarioScrollTargetX = -1;

    /// Transient flag — standalone target toggles OS fullscreen; Unreal target ignores.
    bool requestFullScreenToggle = false;

    /// Transient request from `debug.window.resize` — standalone polls this each frame and,
    /// when set, calls glfwSetWindowSize(window, requestWindowWidth, requestWindowHeight).
    /// Lets automated visual tests drive deterministic window dimensions over the MCP CLI.
    bool requestWindowResize = false;
    int requestWindowWidth = 0;
    int requestWindowHeight = 0;

    /// Transient request from `debug.window.screenshot` — standalone polls this each frame and,
    /// when set, reads the GL framebuffer and writes a PNG to requestScreenshotPath.
    /// Used by the visual-test pipeline to snapshot dock layouts deterministically.
    bool requestScreenshot = false;
    std::string requestScreenshotPath;
    /// Gets the outcome of the capture of `screenshotResultPath`: an empty text once the file is written, else why not.
    /// Null unless a command waits for it. Settled by FinishScreenshotRequest.
    std::shared_ptr<std::promise<std::string>> screenshotResult;
    std::string screenshotResultPath;
    /// Size a screenshot SCENARIO asked its capture to be (-1 = the pending capture is not
    /// a scenario golden capture — e.g. a bug-report shot — so no size contract applies).
    /// Set by RequestScenarioCaptureWindowResize beside the resize request, and still live
    /// when the capture is serviced several frames later: a scenario's OnFinish only
    /// REQUESTS the screenshot, so the size cannot be checked there. The capture path is the
    /// first place both the request and the achieved framebuffer are known, so that is where
    /// the contract is enforced — see VerifyScenarioCaptureSize (#2092).
    int expectedCaptureWidth = -1;
    int expectedCaptureHeight = -1;
    /// Framebuffer dimensions of the most recent capture actually written (-1 = none yet).
    int lastCaptureWidth = -1;
    int lastCaptureHeight = -1;
    /// log-a-bug-github — set by the bug-report modal when its capture request is for the
    /// report (not a debug/test shot). The standalone capture path echoes completion back
    /// via bugReportShotReady so the modal never polls the filesystem on the UI thread.
    bool requestScreenshotBugReport = false;
    /// font-redaction censor — set on the bug-report Submit frame; the standalone loop
    /// repoints the fonts to the Redaction font on the NEXT (captured) frame so every
    /// attached bug-report screenshot is █-redacted (sharp, layout-preserving).
    bool requestRedactFontThisFrame = false;

    /// pink-clear dock-gap scan (pink-clear-dock-gap-scan) — when true for a frame,
    /// the standalone render path uses requestClearColor{R,G,B,A} as the GL clear
    /// color INSTEAD of the theme WindowBg, so any uncovered dock gap renders in the
    /// sentinel color (typically magenta 255,0,255). TRANSIENT: the consumer in
    /// Source/Standalone/main.cpp reads then clears this flag every frame (mirrors
    /// requestRedactFontThisFrame), so the normal theme clear is restored the moment
    /// the override is no longer re-set. A scenario re-sets it each warm-up frame to
    /// hold the diagnostic clear for the captured frame. No-op on the DX12 path.
    bool requestClearColorActive = false;
    float requestClearColorR = 0.0f;
    float requestClearColorG = 0.0f;
    float requestClearColorB = 0.0f;
    float requestClearColorA = 1.0f;

    // --- "Log a Bug" modal (docs/plans/shipped/log-a-bug-github.md Slice 4) ---
    // All bugReport* fields are read/written ONLY on the UI thread (the worker posts
    // its result back via mainThreadDispatcher), so no extra synchronisation is needed.
    bool showBugReport = false;
    bool bugReportOpenLatch = false;     // set when asked for: drives focus. Open it with SmatchetBugReportUi_Open.
    bool bugReportWasShown = false;      // shown on the last frame, so a repeated open is told from a new one
    bool bugReportInclScreenshot = true; // attach-screenshot checkbox (seeded from config)
    bool bugReportInFlight = false;      // submit in progress (capture handshake or worker); outlives the window
    bool bugReportShotPending = false;   // requested a screenshot; waiting for the capture to land
    bool bugReportShotArmed = false;     // submit pressed — arm capture on the NEXT (modal-suppressed) frame
    bool bugReportShotReady = false;     // standalone capture path signals completion here (UI-thread only)
    double bugReportShotDeadline = 0.0;  // ImGui::GetTime() deadline — frees the modal if capture never lands
    std::string bugReportStagedShotPath; // captured screenshot path (post-swap)
    std::string bugReportCrashDumpPath;  // minidump to upload as a Release asset on submit
    bool bugReportInclCrashDump = true;  // consent gate for that dump (see DrawCrashDumpConsent)
    smatchet::diagnostics::ReportDocument bugReportDoc; // what the dialog shows and sends
    std::uint64_t bugReportPartsRequest = 0;            // the latest gathering of its parts; an older answer is dropped
    bool bugReportPartsFailed = false; // they could not be gathered: only the person's own text is sent
    // Worked out at the last change of the text:
    std::size_t bugReportExcessBytes = 0; // how far the report is over the limit
    std::string bugReportTitle;           // of the issue
    std::string bugReportClosingLine;     // added to end a block that the description leaves open
    std::shared_ptr<smatchet::diagnostics::SubmitResult> bugReportResult; // posted back from the worker

    // --- Quick-create issue popup (docs/plans/quick-create-issue-unreal-context.md) ---
    // Opened by `issue.quick_create.open` (default hotkey Ctrl+Shift+T). All quickCreate*
    // fields are read/written ONLY on the UI thread; the prefill worker posts its text back
    // via mainThreadDispatcher and the create future is polled per frame.
    bool showQuickCreateIssue = false;
    bool quickCreateHiddenWithPanel = false; // its panel was hidden, the window not closed: its issue goes on
    bool quickCreateOpenLatch = false;       // set when newly opened — drives first-frame seed + focus
    bool quickCreateInFlight = false;        // create submit in progress (future polled per frame)
    bool quickCreateQueueOffered = false;    // non-auto-queued failure — offer explicit "Queue offline"
    bool quickCreateCtxGenerating = false;   // engine-context prefill building on a worker
    bool quickCreateDescUserEdited = false;  // user edited the description — stop auto-refreshing it
    std::string quickCreateError;            // last submit / validation error banner
    IssueDraft quickCreateDraft;             // project + issuetype selection; summary/description on submit
    std::vector<char> quickCreateSummaryBuf; // lazy summary input buffer
    std::vector<char> quickCreateDescBuf;    // lazy multiline description buffer (context-prefilled)
    std::future<IssueCreateResult> quickCreateFuture;
    SmatchetProjectPicker::State quickCreateProjectPickerState;
    // Per-project catalog refetch guard — mirrors newIssueDraftLastFetchedProjectKey.
    std::string quickCreateLastFetchedProjectKey;
    // Optional prefills carried from `issue.quick_create.open` args to the open-frame seed.
    std::string quickCreateArgSummary;
    std::string quickCreateArgDescription;
    std::string quickCreateArgProject;
    std::string quickCreateArgIssueType;

    // --- "About Smatchet" modal (docs/plans/shipped/about-dialog-help-menu.md Slice 4) ---
    // UI-thread only. The latch exists because the command layer (`app.about.open`) raises
    // this from a non-draw context — same reason the bug-report modal has one.
    bool showAbout = false;
    bool aboutOpenLatch = false;
    /// Snapshot taken once per open (GatherAboutInfo reads the disk-backed config), released
    /// on close. Held by pointer so this 75-includer header never pulls in AboutInfo.h.
    std::shared_ptr<smatchet::diagnostics::AboutInfo> aboutInfo;
    /// Number of "Copy to Clipboard" presses in the current open. Drives the escalating toast
    /// text; reset alongside `aboutInfo` on close so every open starts from the plain message.
    int aboutCopyPresses = 0;
    /// `ImGui::GetTime()` at which the app-icon rocket launch started, or < 0 when idle.
    /// Ctrl+Shift+click on the icon arms it; the draw code retires it when the flight ends.
    double aboutRocketStart = -1.0;

    /// Transient request consumed once per frame in `SmatchetUI::Draw` right before the
    /// command-palette draw call. Lets the bucket-C `CommandPaletteFuzzyScenario` drive
    /// the palette open/filter state without reaching into `SmatchetUI`'s private
    /// `commandPalette_` member. Cleared by the consumer the moment the flag is honoured.
    bool requestCommandPaletteOpen = false;
    /// Filter substring applied via `CommandPaletteUi::SetFilterText` when
    /// `requestCommandPaletteOpen` is consumed. Empty means "open with no filter".
    std::string requestCommandPaletteFilter;
    /// Transient "re-focus the palette filter input" request, consumed alongside the
    /// open latch. The palette's own auto-focus fires only when its WINDOW appears, so
    /// a window that takes focus afterwards (the first-run Preferences surface) leaves
    /// the input inactive — which is exactly the difference the bucket-C
    /// `command-palette-fuzzy` golden flip-flopped on (focused input with caret +
    /// selection vs a plain unfocused box, L_inf 235). The scenario re-arms this every
    /// warm-up frame so the captured frame always shows the focused state.
    bool requestCommandPaletteFocus = false;

    /// When true, render the dock-node debug overlay (toggled by Ctrl+Alt+D).
    bool showDockDebug = false;

    /// End-of-frame coalesced ConfigManager::Save. SmatchetPreferencesUi widgets
    /// flag `prefsDirty = true` (via MarkPrefsDirty) on every mutation; the
    /// debounced fire in SmatchetUI::Draw drains the dirty flag and persists
    /// once per ~100 ms window. Eliminates the per-frame Save cascade documented
    /// in docs/plans/shipped/pillar-1-2-audit-2026-05-17.md § H11 + § Pillar 1 P1.
    /// AI Assistant tab keeps its explicit Save flow and does
    /// NOT route through this flag.
    bool prefsDirty = false;
    std::chrono::steady_clock::time_point prefsSaveDueAt{};

    ~UiDrawSession();
};

/// Mark Preferences config as dirty and schedule a debounced ConfigManager::Save
/// at most ~100 ms later. Idempotent — repeated calls within the window keep the
/// same due-time on the first call (the latest mutation also gets persisted
/// because the Save reads the live `d.cfg` at fire time). UI-thread-only.
inline void MarkPrefsDirty(UiDrawSession& d) {
    if (!d.prefsDirty) {
        d.prefsDirty = true;
        d.prefsSaveDueAt = std::chrono::steady_clock::now() + std::chrono::milliseconds(100);
    }
}

/// Starts the cached-projects read on a worker (Pillar 2: the catalog cache file is parsed off the UI thread). Queued
/// "Forget" requests run first, on the same worker, so the list that lands already lacks them. UI-thread-only.
inline void KickCachedProjectsRead(UiDrawSession& d) {
    std::vector<FieldCatalogCache::CachedProjectEntry> forgets;
    forgets.swap(d.cachedProjectsForgetPending);
    std::string launchError;
    const bool launched = smatchet::async_load::LaunchIntoSlot(
        d.cachedProjectsFuture, d.cachedProjectsReadInFlight,
        [forgets]() {
            return std::async(std::launch::async, [forgets]() {
                for (const FieldCatalogCache::CachedProjectEntry& e : forgets) {
                    FieldCatalogCache::ForgetProject(e.projectKey, e.backend, e.endpoint);
                }
                return FieldCatalogCache::ListCachedProjects(); // logs and returns empty on any failure
            });
        },
        launchError);
    if (!launched) {
        d.cachedProjectsForgetPending = forgets; // not run: the next read tries again
    }
}

/// Installs a finished cached-projects read and starts the next one when a reopen or a Forget arrived meanwhile.
/// UI-thread-only; cheap when nothing is in flight.
inline void PollCachedProjectsRead(UiDrawSession& d) {
    if (!d.cachedProjectsReadInFlight || !d.cachedProjectsFuture.valid() ||
        d.cachedProjectsFuture.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) {
        return;
    }
    std::vector<FieldCatalogCache::CachedProjectEntry> rows;
    std::string error;
    // The latch clears before get(): a worker exception is rethrown by it (AsyncLoadGatePure.h).
    if (smatchet::async_load::TakeFromSlot(d.cachedProjectsFuture, d.cachedProjectsReadInFlight, rows, error)) {
        // A Forget clicked after this read started is still queued and not in the file this read parsed: drop it
        // here, or the entry comes back until the next read.
        (void)smatchet::ui::RemoveForgottenProjects(rows, d.cachedProjectsForgetPending);
        d.cachedProjectsSnapshot = std::move(rows);
        d.cachedProjectsSnapshotValid = true;
    }
    if (d.cachedProjectsRereadPending || !d.cachedProjectsForgetPending.empty()) {
        d.cachedProjectsRereadPending = false;
        KickCachedProjectsRead(d);
    }
}

/// Snapshot-on-open helper for the cached-project lists (#767/#892). Re-reads
/// `FieldCatalogCache::ListCachedProjects()` (disk I/O) ONCE on a surface's open-edge, on a worker, so the
/// per-frame draw reads `d.cachedProjectsSnapshot` instead of hitting disk every frame; the list lands a few
/// frames after the surface opens (the previous snapshot stays on screen meanwhile).
/// `wasOpenLatch` is the caller's per-surface closed->open edge tracker: pass the latch's
/// previous value as `isOpenNow`'s complement so the refresh fires exactly on the transition.
/// UI-thread-only.
inline void RefreshCachedProjectsSnapshotOnOpen(UiDrawSession& d, bool isOpenNow, bool& wasOpenLatch) {
    PollCachedProjectsRead(d);
    if (isOpenNow && !wasOpenLatch) {
        if (d.cachedProjectsReadInFlight) {
            d.cachedProjectsRereadPending = true; // the running read may predate this open: read again when it lands
        } else {
            KickCachedProjectsRead(d);
        }
    }
    wasOpenLatch = isOpenNow;
}

/// The Preferences "Forget" button: drops the entry from the snapshot at once and from the file on the next read.
inline void RequestForgetCachedProject(UiDrawSession& d, const FieldCatalogCache::CachedProjectEntry& entry) {
    d.cachedProjectsForgetPending.push_back(entry);
    for (auto it = d.cachedProjectsSnapshot.begin(); it != d.cachedProjectsSnapshot.end(); ++it) {
        if (it->projectKey == entry.projectKey && it->backend == entry.backend && it->endpoint == entry.endpoint) {
            d.cachedProjectsSnapshot.erase(it);
            break;
        }
    }
    if (!d.cachedProjectsReadInFlight) {
        KickCachedProjectsRead(d);
    }
}

/// The UI session, defined in SmatchetUI.cpp. It belongs to the UI thread; a worker touches only the members that
/// carry their own mutex or atomic. This is its one declaration: include this header instead of repeating the
/// extern (tests/Core/UiSessionDeclaration.test.cpp checks Source/ and tests/).
extern UiDrawSession g_ui;

/** Blocking join for audit file reload worker (no AppController capture). */
void DrainAuditReloadFuture(UiDrawSession& d);
