#include "SmatchetAutocompleteUi.h"

#include "SmatchetAutocompleteUi_detail.h"

#include "JqlSuggestEngine.h"
#include "TunableLimits.h"
#include "PlaneQuerySuggestEngine.h"
#include "Tracker/JqlSuggestEnginePure.h"
#include "Tracker/JqlUserDisplayPure.h"
#include "Tracker/TrackerQuerySuggestCommon.h"
#include "Tracker/TrackerBackendKind.h"
#include "SmatchetUiSession.h"
#include "Ui/GuardedFutureGet.h"
#include "Ui/QuerySuggestMemo.h"
#include "SmatchetViewsDashboardUi_detail.h"
#include "Logger.h"
#include "SmatchetLocalization.h"
#include "imgui.h"
#include "imgui_internal.h" // BringWindowToDisplayFront
#include "SmatchetLocalizedImGui.h"
// Routes all ImGui::* calls in this TU through the localization/wrapper namespace.
#define ImGui SmatchetLocalizedImGui

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <exception>
#include <future>
#include <string>
#include <unordered_set>
#include <utility>

namespace {

/// Keep the accountId -> display-name pairing a completed user search taught us, so the
/// in-place name rewrite of the query buffer can still name the account after the popup
/// closes. De-duplicated by accountId and capped — this outlives a single search by design.
static void RememberResolvedUser(JqlEditorState& st, const TrackerUser& u) {
    for (auto& known : st.jqlAcpSearchResolvedUsers) {
        if (known.AccountId != u.AccountId) {
            continue;
        }
        // A later search can carry a corrected name for an account already retained. Take it
        // and drop the rewrite memo by hand: the memo keys on the retained COUNT, which a
        // rename leaves untouched, so without this the buffer keeps the stale name.
        if (!u.DisplayName.empty() && known.DisplayName != u.DisplayName) {
            known = u;
            st.jqlNameRewriteValid = false;
        }
        return;
    }
    // User-tunable cap (limits::Get().AutocompleteMaxResolved, default 200); read at the insert point.
    const size_t maxResolved = static_cast<size_t>(smatchet::limits::Get().AutocompleteMaxResolved);
    while (!st.jqlAcpSearchResolvedUsers.empty() && st.jqlAcpSearchResolvedUsers.size() >= maxResolved) {
        st.jqlAcpSearchResolvedUsers.erase(st.jqlAcpSearchResolvedUsers.begin());
    }
    st.jqlAcpSearchResolvedUsers.push_back(u);
    // Every insertion changes what the rewrite can name, and at the cap the evict-then-append
    // pair leaves the size identical — so drop the memo here rather than infer it from a size.
    st.jqlNameRewriteValid = false;
}

/// Turn a completed user search into popup rows: one row per named account, capped, and
/// each account's name remembered for the buffer rewrite. Rows insert the same name-form
/// token the catalog path builds (BuildJqlUserInsert) so async and catalog rows dedup
/// against each other and a pick shows the user's name in the input, not the account id.
static void ReduceUserSearchResultIntoItems(JqlEditorState& st, const std::vector<TrackerUser>& users) {
    // User-tunable cap (limits::Get().AutocompleteMaxAsyncRows, default 40).
    const int maxAsyncRows = smatchet::limits::Get().AutocompleteMaxAsyncRows;
    st.jqlAcpAsyncUserItems.clear();
    std::unordered_set<std::string> seen;
    for (const auto& u : users) {
        if (u.AccountId.empty()) {
            continue;
        }
        std::string ins = BuildJqlUserInsert(u);
        if (ins.empty() || !seen.insert(ins).second) {
            continue;
        }
        RememberResolvedUser(st, u);
        std::string label = u.DisplayName.empty() ? u.AccountId : u.DisplayName;
        if (!u.DisplayName.empty() && !u.EmailAddress.empty()) {
            label += " (" + u.EmailAddress + ")";
        }
        st.jqlAcpAsyncUserItems.push_back(QuerySuggestion{std::move(label), std::move(ins)});
        if (static_cast<int>(st.jqlAcpAsyncUserItems.size()) >= maxAsyncRows) {
            break;
        }
    }
}

static void MergeAsyncUserSuggestionsIntoBuild(const JqlEditorState& st, QuerySuggestBuild& b) {
    std::unordered_set<std::string> seen;
    for (const auto& s : b.Items) {
        seen.insert(s.Insert);
    }
    for (const auto& a : st.jqlAcpAsyncUserItems) {
        if (seen.insert(a.Insert).second) {
            b.Items.push_back(a);
        }
    }
    // User-tunable cap (limits::Get().AutocompleteMaxMerged, default 120).
    const int maxMerged = smatchet::limits::Get().AutocompleteMaxMerged;
    if (static_cast<int>(b.Items.size()) > maxMerged) {
        b.Items.resize(static_cast<size_t>(maxMerged));
    }
}

static void RunSuggestBuild(const ImGuiInputTextCallbackData& data, const TrackerQueryAcpCallbackUserData& ud) {
    // One box has the caret at a time, so one kept list is enough.
    static QuerySuggestMemo s_memo;
    QuerySuggestInputs inputs;
    inputs.Kind = static_cast<int>(ud.kind);
    inputs.Text.assign(data.Buf, static_cast<size_t>((std::max)(0, data.BufTextLen)));
    inputs.Cursor = data.CursorPos;
    inputs.SelectionStart = data.SelectionStart;
    inputs.SelectionEnd = data.SelectionEnd;
    inputs.Fields = ud.fields->data();
    inputs.FieldCount = ud.fields->size();
    inputs.Users = ud.users->data();
    inputs.UserCount = ud.users->size();
    QuerySuggestMeta meta;
    s_memo.Fill(ImGui::GetFrameCount(), std::move(inputs), *ud.suggestBuild, meta,
                [&data, &ud](QuerySuggestBuild& out, QuerySuggestMeta& outMeta) {
                    if (ud.kind == TrackerQuerySuggestKind::JiraJql) {
                        BuildJqlSuggestions(data.Buf, data.BufTextLen, data.CursorPos, data.SelectionStart,
                                            data.SelectionEnd, *ud.fields, *ud.users, out, &outMeta);
                    } else {
                        BuildPlaneQuerySuggestions(data.Buf, data.BufTextLen, data.CursorPos, data.SelectionStart,
                                                   data.SelectionEnd, *ud.fields, out, &outMeta);
                    }
                });
    if (ud.meta != nullptr) {
        *ud.meta = std::move(meta);
    }
}

// The rows for this input event: the host's own, the engine's (plus any user-search rows), or none.
static void FillSuggestBuild(const ImGuiInputTextCallbackData* data, const TrackerQueryAcpCallbackUserData& ud,
                             const JqlEditorState* st) {
    if (ud.presetBuild != nullptr) {
        *ud.suggestBuild = *ud.presetBuild;
        return;
    }
    if (!ud.runEngine) {
        *ud.suggestBuild = QuerySuggestBuild();
        return;
    }
    RunSuggestBuild(*data, ud);
    if (st != nullptr) {
        MergeAsyncUserSuggestionsIntoBuild(*st, *ud.suggestBuild);
    }
}

// Queue one picked row, from a key or a click; the next CallbackAlways pass applies it.
static void QueueRowReplacement(JqlEditorState& st, const QuerySuggestBuild& b, const QuerySuggestion& row) {
    const SmatchetAutocompleteDetail::AcpPick pick =
        SmatchetAutocompleteDetail::ResolveAcpPick(b.ReplaceStart, b.ReplaceEnd, row.CommitOnPick);
    st.jqlAcpReplaceStart = pick.replaceStart;
    st.jqlAcpReplaceEnd = pick.replaceEnd;
    st.jqlAcpReplaceText = row.Insert;
    st.jqlAcpReplaceCaretOffset = SmatchetAutocompleteDetail::StripCaretAnchorSentinel(st.jqlAcpReplaceText);
    st.jqlAcpCommitAfterReplace = pick.commitAfterReplace;
    st.jqlAcpApplyReplace = true;
    st.jqlAcpListDismissed = false;
    // Always re-focus: both keyboard (Enter may deactivate InputText) and mouse (popup click
    // steals focus) need SetKeyboardFocusHere to ensure CallbackAlways fires next frame.
    st.jqlAcpWantsJqlInputFocus = true;
}

/**
 * Apply a pending replacement INSIDE the InputText callback using ImGui's own
 * DeleteChars/InsertChars API. This is the canonical method that keeps ImGui's
 * internal horizontal scroll, undo stack, and cursor management intact.
 * Returns the new cursor position (end of inserted text).
 */
static int ApplyInlineReplace(ImGuiInputTextCallbackData* data, int replaceStart, int replaceEnd,
                              const std::string& ins, int caretOffset = -1) {
    replaceStart = (std::max)(0, (std::min)(replaceStart, data->BufTextLen));
    replaceEnd = (std::max)(replaceStart, (std::min)(replaceEnd, data->BufTextLen));
    const int deleteLen = replaceEnd - replaceStart;
    if (deleteLen > 0) {
        data->DeleteChars(replaceStart, deleteLen);
    }
    if (!ins.empty()) {
        data->InsertChars(replaceStart, ins.c_str(), ins.c_str() + ins.size());
    }
    const int endCursor = replaceStart + static_cast<int>(ins.size());
    int newCursor = endCursor;
    if (caretOffset >= 0 && caretOffset <= static_cast<int>(ins.size())) {
        newCursor = replaceStart + caretOffset;
    }
    data->CursorPos = newCursor;
    data->SelectionStart = data->SelectionEnd = newCursor;
    return newCursor;
}

} // namespace

