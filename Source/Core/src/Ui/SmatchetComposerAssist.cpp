// The composer helper — see Ui/SmatchetComposerAssist.h. Bar (Template picker, Preview toggle, hint), the cached
// Markdown preview and the people popup. Dual-target: ImGui only, no GLFW / Win32.

#include "Ui/SmatchetComposerAssist.h"

#include "CacheBackendKeyPure.h"
#include "ConfigManager.h"
#include "FilterDropdown.h"
#include "Logger.h"
#include "OfflineFirstPure.h"
#include "SmatchetLocalization.h"
#include "SmatchetToast.h"
#include "Ui/ActionKeysPure.h"
#include "Ui/DescriptionTemplatePure.h"
#include "Ui/SmatchetSubmitKeys.h"

#include "imgui_internal.h" // ClearActiveID, InputTextDeactivatedState, SetKeyOwner, PlatformImeData

#include <algorithm>
#include <cstring>
#include <exception>
#include <iterator>

namespace smatchet {
namespace ui {
namespace composer {

namespace {

namespace dt = smatchet::ui::description_template;

void TogglePreview(ComposerAssistState& state) {
    state.previewOn = !state.previewOn;
    if (state.previewOn) {
        state.focusPreviewPending = true;
        state.planValid = false;
        if (state.inputId != 0 && ImGui::GetActiveID() == state.inputId) {
            ImGui::ClearActiveID();
        }
    } else {
        state.focusInputPending = true;
        state.previewFocused = false;
    }
}

// Write `text` into the host's fixed buffer (the caller checked it fits) and make sure ImGui does not write the old
// text back: a box deactivated this frame keeps a copy it would restore.
void WriteBuffer(const ComposerAssistState& state, char* buf, std::size_t bufSize, const std::string& text) {
    const std::size_t n = (text.size() < bufSize) ? text.size() : bufSize - 1;
    std::memcpy(buf, text.data(), n);
    buf[n] = '\0';
    ImGuiContext& g = *ImGui::GetCurrentContext();
    if (state.inputId != 0) {
        if (g.ActiveId == state.inputId) {
            ImGui::ClearActiveID();
        }
        if (g.InputTextDeactivatedState.ID == state.inputId) {
            g.InputTextDeactivatedState.ClearFreeMemory();
        }
    }
}

// Apply one template by the replace-or-append rule. True when the buffer changed.
bool ApplyPicked(ComposerAssistState& state, const CommentTemplate& t, char* buf, std::size_t bufSize) {
    // A template is offered on every site, so an account id in it could be another site's.
    const std::string body = smatchet::ui::mention::DowngradeMentionTokens(t.Text);
    std::string next;
    const dt::ApplyOutcome outcome = dt::ApplyTemplate(buf, state.lastAppliedTemplate, body, bufSize, next);
    if (outcome == dt::ApplyOutcome::TooLong) {
        SmatchetToastManager::Instance().Push(
            SmatchetLocalization::T("composer.template_not_applied", "Template not applied"),
            SmatchetLocalization::T("composer.template_too_long",
                                    "The template does not fit: the description is too long. Nothing was changed."),
            ToastType::Warning);
        return false;
    }
    WriteBuffer(state, buf, bufSize, next);
    state.lastAppliedTemplate = body;
    state.planValid = false;
    return true;
}

// The Template picker: a filterable, arrow-navigable combo over the templates this project is offered.
bool DrawTemplatePicker(ComposerAssistState& state, const std::vector<CommentTemplate>& templates, char* buf,
                        std::size_t bufSize, const std::string& projectKey) {
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 10.0f);
    // The bar's controls are not Tab stops: Tab keeps moving field to field in the host form (the New Issue row's
    // Summary -> Description -> next field). The flag covers only this item, not the open dropdown's filter.
    ImGui::PushItemFlag(ImGuiItemFlags_NoTabStop, true);
    const bool open = ImGui::BeginCombo("##composer_template", SmatchetLocalization::T("composer.template", "Template"),
                                        ImGuiComboFlags_HeightLargest);
    ImGui::PopItemFlag();
    if (!open) {
        return false;
    }
    const std::vector<std::size_t> offered = dt::TemplatesForProject(templates, projectKey);
    std::vector<smatchet::dropdown::Item> items;
    items.reserve(offered.size());
    for (std::size_t idx : offered) {
        const CommentTemplate& t = templates[idx];
        smatchet::dropdown::Item item;
        item.Id = t.Id.c_str();
        item.Label = t.Title.c_str();
        item.Secondary = t.ProjectKey.empty() ? nullptr : t.ProjectKey.c_str();
        item.Tooltip = t.Text.c_str();
        items.push_back(item);
    }
    smatchet::dropdown::Options opts;
    opts.Hint = SmatchetLocalization::T("composer.template_filter", "Filter templates");
    opts.EmptyText = SmatchetLocalization::T("composer.no_templates", "No templates");
    opts.EmptyHint =
        SmatchetLocalization::T("composer.no_templates_hint", "Add description templates in Preferences > Editing.");
    const smatchet::dropdown::Event ev = smatchet::dropdown::DrawBody(items, opts);
    bool changed = false;
    if (ev.Kind == smatchet::dropdown::EventKind::Picked && ev.ItemIndex >= 0 &&
        static_cast<std::size_t>(ev.ItemIndex) < offered.size()) {
        changed = ApplyPicked(state, templates[offered[static_cast<std::size_t>(ev.ItemIndex)]], buf, bufSize);
    }
    ImGui::EndCombo();
    return changed;
}

constexpr ImGuiKey kMentionRowKeys[] = {ImGuiKey_UpArrow, ImGuiKey_DownArrow, ImGuiKey_Enter, ImGuiKey_KeypadEnter,
                                        ImGuiKey_Tab};

ImGuiID MentionKeyOwner(const ComposerAssistState& state) { return ImHashStr("composer_people", 0, state.inputId); }

void CloseMentionPopup(MentionPopupState& m) {
    m.Open = false;
    m.TextFull = false;
}

void AcceptMentionRow(MentionPopupState& m, std::size_t row) {
    if (row >= m.Rows.size()) {
        return;
    }
    m.Splice = MakeMentionSplice(m.Trigger, m.Rows[row]);
    CloseMentionPopup(m);
}

// Take the open popup's keys before the box and the host read theirs, and act on them. The lock hides a key from
// owner-less reads too. Up and Down cannot be hidden from the box, which takes them back while it is active: the input
// callback puts the caret back instead.
void ClaimMentionKeys(ComposerAssistState& state, bool inputHasCaret) {
    MentionPopupState& m = state.mention;
    m.Claim = MentionKeyClaim();
    m.PinCaret = false;
    if (!m.Open || !inputHasCaret) {
        return;
    }
    m.Claim = DecideMentionKeys(m.Open, m.Rows.size(), ImGui::GetIO().KeyMods != ImGuiMod_None);
    const ImGuiID owner = MentionKeyOwner(state);
    if (m.Claim.Rows) {
        for (ImGuiKey key : kMentionRowKeys) {
            ImGui::SetKeyOwner(key, owner, ImGuiInputFlags_LockThisFrame);
        }
        const int delta = (ImGui::IsKeyPressed(ImGuiKey_DownArrow, ImGuiInputFlags_Repeat, owner) ? 1 : 0) -
                          (ImGui::IsKeyPressed(ImGuiKey_UpArrow, ImGuiInputFlags_Repeat, owner) ? 1 : 0);
        if (delta != 0) {
            m.Highlight = MoveMentionHighlight(m.Highlight, delta, m.Rows.size());
            m.PinCaret = true;
        }
        if (ImGui::IsKeyPressed(ImGuiKey_Enter, ImGuiInputFlags_None, owner) ||
            ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, ImGuiInputFlags_None, owner) ||
            ImGui::IsKeyPressed(ImGuiKey_Tab, ImGuiInputFlags_None, owner)) {
            AcceptMentionRow(m, m.Highlight);
        }
    }
    if (m.Claim.Escape) {
        ImGui::SetKeyOwner(ImGuiKey_Escape, owner, ImGuiInputFlags_LockThisFrame);
        if (ImGui::IsKeyPressed(ImGuiKey_Escape, ImGuiInputFlags_None, owner)) {
            m.Dismissed = true;
            m.DismissedAt = m.Trigger.At;
            CloseMentionPopup(m);
        }
    }
}

KeyboardStamp s_boxCaret; // the last frame any composer box held the caret

// Ctrl+B / Ctrl+I on the box's own text, so ImGui records it as one undo step. Marks that do not fit change nothing.
void ApplyPendingFormat(ComposerAssistState& state, ImGuiInputTextCallbackData* data) {
    if (!state.formatPending) {
        return;
    }
    state.formatPending = false;
    // With nothing selected both ends keep the offset of an older selection: only the caret counts then.
    const bool selection = data->HasSelection();
    const FormatEdit edit =
        ToggleInlineFormat(std::string(data->Buf, static_cast<std::size_t>(data->BufTextLen)),
                           static_cast<std::size_t>(selection ? data->SelectionStart : data->CursorPos),
                           static_cast<std::size_t>(selection ? data->SelectionEnd : data->CursorPos), state.format);
    const std::size_t newLen = static_cast<std::size_t>(data->BufTextLen) - (edit.End - edit.Begin) + edit.Text.size();
    if (!edit.Changed || newLen >= static_cast<std::size_t>(data->BufSize)) {
        return;
    }
    const int begin = static_cast<int>(edit.Begin);
    if (edit.End > edit.Begin) {
        data->DeleteChars(begin, static_cast<int>(edit.End - edit.Begin));
    }
    if (!edit.Text.empty()) {
        data->InsertChars(begin, edit.Text.c_str());
    }
    data->SelectionStart = static_cast<int>(edit.SelStart);
    data->SelectionEnd = data->CursorPos = static_cast<int>(edit.SelEnd);
}

int ComposerInputCallback(ImGuiInputTextCallbackData* data) {
    ComposerAssistState& state = *static_cast<ComposerAssistState*>(data->UserData);
    MentionPopupState& m = state.mention;
    const auto setCaret = [data](int at) { data->CursorPos = data->SelectionStart = data->SelectionEnd = at; };
    if (m.PinCaret) {
        m.PinCaret = false;
        setCaret((std::min)(m.Caret, data->BufTextLen));
    }
    if (m.Splice.Pending) {
        const std::size_t len = static_cast<std::size_t>(data->BufTextLen);
        if (MentionSpliceMatches(m.Splice, data->Buf, len)) {
            if (MentionSpliceFits(m.Splice, len, static_cast<std::size_t>(data->BufSize))) {
                const int begin = static_cast<int>(m.Splice.Begin);
                data->DeleteChars(begin, static_cast<int>(m.Splice.End - m.Splice.Begin));
                data->InsertChars(begin, m.Splice.Text.c_str());
                setCaret(begin + static_cast<int>(m.Splice.Text.size()));
            } else {
                m.TextFull = true;
            }
        }
        m.Splice = MentionSplice();
    }
    ApplyPendingFormat(state, data);
    m.Caret = data->CursorPos;
    m.TriggerFrame = ImGui::GetFrameCount();
    m.Trigger = MentionTrigger();
    if (m.Supported && !data->HasSelection()) {
        m.Trigger = FindMentionTrigger(data->Buf, static_cast<std::size_t>(data->BufTextLen),
                                       static_cast<std::size_t>(data->CursorPos));
    }
    return 0;
}

// Start the live search for the current query when it is due: one at a time, on a worker.
void MaybeStartMentionSearch(const MentionPane& pane, MentionPopupState& m, const std::string& searchKey) {
    const bool running = !m.RunningKey.empty() && m.Search && m.Search->Get(m.RunningKey).InFlight;
    if (!MentionSearchDue(m.Query.size(), ImGui::GetTime() - m.QueryChangedAt, running)) {
        return;
    }
    // A full cache is replaced, but not while it holds the answer on screen.
    if (!m.Search || (m.Search->Size() > kMaxMentionCacheKeys && !m.Search->Get(searchKey).HasValue)) {
        m.Search = std::make_shared<MentionPopupState::SearchCache>();
    }
    MentionPopupState::SearchCache::Ticket ticket;
    if (!m.Search->TryBeginFetch(searchKey, pane.Connectivity, smatchet::offline::Clock::now(), ticket)) {
        return;
    }
    m.RunningKey = searchKey;
    const std::shared_ptr<MentionPopupState::SearchCache> cache = m.Search;
    const std::string backendKey = m.BackendKey;
    const std::string query = m.Query;
    const auto search = pane.Search;
    try {
        pane.LaunchWorker([search, cache, ticket, backendKey, query]() {
            try {
                smatchet::offline::RunKeyedFetch(*cache, ticket, [&]() { return search(backendKey, query); });
            } catch (const std::exception& ex) {
                LOG_WARN("ComposerAssist: people search did not complete: %s", ex.what()); // recorded as a failure
            }
        });
    } catch (const std::exception& ex) {
        // No worker could be started: record the failure, so the query backs off instead of staying in flight.
        LOG_WARN("ComposerAssist: people search could not start: %s", ex.what());
        cache->CompleteFailure(ticket, TrackerErrorUnknown("people search could not start"),
                               smatchet::offline::Clock::now());
    }
}

const char* MentionCueText(MentionCue cue) {
    switch (cue) {
    case MentionCue::Searching:
        return SmatchetLocalization::T("composer.people_searching", "Searching people...");
    case MentionCue::SavedOnly:
        return SmatchetLocalization::T("composer.people_offline", "Offline: showing saved people.");
    case MentionCue::SearchFailed:
        return SmatchetLocalization::T("composer.people_search_failed",
                                       "The people search failed. Only saved people are listed.");
    case MentionCue::NoSavedMatch:
        return SmatchetLocalization::T("composer.people_offline_no_match", "Offline: no saved person matches.");
    case MentionCue::NothingSaved:
        return SmatchetLocalization::T("composer.people_not_saved", "Offline: the people list is not saved yet.");
    case MentionCue::KeepTyping:
        return SmatchetLocalization::T("composer.people_keep_typing", "Keep typing to search people.");
    case MentionCue::NoMatch:
        return SmatchetLocalization::T("composer.people_no_match", "No match.");
    case MentionCue::None:
        break;
    }
    return nullptr;
}

// Re-rank when the query, the saved people or the arrival of a live answer changed.
void UpdateMentionRows(MentionPopupState& m, const std::vector<TrackerUser>& roster,
                       const std::vector<TrackerUser>* found) {
    const bool withAnswer = found != nullptr;
    if (m.RosterData == roster.data() && m.RosterSize == roster.size() && m.RankedWithAnswer == withAnswer) {
        return;
    }
    m.RosterData = roster.data();
    m.RosterSize = roster.size();
    m.RankedWithAnswer = withAnswer;
    // Keep the highlight on the same person when an answer adds rows around them.
    const std::string current = m.Highlight < m.Rows.size() ? m.Rows[m.Highlight].AccountId : std::string();
    m.Rows = RankMentionCandidates(m.Query, roster, found, m.Scratch);
    const auto same = std::find_if(m.Rows.begin(), m.Rows.end(),
                                   [&current](const MentionCandidate& c) { return c.AccountId == current; });
    m.Highlight = same != m.Rows.end() ? static_cast<std::size_t>(same - m.Rows.begin()) : 0;
}

// Below the caret's line, or above it where there is no room below.
ImVec2 MentionPopupPos(MentionPopupState& m, const ImVec2& size) {
    const ImGuiContext& g = *ImGui::GetCurrentContext();
    // The box leaves its caret position here for the IME. A press on a row deactivates the box and leaves none: the
    // last one is kept, so the row stays under the pointer.
    if (g.PlatformImeData.WantVisible) {
        m.Anchor = g.PlatformImeData.InputPos;
        m.AnchorHeight = g.PlatformImeData.InputLineHeight;
        m.AnchorSet = true;
    }
    const ImVec2 top = m.AnchorSet ? m.Anchor : ImGui::GetItemRectMin();
    const float lineHeight = m.AnchorSet ? m.AnchorHeight : ImGui::GetItemRectSize().y;
    const ImGuiViewport* viewport = ImGui::GetWindowViewport();
    const ImVec2 workMax(viewport->WorkPos.x + viewport->WorkSize.x, viewport->WorkPos.y + viewport->WorkSize.y);
    ImVec2 pos(top.x, top.y + lineHeight + ImGui::GetStyle().ItemSpacing.y);
    if (pos.y + size.y > workMax.y) {
        pos.y = top.y - size.y - ImGui::GetStyle().ItemSpacing.y;
    }
    pos.x = (std::max)(viewport->WorkPos.x, (std::min)(pos.x, workMax.x - size.x));
    pos.y = (std::max)(viewport->WorkPos.y, pos.y);
    return pos;
}

void DrawMentionRows(ComposerAssistState& state, const char* cue) {
    MentionPopupState& m = state.mention;
    const ImGuiStyle& style = ImGui::GetStyle();
    const float lines = static_cast<float>(m.Rows.size() + (cue != nullptr ? 1 : 0));
    // Wide enough for the whole cue: it says when the rows are only the saved people.
    const float cueWidth = cue != nullptr ? ImGui::CalcTextSize(cue).x + style.WindowPadding.x * 2.0f : 0.0f;
    const ImVec2 size(
        (std::min)((std::max)(ImGui::GetFontSize() * 20.0f, cueWidth), ImGui::GetWindowViewport()->WorkSize.x),
        lines * ImGui::GetTextLineHeightWithSpacing() + style.WindowPadding.y * 2.0f);
    ImGui::SetNextWindowPos(MentionPopupPos(m, size), ImGuiCond_Always);
    ImGui::SetNextWindowSize(size, ImGuiCond_Always);
    std::size_t clicked = m.Rows.size();
    if (ImGui::Begin("##composer_people", nullptr,
                     ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                         ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav)) {
        ImGui::BringWindowToDisplayFront(ImGui::GetCurrentWindow());
        for (std::size_t i = 0; i < m.Rows.size(); ++i) {
            ImGui::PushID(static_cast<int>(i));
            ImGui::Selectable("##person", i == m.Highlight);
            // On the press, not the release: the press takes the caret out of the box, which closes the popup.
            if (ImGui::IsItemClicked(ImGuiMouseButton_Left)) {
                clicked = i;
            }
            ImGui::SameLine(0.0f, 0.0f);
            ImGui::TextUnformatted(m.Rows[i].DisplayName.c_str());
            ImGui::PopID();
        }
        if (cue != nullptr) {
            ImGui::TextDisabled("%s", cue);
        }
    }
    ImGui::End();
    if (clicked < m.Rows.size()) {
        AcceptMentionRow(m, clicked);
        state.focusInputPending = true; // the callback inserts the person once the box is active again
    }
}

} // namespace

void BeginFrame(ComposerAssistState& state) {
    // Focus seen on a frame the preview was not drawn (its cell clipped, the host closed) no longer holds.
    if (state.previewDrawnFrame < ImGui::GetFrameCount() - 1) {
        state.previewFocused = false;
    }
    const bool inputHasCaret = state.inputId != 0 && ImGui::GetActiveID() == state.inputId;
    const bool previewHasFocus = state.previewOn && state.previewFocused;
    if ((inputHasCaret || previewHasFocus) && ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_P)) {
        TogglePreview(state);
    }
    const bool bold = ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_B);
    state.formatPending = inputHasCaret && (bold || ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_I));
    state.format = bold ? InlineFormat::Bold : InlineFormat::Italic;
    ClaimMentionKeys(state, inputHasCaret && !state.previewOn);
}

