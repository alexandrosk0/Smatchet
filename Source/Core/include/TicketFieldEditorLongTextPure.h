#ifndef SMATCHET_TICKET_FIELD_EDITOR_LONG_TEXT_PURE_H
#define SMATCHET_TICKET_FIELD_EDITOR_LONG_TEXT_PURE_H

#include <string>
#include <vector>

/**
 * Pure-logic helpers lifted from TicketFieldEditor.cpp's anonymous namespace so the
 * long-text rich-payload classification + seed computation can be unit-tested without
 * standing up ImGui / AppController / MainThreadDispatcher.
 *
 * Implementations are byte-identical to the originals; only namespace + linkage changes.
 * MarkdownConvert is the sole dependency (also pure — no ImGui, no I/O).
 *
 * Owner: TicketFieldEditor (UI) — pure helpers live here.
 * Test surface: tests/Core/TicketFieldEditorLongTextPure.test.cpp.
 */
namespace TicketFieldEditorLongTextPure {

/// Source format of the original rich payload. Determines which converter seeds the Markdown
/// buffer on open and which target format is expected by the payload layer.
enum class LongTextRichKind { None, Adf, Html };

/**
 * Determine whether a stored rich payload looks like ADF JSON or HTML. Returns None when the
 * input is empty or unrecognizable (caller falls back to the stripped text). Cheap leading
 * whitespace skip; first non-space byte decides: `{` triggers a non-throwing JSON parse to
 * confirm `type == "doc"`, `<` is treated as HTML on inspection-only basis. Worst case is
 * one short JSON parse on the leading payload — milliseconds.
 */
LongTextRichKind ClassifyRichValue(const std::string& rich);

/**
 * Compute the Markdown seed (and capture the dropped-ADF-nodes side-channel) from a rich
 * value. Pure function — no UI access. Safe to call on a worker thread.
 *
 * - Adf: nlohmann::json::parse + MarkdownConvert::AdfToMarkdown. On exception (malformed
 *   JSON) falls back to `strippedFallback`.
 * - Html: MarkdownConvert::HtmlSubsetToMarkdown. When the subset converter falls back
 *   (unknown tags), sets `outRawMode = true` and returns the raw HTML so the editor can
 *   surface it unmodified.
 * - None: returns `strippedFallback` verbatim.
 *
 * `outDroppedAdfNodeTypes` is cleared on entry. It receives what a save of the Markdown would take away: the ADF node
 * types that are not shown, and for Adf and Html the formatting that is not (underline, textColor, alignment, ...).
 * It stays empty in raw mode, which keeps everything.
 * `outRawMode` is set to false on entry and only flipped on the Html-fallback branch.
 */
std::string ComputeLongTextSeed(LongTextRichKind kind, const std::string& rich, const std::string& strippedFallback,
                                std::vector<std::string>& outDroppedAdfNodeTypes, bool& outRawMode);

/// Result of the modal's preview round-trip: the re-rendered Markdown plus whether the
/// round-trip dropped constructs (HTML-subset fallback, or non-empty ADF dropped-nodes list).
struct RoundTripPreview {
    std::string Rendered;
    bool Lossy = false;
    /// True when the converter threw mid-round-trip (the save cannot be structurally validated).
    /// Distinct from Lossy: a failed conversion is a stronger, ack-worthy signal than dropped nodes.
    bool ConversionFailed = false;
};

/// Round-trips the in-progress Markdown buffer through the same converter the modal runs on save
/// (Markdown to ADF / HTML and back) so conversion loss surfaces in the preview before save. Pure
/// function with no UI access, safe to unit-test. The Html kind goes Markdown-to-HTML then through
/// the HTML-subset converter, mirroring its subset-fallback flag into Lossy. The None and Adf kinds
/// go Markdown-to-ADF and back, marking Lossy when ADF reports dropped nodes. Any converter
/// exception falls back to the raw Markdown with Lossy false, matching the modal's in-progress-edit
/// guard where mid-token input occasionally trips the converter.
RoundTripPreview ComputeRoundTripPreview(LongTextRichKind kind, const std::string& markdown);

/// Rich description payload (Jira ADF JSON or Plane HTML) → markdown for grid tooltips.
/// Falls back to `strippedFallback` when empty, plain, or HTML outside the supported subset.
std::string RichValueToTooltipMarkdown(const std::string& rich, const std::string& strippedFallback);

/// `text` with every line ending as a lone "\n". The text editor drops "\r", so a text that keeps one never equals
/// what the editor holds, and would be loaded into it again on every frame (#3001).
std::string NormalizeLineEndings(std::string text);

/// What SeedLongTextBuffer (TicketFieldEditor_Modal.cpp) actually loads into the fixed-size
/// edit buffer: the seed, or as many whole characters of it as fit, plus whether anything was cut.
struct LongTextSeedPlan {
    std::string Shown;
    bool Truncated = false;
};

/**
 * Plan the copy of `seed` into an edit buffer of `bufferCapacity` bytes (one reserved for the
 * NUL terminator). `Shown` is the exact string the editor displays and MUST be the Save-diff
 * baseline: diffing the buffer against the untruncated seed instead makes an unmodified
 * over-limit document always look "changed", queuing a save that overwrites the tracker field
 * with truncated text purely because it was opened and closed — CPP_CODE_AUDIT.md #1.
 * `bufferCapacity == 0` yields an empty plan.
 */
LongTextSeedPlan PlanSeedCopy(const std::string& seed, std::size_t bufferCapacity);

/**
 * The part of `text` that can go into an edit buffer of `bufferCapacity` bytes (one reserved for the NUL terminator)
 * next to `keptBytes` that stay in it: all of it, or its longest start that fits and ends on a whole UTF-8 character.
 * Inserting more would push the end of the text already there out of the buffer.
 */
std::string FitInsertion(const std::string& text, std::size_t keptBytes, std::size_t bufferCapacity);

/// A kept draft as the editor opened now can show and save it.
struct LongTextDraftFit {
    std::string Text;
    bool RawMode = false; ///< the mode to edit it in
};

/// Fits a draft typed in raw mode or not (`rawDraft`) to an editor that opened in raw mode or not (`rawEditor`). A
/// Markdown draft in a raw editor becomes HTML, which is what a raw save sends; a raw draft switches to raw mode.
LongTextDraftFit FitDraftToEditor(std::string text, bool rawDraft, bool rawEditor);

/// The values to send for an edit. One made in raw mode (`preformatted`) is HTML however it starts, so it is marked as
/// such (MarkdownConvert::AsRawHtml): the tracker payload must not convert it as Markdown (#3314).
std::vector<std::string> ValuesToSend(std::vector<std::string> values, bool preformatted);

/// True when the Save action should queue a PendingFieldEdit: the edited buffer differs from
/// `shownSeed` (the LongTextSeedPlan::Shown actually loaded, NOT the untruncated original).
/// A no-op Save on a truncated seed must never PUT — CPP_CODE_AUDIT.md #1.
bool ShouldQueueLongTextEdit(const std::string& newValue, const std::string& shownSeed);

/// True when closing the editor without saving would lose typed text, so the close must ask first.
/// Same baseline as the Save diff (`shownSeed`). While the seed is still being computed
/// (`seedLoading`) the buffer holds a placeholder the post-back replaces, so there is nothing to lose.
bool ShouldConfirmLongTextDiscard(const std::string& buffer, const std::string& shownSeed, bool seedLoading);

/// Verdict on whether saving the long-text buffer may lose or best-effort the stored value,
/// aggregated from the modal's four fidelity signals so the warn/acknowledge policy is
/// unit-tested and identical across surfaces.
struct LongTextSaveFidelity {
    /// True when Save may drop constructs or store best-effort (drives the on-save warning toast).
    bool LossPossible = false;
    /// True when the modal should gate Save behind an explicit "I understand" acknowledgement.
    /// Set only for definite structural loss (truncation, dropped ADF nodes, a detected lossy
    /// round-trip) — NOT for raw-HTML verbatim saves, which warn but never block.
    bool RequireAck = false;
    /// One-line, human-readable summary of every applicable reason (empty when LossPossible is
    /// false). Suitable for the toast message and the acknowledgement tooltip.
    std::string ToastSummary;
};

/// Assess long-text Save fidelity from the modal's signals:
///   - `conversionFailed`     — the round-trip converter threw; the save cannot be validated.
///   - `seedTruncated`        — the document exceeded the edit buffer; the tail was never loaded.
///   - `droppedAdfNodeTypes`  — ADF node types and formatting Markdown cannot represent (dropped on save).
///   - `roundTripLossy`       — the Markdown→rich→Markdown round-trip changed the document.
///   - `rawMode`              — editing raw HTML that will be stored verbatim (best-effort).
/// The first four imply definite loss and set RequireAck; rawMode only contributes a best-effort
/// warning. Reasons are joined (in the above precedence) into ToastSummary. Pure — no UI access.
LongTextSaveFidelity AssessLongTextSaveFidelity(bool rawMode, const std::vector<std::string>& droppedAdfNodeTypes,
                                                bool roundTripLossy, bool seedTruncated, bool conversionFailed);

/// Draft-store scope of the long-text editor's kept edit: `backendKey|issueId|fieldId`. Same shape as
/// WorklogDraftScope / CommentsDraftScope (site|issue), plus the field (#2504): two tracker sites can have an
/// issue with the same key, and an edit kept on one must never come back, or be saved, on the other.
/// Empty when `backendKey` is empty: with no site to name, nothing is kept.
/// The scope names the cache key as it is now, so a draft kept under an old CacheBackendKey (the bare
/// tracker kind before its identity was configured, or an earlier account) is not found after the key is
/// rekeyed. Worklog and comment drafts behave the same way.
std::string LongTextDraftScope(const std::string& backendKey, const std::string& issueId, const std::string& fieldId);

/// The scope drafts were kept under before they named their site (#2504): `issueId|fieldId`. Used only to
/// find such a draft; nothing is written under it any more.
std::string LegacyLongTextDraftScope(const std::string& issueId, const std::string& fieldId);

/// True when a draft kept under LegacyLongTextDraftScope may be brought back by an editor acting for
/// `siteKey`. Such a draft does not say which site it was typed for, so it is offered only where no other
/// site is open: every live pane context has the cache key `siteKey` (`liveSiteKeys` is
/// IAppPendingActions::LiveCacheBackendKeys). With two sites open it could belong to either, and is not
/// offered on any of them. False when `siteKey` is empty or no context is live.
bool LegacyLongTextDraftAdoptable(const std::vector<std::string>& liveSiteKeys, const std::string& siteKey);

} // namespace TicketFieldEditorLongTextPure

#endif