bool TrackerQueryAcp_QueueApplyReplacement(JqlEditorState& st, const QuerySuggestBuild& b, int index,
                                           bool /*fromMouse*/) {
    if (index < 0 || index >= static_cast<int>(b.Items.size())) {
        return false;
    }
    const QuerySuggestion& row = b.Items[static_cast<size_t>(index)];
    QueueRowReplacement(st, b, row);
    // A user row inserts the opaque accountId while its LABEL carries the display name —
    // the only moment both are in hand. Remember the pairing here so the readable echo can
    // name the account the instant the insert lands, with no catalog and no extra fetch.
    const std::string insertedId = jql_user_display::UnquoteValueToken(st.jqlAcpReplaceText);
    if (!row.CommitOnPick && jql_user_display::LooksLikeAccountId(insertedId)) {
        std::string name = row.Label;
        // Async search rows label as `Name -> "id"`; keep just the name half.
        const std::string arrow = " -> " + row.Insert;
        if (name.size() > arrow.size() && name.compare(name.size() - arrow.size(), arrow.size(), arrow) == 0) {
            name.erase(name.size() - arrow.size());
        }
        if (!name.empty() && name != insertedId) {
            TrackerUser u;
            u.AccountId = insertedId;
            u.DisplayName = std::move(name);
            RememberResolvedUser(st, u);
        }
    }
    return true;
}