bool DrawBar(ComposerAssistState& state, const ComposerOptions& opts, const std::vector<CommentTemplate>& templates,
             char* buf, std::size_t bufSize, const std::string& projectKey) {
    if (buf == nullptr || bufSize == 0) {
        return false;
    }
    // No ID scope of its own: each host draws one composer inside its own window or table cell, which scopes these ids.
    bool changed = false;
    if (opts.templates) {
        changed = DrawTemplatePicker(state, templates, buf, bufSize, projectKey);
        ImGui::SameLine();
    }
    if (opts.preview) {
        const char* label = state.previewOn ? SmatchetLocalization::T("composer.edit", "Edit")
                                            : SmatchetLocalization::T("composer.preview", "Preview");
        ImGui::PushItemFlag(ImGuiItemFlags_NoTabStop, true); // not a Tab stop, like the Template picker
        const bool clicked = KeyHintButton(label, "Ctrl+P");
        ImGui::PopItemFlag();
        if (clicked) {
            TogglePreview(state);
        }
        ImGui::SameLine();
    }
    ImGui::AlignTextToFramePadding();
    ImGui::TextDisabled(
        "%s", KeyNamedText(
                  SmatchetLocalization::T("composer.markdown_hint",
                                          "Markdown: **bold** (Ctrl+B), *em* (Ctrl+I), # heading, - list, ```code```"))
                  .c_str());
    return changed;
}

