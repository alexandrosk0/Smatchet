#pragma once

#include "ITrackerCollaboration.h" // Result, TrackerError, TrackerUser
#include "QuerySuggestTypes.h"
#include "imgui.h"

#include <functional>
#include <string>
#include <utility>
#include <vector>

struct ImGuiInputTextCallbackData;
struct TrackerField;
struct TrackerUser;
struct UiDrawSession;
struct JqlEditorState;

/** Which tracker-specific suggester backs the shared autocomplete shell. */
enum class TrackerQuerySuggestKind {
    JiraJql,
    PlaneFilter,
};

/** fields / users point at the app-owned catalogs (callers holding the full app object pass the
 *  catalog getters' results; the referenced storage outlives any frame). */
struct TrackerQueryAcpCallbackUserData {
    UiDrawSession* session = nullptr;
    JqlEditorState* editor = nullptr;
    const std::vector<TrackerField>* fields = nullptr;
    const std::vector<TrackerUser>* users = nullptr;
    QuerySuggestBuild* suggestBuild = nullptr;
    QuerySuggestMeta* meta = nullptr;
    TrackerQuerySuggestKind kind = TrackerQuerySuggestKind::JiraJql;
    /** Where the rows come from: `presetBuild` when set (copied as it is); else the suggest engine when
     *  `runEngine`; else no rows. Enter / Tab / Esc and a queued replacement work in all three, and
     *  `fields`, `users` and `suggestBuild` must be set in all three. */
    bool runEngine = true;
    const QuerySuggestBuild* presetBuild = nullptr;
    /** The host has its own Ctrl+Enter: that press neither picks a row nor asks for an apply here. */
    bool hostOwnsCtrlEnter = false;
};

/** How one host wants its suggestion list drawn. */
struct TrackerQueryAcpPopupOptions {
    TrackerQuerySuggestKind kind = TrackerQuerySuggestKind::JiraJql;
    /** Off: pointing at a row only highlights it, so Enter / Tab never accept it; a click still picks. */
    bool hoverSelects = true;
    /** A line drawn above the rows (already translated), or null for none. */
    const char* header = nullptr;
};

/** ImGui InputText callback: suggestions, arrows, Enter/Tab/Esc, caret restore. */
int TrackerQueryAcp_InputTextCallback(ImGuiInputTextCallbackData* data);

bool TrackerQueryAcp_QueueApplyReplacement(JqlEditorState& st, const QuerySuggestBuild& b, int index, bool fromMouse);

/** Apply pending replace queued by TrackerQueryAcp_QueueApplyReplacement into st.buf. */
void TrackerQueryAcp_FlushPendingReplace(JqlEditorState& st);

/** Reset what belongs to the text in the box: the queued replacement, the selection and caret, the
 *  rows and error of the user search, and any pending Enter. Call when the host loads another query
 *  into `st.buf`. Names already learned stay. A running lookup is left to finish; its poll drops a
 *  stale answer. */
void TrackerQueryAcp_ResetForNewText(JqlEditorState& st);

/** TrackerQueryAcp_ResetForNewText plus everything learned for the previous owner: resolved user
 *  names, the account-id lookup state and the popup. Call when the editor moves to another box,
 *  which may talk to another tracker. Neither future is destroyed or reassigned (that would block
 *  the UI thread); a finished one is consumed by its poll and its answer dropped. */
void TrackerQueryAcp_ResetForNewOwner(JqlEditorState& st);

/**
 * Draw the anchored suggestion list + footer, handle the mouse, and record the popup's rectangle on
 * `st`. mergedItems = sync + async (caller merges). syncBuild supplies the replace span for all merged
 * rows (async rows share the same token range). Call after TrackerQueryAcp_TickDebouncedUserSearch,
 * only while the list is open.
 */
void TrackerQueryAcp_DrawPopup(JqlEditorState& st, const ImVec2& fieldRectMin, const ImVec2& fieldRectSize,
                               const QuerySuggestBuild& syncBuild, const std::vector<QuerySuggestion>& mergedItems,
                               const TrackerQueryAcpPopupOptions& opts);

/** Rewrite the query buffer for DISPLAY: every account id `st.buf` carries that a catalog /
 *  search-resolved user can name is replaced in place by that user's display name, so the
 *  input shows `assignee = "Jane Doe"` rather than the opaque id. Call only while the input
 *  is not focused and no pending replace is queued (the caller gates on both). Sets
 *  `st.jqlBufSemanticRewrite` when the buffer changed so callers' dirty-compares can ignore
 *  the rewrite; the id-canonical form is recovered at the apply boundaries by
 *  TrackerQueryAcp_QueryWithAccountIds. `fields` is the app-owned field catalog — only
 *  user-type field values are rewritten; `catalogUsers` is the app-owned user catalog; the
 *  editor's own search-resolved names are folded in on top of it. */
void TrackerQueryAcp_ApplyUserNamesToBuffer(const std::vector<TrackerField>& fields,
                                            const std::vector<TrackerUser>& catalogUsers, JqlEditorState& st);

/** Map display names in `query` back to account ids (user-type field values only), resolving
 *  against the catalog + the editor's search-resolved users merged into ONE list (uniqueness
 *  of a name is judged across everything known at once). Returns the wire/disk-canonical
 *  query. Call at apply boundaries only (view save / Enter / open-in-browser), never per
 *  frame. */
std::string TrackerQueryAcp_QueryWithAccountIds(const std::vector<TrackerField>& fields,
                                                const std::vector<TrackerUser>& catalogUsers, const JqlEditorState& st,
                                                const std::string& query);