/** No-op: replacement now applied inside callback. Kept for callers that flush after the InputText call. */
void TrackerQueryAcp_FlushPendingReplace(JqlEditorState& /*st*/) {}

void TrackerQueryAcp_ResetForNewText(JqlEditorState& st) {
    st.jqlAcpApplyReplace = false;
    st.jqlAcpCommitAfterReplace = false;
    st.jqlAcpReplaceStart = -1;
    st.jqlAcpReplaceEnd = -1;
    st.jqlAcpReplaceText.clear();
    st.jqlAcpReplaceCaretOffset = -1;
    st.jqlAcpListSelected = -1;
    st.jqlAcpLastCursor = 0;
    st.jqlAcpLastSelectionStart = 0;
    st.jqlAcpLastSelectionEnd = 0;
    st.jqlAcpWantsJqlInputFocus = false;
    st.jqlAcpScrollToSelected = false;
    st.jqlAcpCaretSnapFramesRemaining = 0;
    st.jqlWantsApplyFromEnter = false;
    // The user search too, or the previous query's rows and pending dispatch bleed into this one. A
    // running future stays: with no in-flight id its answer is dropped as stale by the next poll, and
    // destroying it here would block the UI thread.
    st.jqlAcpAsyncUserItems.clear();
    st.jqlAcpAsyncUserError.clear();
    st.jqlAcpUserSearchQuery.clear();
    st.jqlAcpUserSearchFireAt = 0.0;
    st.jqlAcpUserSearchInFlightId = 0;
    st.jqlAcpUserSearchPaused = false;
}

// Drops what the account-id lookups of one owner or site left behind. The in-flight latch and its future stay as they
// are: clearing the latch would let the next tick assign over a running future. The poll consumes the answer and drops
// it.
static void ForgetIdResolve(JqlEditorState& st) {
    st.jqlIdResolveDiscard = st.jqlIdResolveInFlight;
    st.jqlIdResolveAttempted.clear();
    st.jqlIdResolveInFlightIds.clear();
    st.jqlIdResolveScanSource.clear();
    st.jqlIdResolveScanValid = false;
    st.jqlIdResolveRetryAt = 0.0;
    st.jqlIdResolveFailures = 0;
}

void TrackerQueryAcp_ResetForNewOwner(JqlEditorState& st) {
    TrackerQueryAcp_ResetForNewText(st);
    ++st.jqlAcpUserSearchRequestId;
    st.jqlAcpListDismissed = false;
    st.jqlAcpPopupMin = ImVec2();
    st.jqlAcpPopupMax = ImVec2();
    st.jqlAcpSearchResolvedUsers.clear();
    st.jqlNameRewriteValid = false;
    st.jqlBufSemanticRewrite = false;
    ForgetIdResolve(st);
}

void TrackerQueryAcp_NoteAccountIdPane(JqlEditorState& st, const std::string& paneKey) {
    if (st.jqlIdResolvePaneKey != paneKey) {
        ForgetIdResolve(st);
        st.jqlIdResolvePaneKey = paneKey;
    }
}

// CallbackHistory event for Up and Down arrows through the suggestion list. Rebuilds suggestions,
// merges async user results, then resolves the new selection. Split out of the input callback.
static void HandleAcpHistoryEvent(ImGuiInputTextCallbackData* data, TrackerQueryAcpCallbackUserData* ud,
                                  JqlEditorState* st) {
    if (ud != nullptr && ud->fields != nullptr && ud->users != nullptr && ud->suggestBuild != nullptr) {
        FillSuggestBuild(data, *ud, st);
        if (st != nullptr) {
            st->jqlAcpLastCursor = data->CursorPos;
            st->jqlAcpLastSelectionStart = data->SelectionStart;
            st->jqlAcpLastSelectionEnd = data->SelectionEnd;
            st->jqlAcpListDismissed = false;
        }
        const int n = static_cast<int>(ud->suggestBuild->Items.size());
        if (st != nullptr) {
            const bool isDown = data->EventKey == ImGuiKey_DownArrow;
            const bool isUp = data->EventKey == ImGuiKey_UpArrow;
            const SmatchetAutocompleteDetail::AcpHistoryNav nav =
                SmatchetAutocompleteDetail::ResolveAcpHistoryNav(n, st->jqlAcpListSelected, isDown, isUp);
            st->jqlAcpListSelected = nav.selected;
            if (nav.scrollToSelected) {
                st->jqlAcpScrollToSelected = true;
            }
        }
    }
}