bool PreviewActive(const ComposerAssistState& state) { return state.previewOn; }

void DrawPreview(ComposerAssistState& state, const char* buf, const ImVec2& size) {
    const char* text = buf != nullptr ? buf : "";
    const std::size_t len = std::strlen(text);
    // The plan is parsed only when the text changes (a template applied while the preview shows); frames in between
    // draw the cached plan.
    const std::uint64_t hash = MarkdownPreviewRender::HashContent(text, len);
    if (!state.plan) {
        state.plan = MarkdownPreviewRender::MakePlan();
    }
    if (!state.planValid || hash != state.planHash) {
        MarkdownPreviewRender::BuildPlan(std::string(text, len), *state.plan);
        state.planHash = hash;
        state.planValid = true;
    }
    ImGui::PushID(&state);
    ImGui::BeginChild("##composer_preview", size, ImGuiChildFlags_Borders | ImGuiChildFlags_NavFlattened);
    if (state.focusPreviewPending) {
        ImGui::SetWindowFocus();
        state.focusPreviewPending = false;
    }
    if (len == 0) {
        ImGui::TextDisabled("%s", SmatchetLocalization::T("composer.preview_empty", "Nothing to preview yet."));
    } else {
        MarkdownPreviewRender::Options ro;
        ro.mode = MarkdownPreviewRender::Mode::Full;
        ro.clickableLinks = false; // a draft's own links are shown, not followed, while it is being written
        MarkdownPreviewRender::RenderPlan(*state.plan, ro);
    }
    // The preview child itself (and windows nested in it), never the host window or its popups.
    state.previewFocused = ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows | ImGuiFocusedFlags_NoPopupHierarchy);
    state.previewDrawnFrame = ImGui::GetFrameCount();
    ImGui::EndChild();
    ImGui::PopID();
}