/** Apply-boundary convenience over TrackerQueryAcp_QueryWithAccountIds: on a Jira-family
 *  backend (`trackerType` resolves to kBackendJira) returns the wire/disk-canonical form of
 *  `query` with display names reverse-mapped to account ids; every other backend's query
 *  never carries the name rewrite and passes through byte-for-byte. */
std::string TrackerQueryAcp_CanonicalQueryForApply(const std::string& trackerType,
                                                   const std::vector<TrackerField>& fields,
                                                   const std::vector<TrackerUser>& catalogUsers,
                                                   const JqlEditorState& st, const std::string& query);

/// What one search gave, and whether its pane had lost the focus by the time it ended: a refusal is then no answer.
struct PaneUserSearchOutcome {
    Result<std::vector<TrackerUser>, TrackerError> Found;
    bool PaneLeft;
};
/// A user search bound to one pane's tracker. Runs on a worker (it is an HTTP request).
using PaneUserSearch = std::function<PaneUserSearchOutcome(const std::string& query)>;
/// The same for the people behind known account ids.
using PaneUserLookup = std::function<PaneUserSearchOutcome(const std::vector<std::string>& accountIds)>;

/** Debounced Jira user search on main thread; mutates st.jqlAcpAsyncUserItems / errors.
 *  `latchSearch` is called on the UI thread only when a search is about to start: it returns the search bound to the
 *  pane that owns `st`, so a pane focused later never answers with its own tracker's account ids. The tracker layer
 *  only searches for the focused pane, so while `paneFocused` is false no search is sent, and one that failed after
 *  the focus left goes out again once it is back.
 *  `kind` is the host's suggester (only
 *  JiraJql searches users). While `trackerOffline` no search is sent, `st.jqlAcpUserSearchPaused` is
 *  set (the popup says the tracker is offline), and the search, a failed one included, goes out once
 *  the tracker is back (Quality Pillar 6). Call once per frame for the box that owns `st`: it also forgets the last
 *  frame's popup rectangle, which TrackerQueryAcp_DrawPopup records again. */
void TrackerQueryAcp_TickDebouncedUserSearch(const std::function<PaneUserSearch()>& latchSearch, bool paneFocused,
                                             JqlEditorState& st, const QuerySuggestMeta& meta,
                                             TrackerQuerySuggestKind kind, bool trackerOffline);

/// TrackerQueryAcp_TickDebouncedUserSearch for the box of the pane whose cache backend key is `paneKey`. The key is
/// the box's own, copied before the worker starts: never the key of whichever pane is focused by then. A template, so
/// this header needs no AppController.h.
template <typename App>
void TrackerQueryAcp_TickPaneUserSearch(const App& app, const std::string& paneKey, JqlEditorState& st,
                                        const QuerySuggestMeta& meta, TrackerQuerySuggestKind kind) {
    const auto latch = [&app, &paneKey]() -> PaneUserSearch {
        const std::string key = paneKey;
        return [&app, key](const std::string& query) {
            /* PILLAR2_WORKER_ONLY */ // est-latency: 300ms
            auto found = app.SearchUsersForBackendTyped(key, query);
            // Asked here, not by the tick: a query box is not ticked while the user is in another pane.
            return PaneUserSearchOutcome{std::move(found), app.FocusedCacheBackendKey() != key};
        };
    };
    TrackerQueryAcp_TickDebouncedUserSearch(latch, app.FocusedCacheBackendKey() == paneKey, st, meta, kind,
                                            app.IsTrackerOffline());
}

/** Resolve account ids the query carries but no catalog / prior search has named, via the
 *  backend's by-accountId lookup (worker thread, polled per frame). Results land in the
 *  editor's retained-user store, which the echo reads. Skips ids already attempted this
 *  session. `catalogUsers` is the app-owned user catalog. While `trackerOffline` no lookup is
 *  sent, and the outage resets the retry limit and the attempted set (ids given up on included),
 *  so the ids still resolve once the tracker is back (Quality Pillar 6).
 *  `latchLookup` and `paneFocused` are as in TrackerQueryAcp_TickDebouncedUserSearch: the lookup asks the
 *  tracker of the pane that owns `st`, and one refused because the focus left is asked again. */
void TrackerQueryAcp_TickAccountIdResolve(const std::function<PaneUserLookup()>& latchLookup, bool paneFocused,
                                          const std::vector<TrackerUser>& catalogUsers, bool trackerOffline,
                                          JqlEditorState& st);

/// Tells `st` which pane key (backend and site) its account-id lookups ask. On a change, ids another site refused or
/// did not know are asked for again, and an answer still on its way from there is dropped.
void TrackerQueryAcp_NoteAccountIdPane(JqlEditorState& st, const std::string& paneKey);

/// TrackerQueryAcp_TickAccountIdResolve for the box of the pane whose cache backend key is `paneKey`.
template <typename App>
void TrackerQueryAcp_TickPaneAccountIdResolve(const App& app, const std::string& paneKey,
                                              const std::vector<TrackerUser>& catalogUsers, JqlEditorState& st) {
    TrackerQueryAcp_NoteAccountIdPane(st, paneKey);
    const auto latch = [&app, &paneKey]() -> PaneUserLookup {
        const std::string key = paneKey;
        return [&app, key](const std::vector<std::string>& accountIds) {
            /* PILLAR2_WORKER_ONLY */ // est-latency: 300ms
            auto found = app.FetchUsersByAccountIdsForBackendTyped(key, accountIds);
            return PaneUserSearchOutcome{std::move(found), app.FocusedCacheBackendKey() != key};
        };
    };
    TrackerQueryAcp_TickAccountIdResolve(latch, app.FocusedCacheBackendKey() == paneKey, catalogUsers,
                                         app.IsTrackerOffline(), st);
}