// CallbackAlways event that fires every frame. Applies any pending inline replacement, rebuilds
// suggestions, handles the Escape, Enter, and Tab commit keys, and the post-apply caret snap.
// Split out of the input callback.
static void HandleAcpAlwaysEvent(ImGuiInputTextCallbackData* data, TrackerQueryAcpCallbackUserData* ud,
                                 JqlEditorState* st) {
    // Apply pending replacement first (before rebuilding suggestions with new buf).
    if (st != nullptr && st->jqlAcpApplyReplace) {
        st->jqlAcpApplyReplace = false;
        st->jqlAcpListSelected = -1;
        const int caretOffset = st->jqlAcpReplaceCaretOffset;
        ApplyInlineReplace(data, st->jqlAcpReplaceStart, st->jqlAcpReplaceEnd, st->jqlAcpReplaceText, caretOffset);
        st->jqlAcpReplaceStart = -1;
        st->jqlAcpReplaceEnd = -1;
        st->jqlAcpReplaceText.clear();
        st->jqlAcpReplaceCaretOffset = -1;
        // Force cursor+scroll to end for a few more frames so ImGui's re-init (from
        // SetKeyboardFocusHere) does not leave the scroll at 0. Skip this when a
        // mid-insert caret was requested — the snap-to-end logic would fight the
        // caret position we just set inside the parens.
        if (caretOffset < 0) {
            st->jqlAcpCaretSnapFramesRemaining = 3;
        }
        if (st->jqlAcpCommitAfterReplace) {
            st->jqlAcpCommitAfterReplace = false;
            st->jqlWantsApplyFromEnter = true; // the host applies the buffer, as it does on Enter
        }
    }

    FillSuggestBuild(data, *ud, st);
    if (ImGui::IsKeyPressed(ImGuiKey_Escape, false) && st != nullptr) {
        st->jqlAcpListDismissed = true;
    }
    if (st != nullptr && st->jqlAcpListDismissed) {
        st->jqlAcpListSelected = -1; // a list that is not on screen has no row for Enter or Tab to take
    }
    const int n = static_cast<int>(ud->suggestBuild->Items.size());
    if (st != nullptr) {
        const bool enterDown =
            !(ud->hostOwnsCtrlEnter && ImGui::GetIO().KeyCtrl) &&
            (ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false));
        // Ctrl+Tab is the next-tab key (pane.next), not a request to take the suggestion.
        const bool tabDown = !ImGui::GetIO().KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_Tab, false);
        const SmatchetAutocompleteDetail::AcpCommitDecision commit =
            SmatchetAutocompleteDetail::ResolveAcpCommit(n, st->jqlAcpListSelected, enterDown, tabDown);
        st->jqlAcpListSelected = commit.selected;
        if (commit.queueApply) {
            TrackerQueryAcp_QueueApplyReplacement(*st, *ud->suggestBuild, st->jqlAcpListSelected, false);
        }
        if (commit.wantsApplyFromEnter) {
            st->jqlWantsApplyFromEnter = true;
        }
        st->jqlAcpLastCursor = data->CursorPos;
        st->jqlAcpLastSelectionStart = data->SelectionStart;
        st->jqlAcpLastSelectionEnd = data->SelectionEnd;
    }
    // Snap cursor to end of text for N frames after an inline apply to ensure ImGui scrolls
    // to the cursor after SetKeyboardFocusHere re-initialises the widget state.
    if (st != nullptr && st->jqlAcpCaretSnapFramesRemaining > 0) {
        const int endPos = data->BufTextLen;
        data->CursorPos = endPos;
        data->SelectionStart = data->SelectionEnd = endPos;
        st->jqlAcpLastCursor = endPos;
        st->jqlAcpLastSelectionStart = endPos;
        st->jqlAcpLastSelectionEnd = endPos;
        --st->jqlAcpCaretSnapFramesRemaining;
    }
}

int TrackerQueryAcp_InputTextCallback(ImGuiInputTextCallbackData* data) {
    auto* ud = static_cast<TrackerQueryAcpCallbackUserData*>(data->UserData);
    JqlEditorState* st = ud != nullptr ? ud->editor : nullptr;

    if (data->EventFlag == ImGuiInputTextFlags_CallbackHistory) {
        HandleAcpHistoryEvent(data, ud, st);
        return 0;
    }

    if (st != nullptr) {
        st->jqlAcpLastCursor = data->CursorPos;
        st->jqlAcpLastSelectionStart = data->SelectionStart;
        st->jqlAcpLastSelectionEnd = data->SelectionEnd;
    }

    if (ud != nullptr && ud->fields != nullptr && ud->users != nullptr && ud->suggestBuild != nullptr &&
        data->EventFlag == ImGuiInputTextFlags_CallbackAlways) {
        HandleAcpAlwaysEvent(data, ud, st);
    }

    return 0;
}