bool ConsumeFocusInput(ComposerAssistState& state) {
    const bool pending = state.focusInputPending;
    state.focusInputPending = false;
    return pending;
}

void NoteInput(ComposerAssistState& state) {
    state.inputId = ImGui::GetItemID();
    state.inputActive = ImGui::IsItemActive();
    if (state.inputActive) {
        s_boxCaret.Note(ImGui::GetFrameCount());
    }
}

bool AnyBoxHasCaret() { return s_boxCaret.HeldAt(ImGui::GetFrameCount()); }

bool PopupOwnsKey(const ComposerAssistState& state, ImGuiKey key) {
    if (key == ImGuiKey_Escape) {
        return state.mention.Claim.Escape;
    }
    return state.mention.Claim.Rows &&
           std::find(std::begin(kMentionRowKeys), std::end(kMentionRowKeys), key) != std::end(kMentionRowKeys);
}

ImGuiInputTextCallback InputCallback() { return &ComposerInputCallback; }

void* CallbackUserData(ComposerAssistState& state) { return &state; }

void LatchPane(ComposerAssistState& state, const std::string& backendKey, bool supportsMentions) {
    MentionPopupState& m = state.mention;
    if (m.BackendKey.empty()) {
        m.BackendKey = backendKey;
    }
    m.Supported = m.Supported || (supportsMentions && !backendKey.empty() && backendKey == m.BackendKey);
}