void TrackerQueryAcp_DrawPopup(JqlEditorState& st, const ImVec2& fieldRectMin, const ImVec2& fieldRectSize,
                               const QuerySuggestBuild& syncBuild, const std::vector<QuerySuggestion>& mergedItems,
                               const TrackerQueryAcpPopupOptions& opts) {
    const bool showList = !mergedItems.empty();
    const bool waitingUser = opts.kind == TrackerQuerySuggestKind::JiraJql && st.jqlAcpUserSearchFireAt > 0.0 &&
                             ImGui::GetTime() < st.jqlAcpUserSearchFireAt;
    const bool showFooterOnly =
        !showList && (!st.jqlAcpAsyncUserError.empty() || waitingUser || st.jqlAcpUserSearchPaused);
    if (!showList && !showFooterOnly) {
        return;
    }

    ImGui::SetNextWindowPos(ImVec2(fieldRectMin.x, fieldRectMin.y + fieldRectSize.y), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(fieldRectSize.x, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(6, 6));
    ImGui::Begin("##TrackerQueryAcpPopup", nullptr,
                 ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                     ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing |
                     ImGuiWindowFlags_AlwaysAutoResize);
    // It never takes the focus, so a window that does would cover it and get its clicks.
    ImGui::BringWindowToDisplayFront(ImGui::GetCurrentWindow());

    constexpr float kListMaxPx = 200.0f;
    if (opts.header != nullptr && showList) {
        ImGui::TextDisabled("%s", opts.header);
    }
    ImGui::BeginChild("##TrackerQueryAcpScroll", ImVec2(0, kListMaxPx), true);
    const int n = static_cast<int>(mergedItems.size());
    const ImVec2 mouseDelta = ImGui::GetIO().MouseDelta;
    const bool mouseMoved = mouseDelta.x != 0.0f || mouseDelta.y != 0.0f;
    for (int i = 0; i < n; ++i) {
        const bool sel = (i == st.jqlAcpListSelected);
        const ImGuiSelectableFlags flags =
            ImGuiSelectableFlags_NoAutoClosePopups | (sel ? ImGuiSelectableFlags_Highlight : ImGuiSelectableFlags_None);
        const bool rowPress = ImGui::Selectable(mergedItems[static_cast<size_t>(i)].Label.c_str(), sel, flags);
        // Pick on mouse-down too: the click takes the caret out of the input, so the list may be gone
        // before the release. Where hover selects, the pointed-at row is already the selected one.
        // Without hover selection the mouse-down is the only trigger, so one click never picks twice.
        const bool clicked = ImGui::IsItemClicked(0);
        const bool picked = opts.hoverSelects ? (rowPress || (sel && clicked)) : clicked;
        if (picked) {
            QueueRowReplacement(st, syncBuild, mergedItems[static_cast<size_t>(i)]);
        }
        if (sel) {
            ImGui::SetItemDefaultFocus();
            if (st.jqlAcpScrollToSelected) {
                ImGui::SetScrollHereY(0.5f);
                st.jqlAcpScrollToSelected = false;
            }
        }
        if (opts.hoverSelects && mouseMoved && ImGui::IsItemHovered()) {
            st.jqlAcpListSelected = i;
        }
    }
    if (waitingUser && n == 0) {
        ImGui::TextDisabled("Searching\xe2\x80\xa6");
    }
    ImGui::EndChild();
    if (!st.jqlAcpAsyncUserError.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.45f, 0.35f, 1.0f));
        ImGui::TextWrapped("%s", st.jqlAcpAsyncUserError.c_str());
        ImGui::PopStyleColor();
    } else if (st.jqlAcpUserSearchPaused) {
        ImGui::TextDisabled("%s", SmatchetLocalization::T("collab_list.offline", "The tracker is offline."));
    } else if (!showList && !waitingUser) {
        ImGui::TextDisabled("No matches");
    }
    st.jqlAcpPopupMin = ImGui::GetWindowPos();
    const ImVec2 popupSize = ImGui::GetWindowSize();
    st.jqlAcpPopupMax = ImVec2(st.jqlAcpPopupMin.x + popupSize.x, st.jqlAcpPopupMin.y + popupSize.y);
    ImGui::End();
    ImGui::PopStyleVar();
}

void TrackerQueryAcp_ApplyUserNamesToBuffer(const std::vector<TrackerField>& fields,
                                            const std::vector<TrackerUser>& catalogUsers, JqlEditorState& st) {
    // Memoised on the buffer text plus the catalog SNAPSHOT the names came from — its buffer
    // address and size, not a name-by-name compare, so a steady frame stays O(1) (Pillar 1).
    // The catalog is only ever replaced wholesale (`AvailableUsers = std::move(...)`, or a
    // whole-vector copy on pane switch), so a refresh lands on a new allocation and is caught
    // even when it renames a user without changing the count. The search-resolved side needs
    // no key at all: RememberResolvedUser drops the memo on every insert and rename. The
    // field catalog gates WHICH value positions may rewrite, so its snapshot is keyed the
    // same way (it too is only ever replaced wholesale).
    const void* catalogData = static_cast<const void*>(catalogUsers.data());
    const void* fieldsData = static_cast<const void*>(fields.data());
    if (st.jqlNameRewriteValid && st.jqlNameRewriteCatalogData == catalogData &&
        st.jqlNameRewriteCatalogSize == catalogUsers.size() && st.jqlNameRewriteFieldsData == fieldsData &&
        st.jqlNameRewriteFieldsSize == fields.size() && st.jqlNameRewriteSource == st.buf) {
        return;
    }
    // Catalog + search-resolved merged into ONE vector, mirroring the name→id inverse in
    // TrackerQueryAcp_QueryWithAccountIds: the pure layer's round-trip guard judges name
    // uniqueness across the list it is given, so a display name duplicated across the two
    // lists must be visible in a single pass — two passes would each see it as unique and
    // rewrite an id the inverse then refuses to undo. The merge runs on memo misses only,
    // never the steady frame (Pillar 1).
    std::vector<TrackerUser> merged = catalogUsers;
    merged.insert(merged.end(), st.jqlAcpSearchResolvedUsers.begin(), st.jqlAcpSearchResolvedUsers.end());
    int replaced = 0;
    std::string rendered = jql_user_display::RenderQueryWithUserNames(st.buf, fields, merged, &replaced);
    if (replaced > 0 && rendered != st.buf) {
        st.buf = rendered;
        // Cosmetic, not an edit: the views dirty-compare consumes this flag so the rewrite
        // alone never marks the view dirty.
        st.jqlBufSemanticRewrite = true;
    }
    st.jqlNameRewriteSource = st.buf; // post-rewrite content, so the steady frame is O(1)
    st.jqlNameRewriteCatalogData = catalogData;
    st.jqlNameRewriteCatalogSize = catalogUsers.size();
    st.jqlNameRewriteFieldsData = fieldsData;
    st.jqlNameRewriteFieldsSize = fields.size();
    st.jqlNameRewriteValid = true;
}

std::string TrackerQueryAcp_QueryWithAccountIds(const std::vector<TrackerField>& fields,
                                                const std::vector<TrackerUser>& catalogUsers, const JqlEditorState& st,
                                                const std::string& query) {
    // Catalog + search-resolved merged into ONE vector: whether a display name is unique
    // must be judged across everything known at once — two separate passes would each call
    // a duplicate name split across the lists unique and silently pick the wrong account.
    // Runs on user actions only (apply / Enter / open-in-browser), never per frame, so the
    // bounded catalog copy is off the hot path (Pillar 1).
    std::vector<TrackerUser> merged = catalogUsers;
    merged.insert(merged.end(), st.jqlAcpSearchResolvedUsers.begin(), st.jqlAcpSearchResolvedUsers.end());
    return jql_user_display::RenderQueryWithAccountIds(query, fields, merged, nullptr);
}

std::string TrackerQueryAcp_CanonicalQueryForApply(const std::string& trackerType,
                                                   const std::vector<TrackerField>& fields,
                                                   const std::vector<TrackerUser>& catalogUsers,
                                                   const JqlEditorState& st, const std::string& query) {
    // Only Jira carries the id<->name rewrite (JQL matches a user by accountId); every other
    // backend's query text is already canonical.
    if (smatchet::tracker::BackendIndexFromType(trackerType) != smatchet::tracker::kBackendJira) {
        return query;
    }
    return TrackerQueryAcp_QueryWithAccountIds(fields, catalogUsers, st, query);
}