void RelatchPane(ComposerAssistState& state, const std::string& backendKey, bool supportsMentions) {
    CloseMentionPopup(state.mention);
    state.mention.BackendKey.clear();
    state.mention.Supported = false;
    LatchPane(state, backendKey, supportsMentions);
}

bool MentionIdle(const ComposerAssistState& state) {
    const MentionPopupState& m = state.mention;
    const bool callbackRan = m.TriggerFrame == ImGui::GetFrameCount();
    return !m.Open && !(callbackRan && (m.Trigger.Active || m.Dismissed));
}

void DrawMentionPopup(const MentionPane& pane, ComposerAssistState& state, const ComposerOptions& opts) {
    MentionPopupState& m = state.mention;
    if (!opts.mentions || pane.SavedPeople == nullptr) {
        return;
    }
    LatchPane(state, pane.BackendKey, pane.SupportsMentions);
    const bool callbackRan = m.TriggerFrame == ImGui::GetFrameCount();
    const bool seen = callbackRan && m.Trigger.Active;
    // Esc holds for its `@` until the caret leaves that name, not merely while the box is without the caret.
    if (callbackRan && (!seen || m.Trigger.At != m.DismissedAt)) {
        m.Dismissed = false;
    }
    // A press on a row takes the caret out of the box before the row sees it: keep the popup for that frame.
    const bool pressed = m.Open && ImGui::IsMouseClicked(ImGuiMouseButton_Left);
    // The saved people are the focused pane's: after a focus change they are another site's.
    if (!seen || m.Dismissed || m.Splice.Pending || !(state.inputActive || pressed) ||
        pane.BackendKey != m.BackendKey) {
        CloseMentionPopup(m);
        return;
    }
    if (!m.Open || m.Query != m.Trigger.Query) {
        m.TextFull = m.TextFull && m.Query == m.Trigger.Query; // it stands until the query changes
        m.AnchorSet = m.Open && m.AnchorSet;
        m.Open = true;
        m.Query = m.Trigger.Query;
        m.QueryChangedAt = ImGui::GetTime();
        m.Highlight = 0;
        m.Rows.clear();
        m.RosterData = nullptr;
        m.RosterSize = static_cast<std::size_t>(-1); // not ranked yet
    }
    const std::string searchKey = MentionSearchKey(m.BackendKey, m.Query);
    MaybeStartMentionSearch(pane, m, searchKey);
    const MentionPopupState::SearchCache::Entry answer =
        m.Search ? m.Search->Get(searchKey) : MentionPopupState::SearchCache::Entry();
    UpdateMentionRows(m, *pane.SavedPeople, answer.HasValue ? &answer.Payload : nullptr);

    MentionCueInputs in;
    in.HasRows = !m.Rows.empty();
    in.RosterEmpty = pane.SavedPeople->empty();
    in.Offline = smatchet::offline::IsOfflineState(pane.Connectivity);
    in.QuerySearchable = m.Query.size() >= kMinMentionSearchBytes;
    in.AnswerLive = answer.Live;
    in.SearchFailed = answer.LastAttemptFailed;
    const char* cue =
        m.TextFull ? SmatchetLocalization::T("composer.people_text_full", "The text is full: the mention does not fit.")
                   : MentionCueText(DecideMentionCue(in));
    // Taken now so that the next frame's Esc or Tab is the popup's before ImGui's own navigation looks at it.
    ImGui::SetKeyOwner(ImGuiKey_Escape, MentionKeyOwner(state));
    if (!m.Rows.empty() && ImGui::GetIO().KeyMods == ImGuiMod_None) { // Shift+Tab still moves back
        ImGui::SetKeyOwner(ImGuiKey_Tab, MentionKeyOwner(state));
    }
    DrawMentionRows(state, cue);
}

std::string TextForSend(const ComposerAssistState& state, const std::string& text, const std::string& sendBackendKey,
                        const TrackerConfig& cfg) {
    return MentionTextForSend(text, state.mention.Supported, state.mention.BackendKey, sendBackendKey,
                              cache_keys::ActiveJiraSiteCacheKey(cfg));
}

void Reset(ComposerAssistState& state) {
    MentionPopupState& m = state.mention;
    m.BackendKey.clear();
    m.Supported = false;
    m.Trigger = MentionTrigger();
    m.Splice = MentionSplice();
    m.Claim = MentionKeyClaim();
    m.Dismissed = false;
    CloseMentionPopup(m);
    state.lastAppliedTemplate.clear();
    state.previewOn = false;
    state.previewFocused = false;
    state.focusPreviewPending = false;
    state.focusInputPending = false;
    state.planValid = false;
    state.formatPending = false;
}

void ResetForNextText(ComposerAssistState& state) {
    const std::string pane = state.mention.BackendKey;
    const bool supported = state.mention.Supported;
    Reset(state);
    state.mention.BackendKey = pane;
    state.mention.Supported = supported;
}

} // namespace composer
} // namespace ui
} // namespace smatchet