namespace {

// Lets the ids of the finished lookup be asked for again, even when the buffer has not changed since.
void ForgetInFlightIdResolve(JqlEditorState& st) {
    auto& attempted = st.jqlIdResolveAttempted;
    for (const auto& id : st.jqlIdResolveInFlightIds) {
        attempted.erase(std::remove(attempted.begin(), attempted.end(), id), attempted.end());
    }
    st.jqlIdResolveScanValid = false;
}

JqlEditorState::JqlUserSearchResult ToSearchResult(PaneUserSearchOutcome outcome) {
    JqlEditorState::JqlUserSearchResult r;
    r.PaneLeft = outcome.PaneLeft;
    r.Ok = outcome.Found.has_value();
    if (r.Ok) {
        r.Users = std::move(outcome.Found.value());
    } else {
        r.Error = outcome.Found.error().Detail;
    }
    return r;
}

// Consume a completed account-id lookup. On success, ids the backend did not return stay
// attempted — an UNKNOWN id costs one call per session. On FAILURE the whole batch is
// un-attempted and retried with backoff: the first tick races backend init at startup,
// and a permanent skip there would leave a restored view's ids unnamed all session
// (Bugbot, #2149). Bounded so a broken config stops costing HTTP calls.
void ConsumeAccountIdResolve(JqlEditorState& st) {
    constexpr int kJqlIdResolveMaxFailures = 5;
    if (!st.jqlIdResolveFuture.valid() ||
        st.jqlIdResolveFuture.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) {
        return;
    }
    JqlEditorState::JqlUserSearchResult result;
    try {
        result = st.jqlIdResolveFuture.get();
    } catch (const std::exception& ex) {
        // A worker exception is a failed lookup like any other (retried with backoff), never a
        // throw on the UI thread.
        result.Ok = false;
        LOG_WARN("ConsumeAccountIdResolve: id-resolve worker threw err=%s", ex.what());
    }
    st.jqlIdResolveInFlight = false;
    if (st.jqlIdResolveDiscard) {
        st.jqlIdResolveDiscard = false; // an earlier owner's or site's lookup; see ForgetIdResolve
        return;
    }
    if (result.Ok) {
        st.jqlIdResolveFailures = 0;
        for (const auto& u : result.Users) {
            if (!u.AccountId.empty()) {
                RememberResolvedUser(st, u);
            }
        }
    } else if (result.PaneLeft) {
        // Refused because the user went to another pane: no answer, so it does not count as a failure.
        ForgetInFlightIdResolve(st);
    } else {
        ++st.jqlIdResolveFailures;
        if (st.jqlIdResolveFailures <= kJqlIdResolveMaxFailures) {
            ForgetInFlightIdResolve(st);
            // 2s, 4s, ... capped at 60s.
            const double delay = (std::min)(60.0, std::pow(2.0, st.jqlIdResolveFailures));
            st.jqlIdResolveRetryAt = ImGui::GetTime() + delay;
        }
    }
    st.jqlIdResolveInFlightIds.clear();
}

} // namespace

void TrackerQueryAcp_TickAccountIdResolve(const std::function<PaneUserLookup()>& latchLookup, bool paneFocused,
                                          const std::vector<TrackerUser>& catalogUsers, bool trackerOffline,
                                          JqlEditorState& st) {
    ConsumeAccountIdResolve(st);
    if (st.jqlIdResolveInFlight || !paneFocused) {
        return;
    }
    if (trackerOffline) {
        // Pillar 6: no lookup while the tracker is unreachable. An outage is not a broken config, so
        // its failures are forgotten and the ids are looked up again as soon as the tracker is back.
        st.jqlIdResolveFailures = 0;
        st.jqlIdResolveRetryAt = 0.0;
        st.jqlIdResolveAttempted.clear();
        st.jqlIdResolveScanValid = false;
        return;
    }
    if (st.jqlIdResolveRetryAt > 0.0 && ImGui::GetTime() < st.jqlIdResolveRetryAt) {
        return;
    }
    // Per-frame gate: rescan only when the buffer changed (one string compare otherwise),
    // mirroring the echo memo's discipline (Pillar 1).
    if (st.jqlIdResolveScanValid && st.jqlIdResolveScanSource == st.buf) {
        return;
    }
    st.jqlIdResolveScanSource = st.buf;
    st.jqlIdResolveScanValid = true;

    std::vector<std::string> pending = jql_user_display::CollectUnresolvedAccountIds(st.buf, catalogUsers);
    if (pending.empty()) {
        return;
    }
    auto knownAlready = [&](const std::string& id) {
        for (const auto& u : st.jqlAcpSearchResolvedUsers) {
            if (u.AccountId == id && !u.DisplayName.empty()) {
                return true;
            }
        }
        for (const auto& tried : st.jqlIdResolveAttempted) {
            if (tried == id) {
                return true;
            }
        }
        return false;
    };
    pending.erase(std::remove_if(pending.begin(), pending.end(), knownAlready), pending.end());
    if (pending.empty()) {
        return;
    }
    // The worker first: if it cannot start, nothing is marked attempted or in flight and the next
    // scan tries again.
    const PaneUserLookup lookup = latchLookup();
    st.jqlIdResolveFuture =
        std::async(std::launch::async, [lookup, pending]() { return ToSearchResult(lookup(pending)); });
    st.jqlIdResolveAttempted.insert(st.jqlIdResolveAttempted.end(), pending.begin(), pending.end());
    st.jqlIdResolveInFlightIds = pending;
    st.jqlIdResolveInFlight = true;
}

void TrackerQueryAcp_TickDebouncedUserSearch(const std::function<PaneUserSearch()>& latchSearch, bool paneFocused,
                                             JqlEditorState& st, const QuerySuggestMeta& meta,
                                             TrackerQuerySuggestKind kind, bool trackerOffline) {
    st.jqlAcpPopupMin = ImVec2(); // closed until TrackerQueryAcp_DrawPopup says otherwise this frame
    st.jqlAcpPopupMax = ImVec2();
    st.jqlAcpUserSearchPaused = false;
    if (kind != TrackerQuerySuggestKind::JiraJql || !meta.UserValueToken) {
        st.jqlAcpAsyncUserItems.clear();
        st.jqlAcpAsyncUserError.clear();
        st.jqlAcpUserSearchFireAt = 0.0;
        st.jqlAcpUserSearchQuery.clear();
        st.jqlAcpUserSearchInFlightId = 0;
        return;
    }
    const std::string& q = meta.UserSearchPrefix;
    if (q.size() < 2) {
        st.jqlAcpAsyncUserItems.clear();
        st.jqlAcpAsyncUserError.clear();
        st.jqlAcpUserSearchFireAt = 0.0;
        st.jqlAcpUserSearchQuery.clear();
        st.jqlAcpUserSearchInFlightId = 0;
        return;
    }
    st.jqlAcpUserSearchPaused = trackerOffline;
    if (q != st.jqlAcpUserSearchQuery) {
        ++st.jqlAcpUserSearchRequestId;
        st.jqlAcpUserSearchQuery = q;
        st.jqlAcpUserSearchArmedId = st.jqlAcpUserSearchRequestId;
        st.jqlAcpUserSearchFireAt =
            SmatchetAutocompleteDetail::ResolveUserSearchFireAt(ImGui::GetTime(), trackerOffline);
        st.jqlAcpAsyncUserItems.clear();
        st.jqlAcpAsyncUserError.clear();
        return;
    }
    // Poll any pending future first — non-blocking; consume result when ready and matching id.
    if (st.jqlAcpUserSearchFuture.valid() &&
        st.jqlAcpUserSearchFuture.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready) {
        JqlEditorState::JqlUserSearchResult result =
            smatchet::ui::GetFutureOr(st.jqlAcpUserSearchFuture, [](const std::string& reason) {
                JqlEditorState::JqlUserSearchResult failed; // Ok stays false: a failed lookup like any other
                failed.Error = reason;
                return failed;
            });
        const uint64_t completedId = st.jqlAcpUserSearchInFlightId;
        st.jqlAcpUserSearchInFlightId = 0;
        // Drop stale results when the user typed past this request (armed id moved on).
        if (completedId == st.jqlAcpUserSearchArmedId) {
            if (!result.Ok && result.PaneLeft) {
                st.jqlAcpUserSearchFireAt = ImGui::GetTime(); // sent again once the pane has the focus
            } else if (!result.Ok) {
                st.jqlAcpAsyncUserError = result.Error;
                st.jqlAcpAsyncUserItems.clear();
            } else {
                st.jqlAcpAsyncUserError.clear();
                ReduceUserSearchResultIntoItems(st, result.Users);
            }
        }
    }
    if (trackerOffline && !st.jqlAcpAsyncUserError.empty()) {
        // The search that met the outage: forget its error and re-arm it for the reconnect.
        st.jqlAcpAsyncUserError.clear();
        st.jqlAcpUserSearchFireAt = ImGui::GetTime();
    }
    const SmatchetAutocompleteDetail::AcpUserSearchStep step = SmatchetAutocompleteDetail::ResolveUserSearchStep(
        ImGui::GetTime(), st.jqlAcpUserSearchFireAt, st.jqlAcpUserSearchArmedId != st.jqlAcpUserSearchRequestId,
        trackerOffline || !paneFocused, st.jqlAcpUserSearchInFlightId != 0);
    if (step == SmatchetAutocompleteDetail::AcpUserSearchStep::Drop) {
        st.jqlAcpUserSearchFireAt = 0.0;
    }
    if (step != SmatchetAutocompleteDetail::AcpUserSearchStep::Send) {
        return;
    }
    if (st.jqlAcpUserSearchFuture.valid() &&
        st.jqlAcpUserSearchFuture.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) {
        // A prior async user-search is still running (e.g. left in-flight after an early reset
        // of jqlAcpUserSearchInFlightId above, where the future is not consumed). Reassigning
        // jqlAcpUserSearchFuture now would run ~future on the std::async result, which BLOCKS the
        // UI thread until the worker finishes (Pillar 2 — finding #2). Defer: the poll above
        // consumes it once ready, then we re-dispatch next frame.
        return;
    }

    // Dispatch to worker thread via std::async — Jira/Plane user search HTTP must not block
    // the UI thread (Pillar 2 — finding #3). The search is latched here, on the UI thread, so the
    // worker asks the tracker this box belongs to; the future is consumed on the UI thread above.
    const std::string capturedQ = q;
    const uint64_t inFlightId = st.jqlAcpUserSearchArmedId;
    st.jqlAcpUserSearchInFlightId = inFlightId;
    st.jqlAcpUserSearchFireAt = 0.0;
    const PaneUserSearch search = latchSearch();
    st.jqlAcpUserSearchFuture =
        std::async(std::launch::async, [search, capturedQ]() { return ToSearchResult(search(capturedQ)); });
}
