#include "SmatchetAiAssistantUi.h"
#include "DraftStore.h"

#if defined(SMATCHET_WITH_AI)

#include "Ui/SmatchetInput.h"
#include "Ui/SmatchetAiAssistantUi_detail.h"

#include "AiAssistantController.h"
#include "AiAssistantInputSeedDecision.h"
#include "AiAssistantSendButton.h"
#include "AiChatTimestamp.h"
#include "AiClientFactory.h"
#include "MarkdownPreviewRender.h"
#include "SelectableTextRun.h"
#include "AiContextBuilder.h"
#include "AiModelCatalog.h"
#include "AiOutboundConsent.h"
#include "AiTypes.h"
#include "AppController.h"
#include "CacheEvictionPolicy.h"
#include "ConfigManager.h"
#include "ConfigSaveWorker.h"
#include "DictationInsertionRouter.h"
#include "TunableLimits.h"
#include "Logger.h"
#include "MemoryTelemetry.h"
#include "SmatchetChatPersistWorker.h"
#include "SmatchetDockNodeIds.h"
#include "SmatchetHelpMarker.h"
#include "SmatchetImGuiFonts.h"
#include "SmatchetLocalization.h"
#include "SmatchetTheme.h"
#include "SmatchetToast.h"
#include "SmatchetUiSession.h"
#include "SmatchetWindowExpand.h"
#include "SpreadsheetState.h"
#include "UiPerfMonitor.h"
// Vendored Font Awesome 6 icon-name macros (zlib licence). Pulled in
// unconditionally — when the FA TTF is missing at runtime the UI falls
// back to short text labels via SmatchetAreFaIconsLoaded().
#include "IconsFontAwesome6.h"

#include "imgui.h"
// `imgui_internal.h` must be pulled BEFORE the `#define ImGui SmatchetLocalizedImGui`
// macro below — same ordering as SmatchetUI_MainMenu.cpp. Needed for the window
// lookups the panel's focus return uses (ImGuiWindow, FindWindowByID). The
// dictation reload that also needed it is drained once per frame by
// SmatchetLocalizedImGui::ApplyPendingDictationReload (#2458).
#include "imgui_internal.h"
#include "Ui/SmatchetDialogScope.h"
#include "Ui/AiComposerPure.h"
#include "Ui/SmatchetAiComposerUi.h"
#include "SmatchetLocalizedImGui.h"
#include "StringUtil.h"
// Routes all ImGui::* calls in this TU through the localization/wrapper namespace.
#define ImGui SmatchetLocalizedImGui

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

namespace {

constexpr float kInputRowsTall = 4.0f;
constexpr int kInputBufCap = 8 * 1024;

// Single source of truth for the first-send outbound-context consent popup id.
// Used by both the OpenPopup in DispatchAiSend's gate and the BeginPopupModal in
// DrawOutboundConsentModal — a shared constant so the two can never drift apart.
const char* const kOutboundConsentPopupId = "##AiOutboundConsent";

// Process-static char buffer for the chat input. Hoisted to namespace scope
// (originally a function-static inside DrawInputAndButtons) so the panel-level
// dictation register / unregister can address it without exposing a getter.
// Lifetime is for the life of the process; explicit clearing happens on Send
// and on panel close.
std::array<char, kInputBufCap> s_inputCharBuf{};
bool s_inputCharBufSeeded = false;

// Bytes ImGui accepted for the message box in the current frame, typed or pasted, before its own cut to the
// room left in `s_inputCharBuf`. Counted by CountAcceptedInputBytes, UI thread only.
int s_inputAcceptedBytes = 0;
// The user was told that the box is full; typing on in a full box is not worth another toast per key.
bool s_inputFullAnnounced = false;

// Frame on which the user last asked for the panel (shortcut, Windows menu, side-bar reveal); -1 when
// there is no request. The caret goes into the message box once from it. A panel that is merely
// restored open at startup never sets it, so it does not take the keyboard from the grid.
int s_caretRequestFrame = -1;
// Long enough to outlive the frame an inactive dock tab needs to come to the front, short enough
// that the caret never jumps in later when the user clicks that tab themselves.
constexpr int kCaretRequestMaxAgeFrames = 3;
// Item id of the message box, taken right after it is drawn.
ImGuiID s_inputItemId = 0;
// Window that had the keyboard when the user asked for the panel. Esc in an idle message box hands
// the keyboard back to it. Kept as an id because the window can be gone by then. 0 = none.
ImGuiID s_focusReturnWindowId = 0;
// Last frame on which the panel itself, not a popup above it, had the keyboard.
int s_panelOwnedKeyboardFrame = -1;
// Esc presses that stopped a reply (read by the UI tests).
int s_escStopCount = 0;

// CallbackCharFilter handler of the message box: counts what goes in and filters nothing. ImGui itself cuts
// an insert to the room left, on a whole character, so the buffer, its edit state and its undo steps agree.
// CallbackResize must stay off: it disables that cut, and the text past the fixed buffer then has to be
// removed again behind the back of the undo steps (#1699, #3187, #3226).
int CountAcceptedInputBytes(ImGuiInputTextCallbackData* data) {
    if (data->EventFlag == ImGuiInputTextFlags_CallbackCharFilter) {
        char utf8[5];
        s_inputAcceptedBytes += ImTextCharToUtf8(utf8, data->EventChar);
    }
    return 0; // keep the character
}

// Bytes selected in the message box, which the next insert replaces. 0 while it is not being edited, and when
// ImGui is about to reload it (after dictation), which drops the selection.
int SelectedInputBytes() {
    const ImGuiInputTextState* const state = ImGui::GetInputTextState(s_inputItemId);
    if (state == nullptr || ImGui::GetActiveID() != s_inputItemId || state->WantReloadUserBuf) {
        return 0;
    }
    return std::abs(state->GetSelectionEnd() - state->GetSelectionStart());
}

// Whether a paste key was pressed for the message box in this frame. With ImGuiInputFlags_Repeat a held key counts
// each time it repeats, as the box itself does.
bool PasteKeyPressed(ImGuiInputFlags flags) {
    return ImGui::GetActiveID() == s_inputItemId && (ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_V, flags) ||
                                                     ImGui::IsKeyChordPressed(ImGuiMod_Shift | ImGuiKey_Insert, flags));
}

// Tells the user about text that did not fit. Each press of a paste key is reported; typing on in a full box, or
// holding the paste key down, once.
void AnnounceDroppedInput(int bytesBefore, int bytesSelected, bool pasted, bool pasteRepeats) {
    if (bytesBefore + 4 < kInputBufCap) { // room for any character again
        s_inputFullAnnounced = false;
    }
    if (s_inputAcceptedBytes == 0) {
        return;
    }
    const std::size_t dropped =
        smatchet::ai::AiTruncatedPasteDroppedBytes(bytesBefore - bytesSelected + s_inputAcceptedBytes, kInputBufCap);
    if (dropped == 0 || (s_inputFullAnnounced && !pasted)) {
        return;
    }
    s_inputFullAnnounced = true;
    if (!pasted && !pasteRepeats) {
        SmatchetToastManager::Instance().Push(SmatchetLocalization::T("ai.input_full.title", "Message box is full"),
                                              SmatchetLocalization::Format("ai.input_full.body",
                                                                           "New text is not added (input limit %d KB)",
                                                                           kInputBufCap / 1024),
                                              ToastType::Warning, 5000);
        return;
    }
    const int droppedKb = static_cast<int>((dropped + 1023u) / 1024u); // round up, min 1 KB
    SmatchetToastManager::Instance().Push(SmatchetLocalization::T("ai.paste_truncated.title", "Paste truncated"),
                                          SmatchetLocalization::Format("ai.paste_truncated.body",
                                                                       "%d KB dropped (input limit %d KB)", droppedKb,
                                                                       kInputBufCap / 1024),
                                          ToastType::Warning, 5000);
    LOG_WARN("AiAssistantUi: paste truncated — about %zu bytes dropped (input cap %d bytes).", dropped, kInputBufCap);
}

// Phase F — auto-send-on-punctuation hand-off slot. The dictation router calls
// the registered send callback from `RunHotkeyRelease_Worker`'s UI-thread
// post-insertion path (MainThreadDispatcher drain); the callback flips this
// atomic. The next AI-assistant panel draw observes the flag and invokes
// `dispatchSend()` with the just-inserted text. Atomic so a flip-and-poll race
// across frames is well-defined; the actual send still runs on the UI thread.
std::atomic<bool> s_pendingAutoSend{false};
bool s_autoSendCallbackRegistered = false;

// UX pillar 2: ConfigManager::Save performs a synchronous JSON encode + atomic
// file replace; even when the user is only toggling a checkbox the resulting
// disk write can easily breach the 6.94 ms per-frame UI budget on a slow disk.
// Hand the save to the single coalescing config-save worker (snapshot by value,
// latest-per-kind wins, write serialized + off the UI thread). Replaces the
// former per-save detached-thread shim now that the shared worker exists.
void ScheduleConfigSaveDetached(const TrackerConfig& cfg) { smatchet::config_save::EnqueueTrackerConfig(cfg); }

void HydrateFromConfigOnce(AppController& app, UiDrawSession& d) {
    static bool s_stateInitialised = false;
    if (!s_stateInitialised) {
        s_stateInitialised = true;
        d.assistantPanelOpen = d.cfg.AssistantPanelOpen;
        if (d.assistantInputBuf.capacity() < static_cast<size_t>(kInputBufCap)) {
            d.assistantInputBuf.reserve(kInputBufCap);
        }
    }
    // The history lives in the local cache, which opens on a worker: reading it before it is published finds nothing
    // and would leave the panel without the user's history for the whole session. So the read waits for the open, and
    // every later open that ends on the file (the Preferences Retry after a session-only start) reads it again. An open
    // is told apart by the controller's published-open counter, so one that happens while this panel is not drawn
    // (another page of the mobile shell) is still noticed, and one that ends session-only again keeps the turns held
    // here. The Retry clears `assistantHistoryHydrated` itself, so no reply is stored in the new file before this read.
    static unsigned s_seenOpenGeneration = 0;
    const unsigned openGeneration = app.LocalCacheOpenGeneration();
    if (app.IsLocalCacheOpening() || openGeneration == s_seenOpenGeneration) {
        return;
    }
    s_seenOpenGeneration = openGeneration;
    if (app.GetLocalCacheStatus().State != smatchet::persistence::LocalCacheState::Ready) {
        d.assistantHistoryHydrated = true; // a memory-only cache holds nothing to read; the panel is usable
        return;
    }
    d.assistantHistoryHydrated = false; // gates Send and pin-toggle until the file's rows are in

    // Load persisted chat history through the AppController wrapper (which forwards to LocalCacheManager).
    // Until the load completes, `assistantHistoryHydrated = false` disables Send and pin-toggle, so no turn is sent
    // that the loaded rows would replace and never store. Pillar 2: the read always runs on a worker. The
    // cache connection is serialized, so even a small SELECT can wait behind a long worker transaction, and
    // an inline read would hold the frame for that whole wait; the panel shows its not-hydrated state for
    // a frame or more instead.
    const std::size_t cap =
        static_cast<std::size_t>(d.cfg.AssistantHistoryMaxRows > 0 ? d.cfg.AssistantHistoryMaxRows : 500);
    // Turns no file has yet (a session-only start, then the Preferences Retry) follow the loaded rows and are
    // stored with them. That holds for a reply still on its way too: one that ends before the rows are in joins
    // the turns held here, one that ends later is stored like any other, below its question either way.
    // The worker cannot read d.cfg safely, so the cap is captured by value. Pillar 3: the worker captures `app`
    // by pointer; AppController outlives any panel frame because `~AppController` joins `chat_persist::Stop()`
    // before the LCM destructs, and `g_ui` is process-static. The posted callback may run after the panel was
    // closed and reopened; it only writes `d.assistantHistory` / `d.assistantHistoryRowIds` /
    // `d.assistantHistoryHydrated`, all of which live on the same `UiDrawSession`.
    AppController* appPtr = &app;
    // Joined background-task pool, not a raw detached thread — the no-detach lint forbids that.
    // Joined at shutdown, which is exactly the lifetime guarantee the comment above relies on.
    app.LaunchBackgroundTask([appPtr, cap]() {
        std::vector<AiMessage> loaded;
        std::vector<std::int64_t> ids;
        bool readFailed = true;
        try {
            readFailed = !appPtr->LoadAiChatMessages(cap, loaded, ids);
        } catch (...) {
            // The panel stays usable without the older turns: the turns held here are still stored, and a clear leaves
            // the unread ones alone.
            LOG_WARN("AiAssistantUi: the stored chat history could not be read.");
            loaded.clear();
            ids.clear();
        }
        appPtr->PostCompletionToMainThread([loaded = std::move(loaded), ids = std::move(ids), readFailed]() mutable {
            const std::size_t firstNew = smatchet::ai::AiAppendUnstoredTurns(loaded, ids, g_ui.assistantHistory);
            g_ui.assistantHistory = std::move(loaded);
            g_ui.assistantHistoryRowIds = std::move(ids);
            g_ui.assistantHistoryLoadFailed = readFailed;
            g_ui.assistantHistoryHydrated = true;
            for (std::size_t i = firstNew; i < g_ui.assistantHistory.size(); ++i) {
                smatchet::ai::chat_persist::EnqueueAppendAndTrim(g_ui.assistantHistory[i], i,
                                                                 g_ui.cfg.AssistantHistoryMaxRows);
            }
        });
    });
}

void PersistOpenStateImmediate(UiDrawSession& d) {
    if (d.cfg.AssistantPanelOpen != d.assistantPanelOpen) {
        d.cfg.AssistantPanelOpen = d.assistantPanelOpen;
        ScheduleConfigSaveDetached(d.cfg);
    }
}

// Per-message md4c plan cache. Pillar 1 opt #1 — finalised (non-streaming)
// chat messages have immutable content; cache their parsed plan and replay it
// each frame instead of re-running md_parse. Keyed by 64-bit content hash;
// `contentLen` retained as a cheap collision detector (same hash + same len
// is treated as a hit; hash collisions on different lengths fall through to
// rebuild). FIFO cap (limits::Get().AiMaxCachedPlans, default 256) keeps memory bounded across
// long chat sessions.
// Aggregate byte cap (Phase 4; limits::Get().AiPlanCacheMaxMiB, default 4 MiB), alongside the
// entry cap. Proxies the parsed-plan AST size by the cached message's source length — the AST is
// larger but tracks content length, and the source length is free to measure. 4 MiB of summed
// markdown source is well past any sane chat history.
struct CachedPlanEntry {
    std::size_t contentLen = 0;
    MarkdownPreviewRender::PreviewPlanPtr plan;
};
// Process-static — one AI panel exists in the app at a time.
std::unordered_map<std::uint64_t, CachedPlanEntry> s_planCache;
std::vector<std::uint64_t> s_planCacheInsertionOrder;
// Running Σ contentLen over s_planCache, maintained on insert/evict/clear. Mirrored to the
// memtel atomic so the perf.memory gauge reads it without reaching into this TU.
std::size_t s_planCacheBytes = 0;

// Per-message render caches. File-scope (not function-local statics) so the "Clear conversation"
// action can drop them in one call — once history is wiped their content/index-keyed entries are
// pure garbage that would otherwise linger for the rest of the session.
//   - height cache: realised layout height per finalised message, for off-screen culling.
//   - hover cache: whether the action row was active last frame, per message index, for the
//     show-on-hover alpha gate; the 1-frame lag avoids an ImGui hover-detection chicken-and-egg.
std::unordered_map<std::uint64_t, float> s_messageHeightCache;
std::unordered_map<std::size_t, bool> s_turnActiveLastFrame;
// Index-keyed body-hash cache (0 = unset). Finalised history messages are immutable and the
// vector only changes size (push_back / clear / hydrate), so caching the content hash per index
// removes the O(body bytes) re-hash every frame for every culled off-screen turn. Reset on any
// history-size change in DrawHistoryArea, mirroring the Y-cache.
std::vector<std::uint64_t> s_messageHashCache;

void PublishPlanCacheBytes() {
    smatchet::memtel::PlanCacheApproxBytes().store(s_planCacheBytes, std::memory_order_relaxed);
}

// Drops the oldest plans until `newPlans` more, of `newBytes` source bytes, fit under the caps.
void EvictPlansFor(std::size_t newPlans, std::size_t newBytes) {
    const smatchet::limits::LimitsConfig lim = smatchet::limits::Get();
    const std::size_t maxPlans = static_cast<std::size_t>(lim.AiMaxCachedPlans);
    const std::size_t maxPlanBytes = smatchet::limits::MiB(lim.AiPlanCacheMaxMiB);
    std::size_t evicted = 0;
    while (evicted < s_planCacheInsertionOrder.size() &&
           smatchet::CacheOverCap(s_planCacheInsertionOrder.size() - evicted + newPlans, s_planCacheBytes + newBytes,
                                  maxPlans, maxPlanBytes)) {
        const auto victim = s_planCache.find(s_planCacheInsertionOrder[evicted]);
        ++evicted;
        if (victim != s_planCache.end()) {
            s_planCacheBytes -= victim->second.contentLen;
            s_planCache.erase(victim);
        }
    }
    if (evicted > 0) {
        s_planCacheInsertionOrder.erase(s_planCacheInsertionOrder.begin(),
                                        s_planCacheInsertionOrder.begin() + static_cast<std::ptrdiff_t>(evicted));
        PublishPlanCacheBytes();
    }
}

// `keepAll`: every turn is drawn in this frame, so evicting one for another would parse them all again in each frame.
// The cache may then pass its caps until the caller evicts.
// `key` is the caller's already-computed HashContent(content) — RenderHistoryTurn owns the
// per-index hash cache, so re-hashing here would pay the O(body bytes) cost twice per visible turn.
const MarkdownPreviewRender::PreviewPlan& GetOrBuildPlanForMessage(const std::string& content, std::uint64_t key,
                                                                   bool keepAll) {
    auto it = s_planCache.find(key);
    if (it != s_planCache.end() && it->second.contentLen == content.size()) {
        return *it->second.plan;
    }
    // Cache miss or hash collision on different length. Build the plan first, evict second, then
    // insert — so the new entry is never a candidate for its own eviction pass. Post-insert figures
    // are passed to CacheOverCap so the loop makes room for the new item's size; only pre-existing
    // entries are ever dropped because the new key is not yet in the insertion-order vector.
    CachedPlanEntry entry;
    entry.contentLen = content.size();
    entry.plan = MarkdownPreviewRender::MakePlan();
    MarkdownPreviewRender::BuildPlan(content, *entry.plan);
    if (!keepAll) {
        EvictPlansFor(1, content.size());
    }
    const auto inserted = s_planCache.emplace(key, std::move(entry));
    s_planCacheInsertionOrder.push_back(key);
    s_planCacheBytes += content.size();
    PublishPlanCacheBytes();
    return *inserted.first->second.plan;
}

// Drop every per-conversation render cache. Called when history is cleared so stale entries do
// not survive the session.
void ClearAiRenderCaches() {
    s_planCache.clear();
    s_planCacheInsertionOrder.clear();
    s_planCacheBytes = 0;
    PublishPlanCacheBytes();
    s_messageHeightCache.clear();
    s_turnActiveLastFrame.clear();
    s_messageHashCache.clear();
}

// True (and updates the stored basis) when the layout basis for cached message heights has
// changed since the last call — font, font size or content-wrap width. Cached heights are pixel
// layouts, so a font or width change makes every cached value stale; the caller clears the
// height cache on a true return. The >1px width threshold ignores sub-pixel jitter, so a
// steady-state frame returns false and pays nothing.
bool AiLayoutBasisChanged(float fontSize, float wrapWidth, float& lastFontSize, float& lastWrapWidth) {
    static ImGuiID s_lastFontId = 0;
    const ImGuiID fontId = ImGui::GetFont()->FontId;
    if (fontId != s_lastFontId || fontSize != lastFontSize || std::fabs(wrapWidth - lastWrapWidth) > 1.0f) {
        s_lastFontId = fontId;
        lastFontSize = fontSize;
        lastWrapWidth = wrapWidth;
        return true;
    }
    return false;
}

// Toggle the Pinned flag on a chat message and route the persistence side-effect
// through the chat_persist worker. No-op (warn) when the row hasn't been
// persisted yet (rowId == -1 means the worker hasn't reported back the SQLite
// id for this freshly-appended message). On the next launch, hydrate will pick
// up the row with its post-restart id and the toggle will work.
void TogglePinAndPersist(UiDrawSession& d, std::size_t messageIndex, bool newPinnedState) {
    if (messageIndex >= d.assistantHistory.size()) {
        return;
    }
    d.assistantHistory[messageIndex].Pinned = newPinnedState;
    if (!d.assistantHistoryHydrated || messageIndex >= d.assistantHistoryRowIds.size()) {
        return; // while the history reloads, the row ids belong to a cache that is being replaced
    }
    const std::int64_t rowId = d.assistantHistoryRowIds[messageIndex];
    if (rowId <= 0) {
        // Persist hasn't completed yet for this message; pin survives the
        // session but not a restart. Log so a tester can correlate the
        // missing-on-restart pin with this race condition.
        LOG_TRACE("ai-chat: pin toggle on un-persisted message (idx=%zu); in-memory only", messageIndex);
        return;
    }
    smatchet::ai::chat_persist::Op op;
    op.kind = smatchet::ai::chat_persist::OpKind::UpdatePin;
    op.rowId = rowId;
    op.pinned = newPinnedState;
    smatchet::ai::chat_persist::Enqueue(std::move(op));
}

// Render the pinned-bookmarks strip above the history scroll child.
// Only emits anything when at least one message is pinned; the slot is otherwise
// zero-height (no layout reservation, no separator). Click on a row scrolls the
// history to the corresponding message; the trailing X unpins.
void DrawPinStripIfAny(UiDrawSession& d) {
    SMATCHET_UI_PERF_SCOPE("ai_chat.history.pin_strip");
    if (d.assistantHistory.empty()) {
        return;
    }
    // Count once via std::count_if; reused below to size the strip.
    const auto pinnedCount = std::count_if(d.assistantHistory.begin(), d.assistantHistory.end(),
                                           [](const AiMessage& m) { return m.Pinned; });
    if (pinnedCount == 0) {
        return;
    }

    const SmatchetThemeAiColors& ai = SmatchetTheme::GetActiveAiColors();
    const ImVec4 stripBg(ai.AiPinStripBg[0], ai.AiPinStripBg[1], ai.AiPinStripBg[2], ai.AiPinStripBg[3]);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, stripBg);
    // Auto-height: rows are full-text-line + tiny vertical pad. AlwaysAutoResize-like
    // behaviour via height=0 only works for vertical layout, so we measure: each row
    // is one TextLineHeightWithSpacing + IconSpacing. Cap visible rows (default 4,
    // limits::Get().AiPinnedRowsVisibleMax) so a user who pins 50 messages doesn't lose the
    // entire history panel.
    const int maxVisiblePinRows = smatchet::limits::Get().AiPinnedRowsVisibleMax;
    const int visibleRows = (std::min)(static_cast<int>(pinnedCount), maxVisiblePinRows);
    const float rowH = ImGui::GetFrameHeightWithSpacing();
    const float stripH = rowH * static_cast<float>(visibleRows) + 4.0f;
    ImGui::BeginChild("##AiAssistantPinStrip", ImVec2(0.0f, stripH), true,
                      ImGuiWindowFlags_HorizontalScrollbar | ImGuiWindowFlags_AlwaysVerticalScrollbar);

    const bool faLoaded = SmatchetAreFaIconsLoaded();
    for (std::size_t i = 0; i < d.assistantHistory.size(); ++i) {
        AiMessage& m = d.assistantHistory[i];
        if (!m.Pinned) {
            continue;
        }
        ImGui::PushID(static_cast<int>(i));
        const std::string preview = smatchet::ai::AiPinPreview(m.Content);
        const char* roleIcon = faLoaded ? ICON_FA_THUMBTACK : "*";
        const char* role = (m.Role == "user") ? "You" : "Assistant";
        // Render full-width Selectable so click anywhere triggers the jump.
        // The trailing X close button is laid out OVER the Selectable's right
        // edge via SameLine — same pattern as ImGui's CloseButton on tabs.
        char rowLabel[256];
        std::snprintf(rowLabel, sizeof(rowLabel), "%s  %s: %s", roleIcon, role, preview.c_str()); // always fits
        const float closeBtnW =
            ImGui::CalcTextSize(faLoaded ? ICON_FA_XMARK : "X").x + ImGui::GetStyle().FramePadding.x * 2.0f;
        const float rowAvailW = ImGui::GetContentRegionAvail().x - closeBtnW - ImGui::GetStyle().ItemSpacing.x;
        // The text is drawn over the row, not used as its label: a label ends at the first "##", which is
        // how most replies' headings start.
        const ImVec2 textPos = ImGui::GetCursorScreenPos();
        if (ImGui::Selectable("##pin", false, 0, ImVec2(rowAvailW, 0.0f))) {
            d.assistantScrollToMessageIndex = static_cast<int>(i);
        }
        const ImVec2 rowMax = ImGui::GetItemRectMax();
        const ImVec4 clip(textPos.x, textPos.y, rowMax.x, rowMax.y);
        ImGui::GetWindowDrawList()->AddText(ImGui::GetFont(), ImGui::GetFontSize(), textPos,
                                            ImGui::GetColorU32(ImGuiCol_Text), rowLabel, nullptr, 0.0f, &clip);
        ImGui::SameLine();
        const char* closeLabel = faLoaded ? ICON_FA_XMARK : "X";
        if (ImGui::SmallButton(closeLabel)) {
            TogglePinAndPersist(d, i, /*newPinnedState=*/false);
            // If this pinned row was also the active scroll target, reset
            // the latch — there's nothing to scroll to once it's unpinned
            // (the message itself still exists in history, but the user's
            // intent was to jump TO it via the bookmark; bookmark gone).
            if (d.assistantScrollToMessageIndex == static_cast<int>(i)) {
                d.assistantScrollToMessageIndex = -1;
            }
        }
        ImGui::PopID();
    }
    ImGui::EndChild();
    ImGui::PopStyleColor();
}

// Per-frame shared state for the history scroll-child + its turn renderer.
// Captured once at the top of DrawHistoryArea so each turn helper reads
// snapshots rather than re-fetching theme / clock / selection context.
struct AiHistoryDrawCtx {
    UiDrawSession& d;
    const SmatchetThemeAiColors& palette;
    SelectableText::Context& selCtx;
    MarkdownPreviewRender::Options& renderOpts;
    std::vector<float>& messageYCache;
    bool faLoaded;
    std::int64_t nowMs;
    bool wholeText; ///< every turn is drawn, seen or not (SelectableText::NeedsWholeText)
};

// Always-reserved per-turn action row (Copy / Pin / right-aligned timestamp).
// Alpha-gated so the slot height is constant whether or not the row is visible.
// `bodyHovered` / `bodyFocused` feed the next-frame show-on-hover latch.
// Extracted verbatim from RenderHistoryTurn to keep both helpers under the
// branch cap.
void RenderTurnActionRow(AiHistoryDrawCtx& ctx, int messageIndex, AiMessage* msgPtr, float actionRowSlotH,
                         bool bodyHovered, bool bodyFocused) {
    UiDrawSession& d = ctx.d;
    const SmatchetThemeAiColors& aiPalette = ctx.palette;
    const bool faLoaded = ctx.faLoaded;
    const std::int64_t nowMs = ctx.nowMs;

    const bool wasActive = s_turnActiveLastFrame.count(static_cast<std::size_t>(messageIndex)) != 0u &&
                           s_turnActiveLastFrame[static_cast<std::size_t>(messageIndex)];
    const bool showRow = msgPtr->Pinned || wasActive;
    const ImVec2 actionRowStart = ImGui::GetCursorScreenPos();

    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, showRow ? 1.0f : 0.0f);

    // Copy button.
    const char* copyLabel = faLoaded ? ICON_FA_COPY : "Copy";
    char copyId[64];
    std::snprintf(copyId, sizeof(copyId), "%s##AiCopy%d", copyLabel, messageIndex);
    bool copyHovered = false;
    bool copyFocused = false;
    if (ImGui::SmallButton(copyId)) {
        if (showRow) {
            // Guard the click on alpha=0 — invisible buttons still
            // receive clicks in ImGui, but actions should only fire
            // when the row is visible. Cheap defence vs accidental
            // off-screen clipboard writes.
            ImGui::SetClipboardText(msgPtr->Content.c_str());
            d.assistantCopyToastUntilMs = nowMs + 1500;
            d.assistantCopyToastLabel = "Copied";
        }
    }
    copyHovered = ImGui::IsItemHovered();
    copyFocused = ImGui::IsItemFocused();

    ImGui::SameLine();

    // Pin / Unpin button.
    const char* pinIcon =
        msgPtr->Pinned ? (faLoaded ? ICON_FA_THUMBTACK_SLASH : "Unpin") : (faLoaded ? ICON_FA_THUMBTACK : "Pin");
    char pinId[64];
    std::snprintf(pinId, sizeof(pinId), "%s##AiPin%d", pinIcon, messageIndex);
    bool pinHovered = false;
    bool pinFocused = false;
    if (ImGui::SmallButton(pinId)) {
        if (showRow) {
            TogglePinAndPersist(d, static_cast<std::size_t>(messageIndex), !msgPtr->Pinned);
        }
    }
    pinHovered = ImGui::IsItemHovered();
    pinFocused = ImGui::IsItemFocused();

    // Right-aligned relative timestamp + absolute-time tooltip.
    // Canonical ImGui right-align: SameLine to anchor on the Pin button's
    // row, then SetCursorPosX to (current + remaining - textW - padding).
    // `GetCursorPosX() + GetContentRegionAvail().x` always equals the
    // window content's right-edge X regardless of how the cursor got
    // there (auto-advanced or via SameLine), so the math survives both
    // paths. The earlier `SameLine(0.0f, hugeSpacing)` approach
    // computed availW from the wrong baseline and clipped the timestamp
    // off-screen to the right.
    if (msgPtr->CreatedAtUnixMs > 0) {
        ImGui::SameLine();
        const std::string rel = smatchet::ai::FormatRelativeTime(nowMs, msgPtr->CreatedAtUnixMs);
        const float relW = ImGui::CalcTextSize(rel.c_str()).x;
        const float curX = ImGui::GetCursorPosX();
        const float availFromHere = ImGui::GetContentRegionAvail().x;
        const float targetX = curX + availFromHere - relW - ImGui::GetStyle().ItemSpacing.x;
        if (targetX > curX) {
            ImGui::SetCursorPosX(targetX);
        }
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(aiPalette.AiActionRowIcon[0], aiPalette.AiActionRowIcon[1],
                                                    aiPalette.AiActionRowIcon[2], aiPalette.AiActionRowIcon[3]));
        ImGui::TextUnformatted(rel.c_str());
        ImGui::PopStyleColor();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal) && showRow) {
            const std::string abs = smatchet::ai::FormatAbsoluteTime(msgPtr->CreatedAtUnixMs);
            ImGui::SetTooltip("%s", abs.c_str());
        }
    }

    ImGui::PopStyleVar();

    // Snap cursor to the bottom of the reserved slot so the next turn
    // starts at a predictable Y (the row's natural cursor advance may
    // be slightly less than actionRowSlotH because SmallButton is
    // shorter than a full frame).
    const float currentY = ImGui::GetCursorScreenPos().y;
    const float targetY = actionRowStart.y + actionRowSlotH;
    if (targetY > currentY) {
        ImGui::Dummy(ImVec2(0.0f, targetY - currentY));
    }

    s_turnActiveLastFrame[static_cast<std::size_t>(messageIndex)] =
        bodyHovered || bodyFocused || copyHovered || copyFocused || pinHovered || pinFocused;
}

// Render one chat turn into the history scroll-child. messageIndex is the
// position in assistantHistory (or -1 for the in-flight streaming tail, which
// has no persistence row). `body` is mutable on persistent rows so the
// pin-toggle can flip Pinned. Extracted verbatim from the former renderTurn
// lambda in DrawHistoryArea — behaviour is byte-identical.
// Off-screen culling for a finalised (cacheable) history turn with a known height. Computes the
// body hash into outBodyKey, then — when the turn is fully off-screen — emits a Dummy of the
// realised height and returns true (caller should early-return). Returns false otherwise, and always for `wholeText`:
// the selection counts the text runs drawn in a frame, so leaving some out would move it to other text (#3217).
bool TryCullHistoryTurn(const std::string& body, bool cacheable, bool wholeText, float actionRowSlotH,
                        std::uint64_t* hashSlot, std::uint64_t& outBodyKey) {
    outBodyKey = 0;
    if (!cacheable) {
        return false;
    }
    // `hashSlot` (nullable) is this turn's s_messageHashCache entry; 0 means unset. A hit skips
    // re-hashing the whole body — the dominant remaining per-frame cost for culled turns.
    if (hashSlot != nullptr && *hashSlot != 0u) {
        outBodyKey = *hashSlot;
    } else {
        outBodyKey = MarkdownPreviewRender::HashContent(body);
        if (hashSlot != nullptr) {
            *hashSlot = outBodyKey;
        }
    }
    if (wholeText) {
        return false;
    }
    const auto hit = s_messageHeightCache.find(outBodyKey);
    if (hit != s_messageHeightCache.end() && hit->second > 0.0f) {
        const float labelH = ImGui::GetTextLineHeightWithSpacing();
        // Include the always-reserved action-row slot so the culling
        // height matches the realised layout (otherwise a culled turn
        // skips by labelH+body while a rendered turn advances by
        // labelH+body+actionRow, drifting the scroll position).
        const float totalH = labelH + hit->second + actionRowSlotH;
        if (!ImGui::IsRectVisible(ImVec2(1.0f, totalH))) {
            ImGui::Dummy(ImVec2(0.0f, totalH));
            return true;
        }
    }
    return false;
}

// Pre-draw the user-message bubble background via ImDrawList before the text renders. Uses the
// message-height cache populated on the FIRST render. A fresh user message misses the cache on its
// first frame, so it has no bubble that frame — an acceptable single-frame delay since it just
// appeared.
void DrawUserBubbleBackground(const SmatchetThemeAiColors& aiPalette, std::uint64_t bodyKey,
                              const ImVec2& turnStartScreen) {
    const auto hit = s_messageHeightCache.find(bodyKey);
    if (hit != s_messageHeightCache.end() && hit->second > 0.0f) {
        const float labelH = ImGui::GetTextLineHeightWithSpacing();
        const float bubbleH = labelH + hit->second;
        const float bubbleW = ImGui::GetContentRegionAvail().x;
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const ImU32 bubbleColor =
            ImGui::ColorConvertFloat4ToU32(ImVec4(aiPalette.AiUserBubbleBg[0], aiPalette.AiUserBubbleBg[1],
                                                  aiPalette.AiUserBubbleBg[2], aiPalette.AiUserBubbleBg[3]));
        dl->AddRectFilled(turnStartScreen, ImVec2(turnStartScreen.x + bubbleW, turnStartScreen.y + bubbleH),
                          bubbleColor, ImGui::GetStyle().FrameRounding);
    }
}

void RenderHistoryTurn(AiHistoryDrawCtx& ctx, int messageIndex, const char* roleLabel, const ImVec4& roleColor,
                       AiMessage* msgPtr, const std::string& body, bool cacheable) {
    SMATCHET_UI_PERF_SCOPE("ai_chat.history.render_turn");
    const SmatchetThemeAiColors& aiPalette = ctx.palette;
    const ImVec2 turnStartScreen = ImGui::GetCursorScreenPos();
    const float turnStartCursorY = ImGui::GetCursorPosY(); // window-relative for Y-cache
    const bool isUser = msgPtr ? (msgPtr->Role == "user") : false;

    // Capture this turn's window-relative Y for the scroll-to-pinned latch.
    // Persistent messages only (streaming tail has no stable Y until finalised).
    if (messageIndex >= 0 && static_cast<std::size_t>(messageIndex) < ctx.messageYCache.size()) {
        ctx.messageYCache[messageIndex] = turnStartCursorY;
    }

    // Off-screen culling: only for cacheable (finalised) turns with a
    // known height. Streaming tail + unmeasured turns always render
    // fully so the height cache populates on first sight.
    std::uint64_t bodyKey = 0;
    const float actionRowSlotH = ImGui::GetFrameHeightWithSpacing() * 0.9f;
    std::uint64_t* hashSlot =
        (cacheable && messageIndex >= 0 && static_cast<std::size_t>(messageIndex) < s_messageHashCache.size())
            ? &s_messageHashCache[static_cast<std::size_t>(messageIndex)]
            : nullptr;
    if (TryCullHistoryTurn(body, cacheable, ctx.wholeText, actionRowSlotH, hashSlot, bodyKey)) {
        return;
    }

    // For user messages: pre-draw the bubble bg via ImDrawList before the text renders.
    if (cacheable && isUser) {
        DrawUserBubbleBackground(aiPalette, bodyKey, turnStartScreen);
    }

    ImGui::BeginGroup();
    const ImVec2 labelPos = ImGui::GetCursorScreenPos();
    const float labelLineH = ImGui::GetTextLineHeight();
    ImGui::PushStyleColor(ImGuiCol_Text, roleColor);
    ImGui::TextUnformatted(roleLabel);
    ImGui::PopStyleColor();
    ImFont* labelFont = ImGui::GetFont();
    const float labelWidth = ImGui::CalcTextSize(roleLabel).x;
    SelectableText::RegisterSegment(ctx.selCtx, roleLabel, roleLabel + std::strlen(roleLabel), labelPos, labelLineH,
                                    labelFont, labelWidth, nullptr);
    SelectableText::EndBlock(ctx.selCtx);
    // Each message has code blocks of its own. The reply that comes in has the number it keeps when it is complete.
    ImGui::PushID(messageIndex >= 0 ? messageIndex : static_cast<int>(ctx.d.assistantHistory.size()));
    if (cacheable) {
        const MarkdownPreviewRender::PreviewPlan& plan = GetOrBuildPlanForMessage(body, bodyKey, ctx.wholeText);
        MarkdownPreviewRender::RenderPlan(plan, ctx.renderOpts);
    } else {
        MarkdownPreviewRender::Render(body, ctx.renderOpts);
    }
    ImGui::PopID();
    SelectableText::EndBlock(ctx.selCtx);
    ImGui::EndGroup();

    // Capture the realised height for future culling. Only for cacheable
    // turns (streaming tail's height changes per frame).
    if (cacheable) {
        const ImVec2 turnEndScreen = ImGui::GetCursorScreenPos();
        const float labelH = ImGui::GetTextLineHeightWithSpacing();
        const float realisedHeight = (turnEndScreen.y - turnStartScreen.y) - labelH;
        if (realisedHeight > 0.0f) {
            s_messageHeightCache[bodyKey] = realisedHeight;
        }
    }

    // Body hover/focus capture for the action-row alpha gate. Read AFTER
    // EndGroup so the IsItem* queries test the combined turn-group rect.
    // `ImGuiHoveredFlags_ChildWindows` is NOT valid for `IsItemHovered`
    // (it's a `IsWindowHovered` flag) — ImGui asserts "Invalid flags for
    // IsItemHovered()!" if we pass it. The group itself is the rect we
    // want to test; no flag needed.
    const bool bodyHovered = ImGui::IsItemHovered();
    const bool bodyFocused = ImGui::IsItemFocused();

    // -------- Always-reserved action row --------
    // Layout-invariant on hover/focus: the slot's height is reserved
    // unconditionally, so the message below doesn't shift when the row
    // appears. Alpha-gate (instead of conditional render) keeps the
    // buttons in tab order so Pillar 4 keyboard nav works regardless of
    // whether the user is mousing or tabbing.
    if (msgPtr != nullptr && messageIndex >= 0) {
        RenderTurnActionRow(ctx, messageIndex, msgPtr, actionRowSlotH, bodyHovered, bodyFocused);
    }
}

// Consume the scroll-to-pinned-bookmark latch. Resizes + resets the per-message
// Y-cache on a history-size change, then jumps the scroll-child to the target
// message's last-known Y when available. True when it jumped on this frame.
bool ApplyScrollToPinnedLatch(UiDrawSession& d, std::vector<float>& messageYCache) {
    if (messageYCache.size() != d.assistantHistory.size()) {
        messageYCache.assign(d.assistantHistory.size(), -1.0f);
    }

    // Scroll-to-pinned latch — consumed once a frame at top of DrawHistoryArea.
    // The latch is set by either (a) a click on a pin-strip row, (b) the future
    // bookmark / command-palette jump from another path. If the Y-cache slot
    // is still sentinel `-1.0f` (message has never rendered — e.g. off-screen
    // above the cull window), leave the latch set; next frames populate the
    // cache as the message comes into view, and we re-attempt the scroll then.
    if (d.assistantScrollToMessageIndex >= 0) {
        const std::size_t targetIdx = static_cast<std::size_t>(d.assistantScrollToMessageIndex);
        if (targetIdx >= messageYCache.size()) {
            // Stale latch — index points past the current history (clear-chat
            // raced the click). Discard.
            d.assistantScrollToMessageIndex = -1;
        } else if (messageYCache[targetIdx] >= 0.0f) {
            ImGui::SetScrollY(messageYCache[targetIdx] - 4.0f);
            d.assistantScrollToMessageIndex = -1;
            // Releasing auto-scroll-to-tail pin since the user explicitly
            // navigated mid-history — pinning back to bottom on the next
            // frame would fight the bookmark jump.
            d.assistantAutoScrollAtTail = false;
            return true;
        }
    }
    return false;
}

// Keeps the history on its newest line while content grows, until the user scrolls up. Call at the end of
// the history child. Nothing is decided on a frame that jumped to a bookmark: the jump lands on the next
// one, so GetScrollY still reads the old position, usually the end, and following it would undo the jump.
void FollowHistoryTail(UiDrawSession& d, bool jumpedThisFrame) {
    static float s_expectedScrollY = 0.0f; // where the view is next frame if nobody moves it
    const float scrollY = ImGui::GetScrollY();
    const float scrollMax = ImGui::GetScrollMaxY();
    if (jumpedThisFrame || d.assistantScrollToMessageIndex >= 0) {
        s_expectedScrollY = scrollY;
        return;
    }
    const smatchet::ai::AiTailFollow follow = smatchet::ai::AiDecideTailFollow(
        d.assistantAutoScrollAtTail, scrollY, scrollMax, s_expectedScrollY, ImGui::GetTextLineHeightWithSpacing());
    d.assistantAutoScrollAtTail = follow.armed;
    if (follow.scrollToEnd) {
        ImGui::SetScrollY(scrollMax);
    }
    s_expectedScrollY = follow.scrollToEnd ? scrollMax : scrollY;
}

void DrawHistoryArea(AppController& app, UiDrawSession& d, float availY) {
    SMATCHET_UI_PERF_SCOPE("ai_chat.history.draw");
    (void)app;
    const float headerH = ImGui::GetTextLineHeightWithSpacing() * 1.4f;
    const float inputH = ImGui::GetFrameHeightWithSpacing() * kInputRowsTall +
                         ImGui::GetFrameHeightWithSpacing() * 1.2f; // input + buttons row
    const float errorStripH = d.assistantLastError.empty() ? 0.0f : ImGui::GetTextLineHeightWithSpacing() * 1.5f;
    // Pin strip is rendered ABOVE the history scroll-child when any msg is
    // pinned. Reserve its height from the body so the scroll-child shrinks
    // to fit. Re-compute the same height the strip uses internally to keep
    // the layouts in sync; this avoids a one-frame mismatch on the frame
    // a message is first pinned.
    const auto pinnedCount = std::count_if(d.assistantHistory.begin(), d.assistantHistory.end(),
                                           [](const AiMessage& m) { return m.Pinned; });
    const int maxVisiblePinRows = smatchet::limits::Get().AiPinnedRowsVisibleMax;
    const int pinVisibleRows = smatchet::ai::AiPinStripVisibleRows(static_cast<long>(pinnedCount), maxVisiblePinRows);
    const float pinStripH = smatchet::ai::AiPinStripReservedHeight(pinVisibleRows, ImGui::GetFrameHeightWithSpacing(),
                                                                   ImGui::GetStyle().ItemSpacing.y);
    const float bodyH = smatchet::ai::AiHistoryBodyHeight(availY, headerH, inputH, errorStripH, pinStripH);

    DrawPinStripIfAny(d);

    // Slice 5 + perf Opt 1: rich-rendered selectable AI chat with per-message
    // BuildPlan / RenderPlan caching. Finalised history messages have
    // immutable content — their parsed plan is computed once + cached. Only
    // the streaming tail re-parses every frame.
    // Honor BeginChild's contract: when the history scroll-child is fully
    // collapsed/clipped (e.g. a viewport side-bar shrinks the assistant panel below the
    // child's reserved height at small window sizes), BeginChild returns false
    // and sets SkipItems — every turn would otherwise render into a zero-height
    // clip rect, defeating the off-screen cull and paying per-turn hash + plan
    // cost for nothing. Skip the whole render body when not visible; the empty
    // child still needs its matching EndChild() below.
    const bool historyVisible = ImGui::BeginChild("##AiAssistantHistory", ImVec2(0.0f, bodyH), true);
    if (historyVisible) {
        // Phase 6 of ai-chat-claude-desktop-parity. Per-message Y-position cache
        // keyed by `messageIndex` (NOT content hash — review issue #3 fix). Used
        // by the scroll-to-pinned-bookmark latch to jump the scroll-child to the
        // message's last-known window-relative Y. Reset on history size change
        // (push_back grows; clear-chat / hydrate clears). Static is fine because
        // exactly one AI chat panel exists in the app at a time.
        static std::vector<float> s_messageYCache;
        const bool jumpedToPin = ApplyScrollToPinnedLatch(d, s_messageYCache);
        if (s_messageHashCache.size() != d.assistantHistory.size()) {
            s_messageHashCache.assign(d.assistantHistory.size(), 0u);
        }

        auto& selCtx = SelectableText::Begin("##AiAssistantHistorySel");

        MarkdownPreviewRender::Options renderOpts;
        renderOpts.mode = MarkdownPreviewRender::Mode::Full;
        renderOpts.clickableLinks = true;
        renderOpts.existingSelCtx = &selCtx;

        // s_messageHeightCache + s_turnActiveLastFrame are file-scope (above) so the clear-history
        // action can drop them; the off-screen-cull height cache (Opt #4) and the show-on-hover alpha
        // gate read them exactly as before. Invalidate the height cache when the layout basis changes
        // (font size or wrap width) — cached heights are pixel layouts that go stale otherwise, which
        // would mis-cull. Cheap epoch compare: steady-state frames clear nothing.
        static float s_lastLayoutFontSize = 0.0f;
        static float s_lastLayoutWrapWidth = 0.0f;
        if (AiLayoutBasisChanged(ImGui::GetFontSize(), ImGui::GetContentRegionAvail().x, s_lastLayoutFontSize,
                                 s_lastLayoutWrapWidth)) {
            s_messageHeightCache.clear();
        }

        const SmatchetThemeAiColors& aiPalette = SmatchetTheme::GetActiveAiColors();
        const bool wholeText = SelectableText::NeedsWholeText(selCtx);
        // What such frames keep over the plan caps goes a little later: each click needs it all again.
        static double s_keepPlansUntil = 0.0;
        if (wholeText) {
            s_keepPlansUntil = ImGui::GetTime() + 5.0;
        } else if (ImGui::GetTime() > s_keepPlansUntil) {
            EvictPlansFor(0, 0);
        }
        AiHistoryDrawCtx ctx{d,
                             aiPalette,
                             selCtx,
                             renderOpts,
                             s_messageYCache,
                             SmatchetAreFaIconsLoaded(),
                             smatchet::ai::NowUnixMs(),
                             wholeText};

        const ImVec4 userColor(aiPalette.AiUserRoleLabel[0], aiPalette.AiUserRoleLabel[1], aiPalette.AiUserRoleLabel[2],
                               aiPalette.AiUserRoleLabel[3]);
        const ImVec4 asstColor(aiPalette.AiAssistantRoleLabel[0], aiPalette.AiAssistantRoleLabel[1],
                               aiPalette.AiAssistantRoleLabel[2], aiPalette.AiAssistantRoleLabel[3]);
        for (std::size_t i = 0; i < d.assistantHistory.size(); ++i) {
            AiMessage& m = d.assistantHistory[i];
            const bool isUser = (m.Role == "user");
            RenderHistoryTurn(ctx, static_cast<int>(i), isUser ? "You:" : "Assistant:", isUser ? userColor : asstColor,
                              &m, m.Content, /*cacheable=*/true);
            ImGui::Spacing();
        }
        if (d.assistantInFlight && !d.assistantStreamBuf.empty()) {
            // Streaming tail mutates per frame — bypass cache. No messageIndex
            // (msgPtr nullptr) → no Y-cache write, no action row (the tail isn't
            // finalised and has no persistence row to pin).
            RenderHistoryTurn(ctx, -1, "Assistant (streaming...):", asstColor, nullptr, d.assistantStreamBuf,
                              /*cacheable=*/false);
        }

        SelectableText::End(selCtx);

        FollowHistoryTail(d, jumpedToPin);
    }
    ImGui::EndChild();
}

void DrawErrorStrip(UiDrawSession& d) {
    if (d.assistantLastError.empty()) {
        return;
    }
    ImGui::PushStyleColor(ImGuiCol_Text, SmatchetTheme::GetActiveSemanticColors().ErrorText);
    ImGui::TextWrapped("%s", d.assistantLastError.c_str());
    ImGui::PopStyleColor();
}

void DrawContextBlockCheckboxes(UiDrawSession& d) {
    // Five-checkbox row driving the `cfg.AssistantContextBlock*` toggles shipped in
    // Phase A'. Changes persist to disk immediately so the next launch reflects the
    // user's pick; per-block defaults are all `true`.
    bool dirty = false;
    auto draw = [&](const char* label, bool& flag) {
        if (ImGui::Checkbox(label, &flag)) {
            dirty = true;
        }
    };
    draw("Selection##AiCtxSel", d.cfg.AssistantContextBlockSelection);
    ImGui::SameLine();
    draw("Visible##AiCtxVis", d.cfg.AssistantContextBlockVisibleRows);
    ImGui::SameLine();
    draw("Ticket##AiCtxTicket", d.cfg.AssistantContextBlockActiveTicket);
    ImGui::SameLine();
    draw(SmatchetLocalization::Label("ai.context_block.view", "View", "AiCtxView"),
         d.cfg.AssistantContextBlockActiveView);
    ImGui::SameLine();
    draw("Audit##AiCtxAudit", d.cfg.AssistantContextBlockAuditTrail);
    if (dirty) {
        ScheduleConfigSaveDetached(d.cfg);
    }
}

std::vector<AiContextBlock> BuildSendContext(const UiDrawSession& d, const ViewDefinition* activeView) {
    AiContextBuilder::Inputs inputs;
    // AI auto-context targets the FOCUSED pane (ADR-0018 focused-pane semantics).
    smatchet::ai::AiUsePaneRows(inputs, d.focusedPane());
    inputs.ActiveView = activeView;
    inputs.EnableSelection = d.cfg.AssistantContextBlockSelection;
    inputs.EnableVisibleRows = d.cfg.AssistantContextBlockVisibleRows;
    inputs.EnableActiveTicket = d.cfg.AssistantContextBlockActiveTicket;
    inputs.EnableActiveView = d.cfg.AssistantContextBlockActiveView;
    inputs.EnableAuditTrail = d.cfg.AssistantContextBlockAuditTrail;
    // UX pillar 2: BackendAuditTrail::ReadRecentEvents performs synchronous
    // SQLite + filesystem reads that must not run on the UI thread. The
    // sentinel body is replaced on the worker thread inside
    // AiAssistantController::RunRequest before the request is dispatched.
    inputs.DeferAuditTrailFetch = true;
    return AiContextBuilder::BuildAll(inputs);
}

// Direction-aware seed of the process-static char buffer from the model-side
// `assistantInputBuf`, running before InputTextMultiline draws. Extracted from
// DrawInputAndButtons; behaviour byte-identical. See AiAssistantInputSeedDecision.h.
// ---- Clear conversation, with Undo (docs/plans/input-ux-w2-drafts-undo.md; INPUT_UX_AUDIT.md #90).
// The clear is immediate and local: the in-memory history moves into the toast's undo. The persisted
// rows are deleted only when the undo window ends (the commit), so Undo only has to put the vectors back.
// A message sent while the clear is still undoable settles it first (SettleChatClearUndo), so the delete
// can never reach rows stored after it.
std::uint64_t s_chatClearUndoId = 0;

void SettleChatClearUndo() {
    if (s_chatClearUndoId == 0) {
        return;
    }
    const std::uint64_t id = s_chatClearUndoId;
    s_chatClearUndoId = 0;
    SmatchetToastManager::Instance().CommitUndo(id);
}

// Deletes every stored row. The worker no-ops if chat_persist isn't running. Not when the store may hold messages this
// session never showed: after a failed read, or while the cache file opens (the delete could reach the file once it is
// open).
void EnqueueClearStoredChat(const AppController& app, const UiDrawSession& d) {
    if (d.assistantHistoryLoadFailed || app.IsLocalCacheOpening()) {
        LOG_WARN("AiAssistantUi: the stored conversation was kept, it was not read before the clear");
        return;
    }
    smatchet::ai::chat_persist::Op clearOp;
    clearOp.kind = smatchet::ai::chat_persist::OpKind::ClearAll;
    smatchet::ai::chat_persist::Enqueue(std::move(clearOp));
}

const char* UnreadChatKeptText() {
    return SmatchetLocalization::T("assistant.chat_unread_kept",
                                   "Saved messages are kept, because they could not all be read.");
}

// What a clear shows besides the turns: the partial reply, the last error and the render caches.
void ResetChatPanelState(UiDrawSession& d) {
    d.assistantScrollToMessageIndex = -1;
    d.assistantStreamBuf.clear();
    d.assistantLastError.clear();
    // Drop the per-conversation render caches (plan / height / hover) so their now-orphaned entries
    // don't linger for the rest of the session (Phase 4).
    ClearAiRenderCaches();
}

// Only called while AiComposerClearRefusal is null, so no reply is coming in and the saved turns are in memory: a reply
// that lands inside the undo window would be stored after the turns held here, and the delayed delete would take it
// too. Every other writer of the history is a send, and SendAiTurn settles the clear first.
void ClearConversationWithUndo(const AppController& app, UiDrawSession& d) {
    SettleChatClearUndo(); // an earlier clear is final before this one starts
    if (d.assistantHistory.empty()) {
        // Nothing in memory to hold (and so nothing to undo): clear the panel and what is stored, now.
        ResetChatPanelState(d);
        EnqueueClearStoredChat(app, d);
        if (d.assistantHistoryLoadFailed) {
            SmatchetToastManager::Instance().Push(
                SmatchetLocalization::T("assistant.chat_cleared", "Conversation cleared"), UnreadChatKeptText(),
                ToastType::Warning);
        }
        return;
    }
    struct HeldChat {
        std::vector<AiMessage> History;
        std::vector<std::int64_t> RowIds;
    };
    const std::shared_ptr<HeldChat> held = std::make_shared<HeldChat>();
    held->History = std::move(d.assistantHistory);
    held->RowIds = std::move(d.assistantHistoryRowIds);
    d.assistantHistory.clear();
    d.assistantHistoryRowIds.clear();
    ResetChatPanelState(d);
    UiDrawSession* const dp = &d;
    const AppController* const appPtr = &app;
    const unsigned opened = app.LocalCacheOpenGeneration();
    std::string body = SmatchetLocalization::T("assistant.chat_cleared_body", "Undo brings it back.");
    if (d.assistantHistoryLoadFailed) {
        body += std::string(" ") + UnreadChatKeptText();
    }
    s_chatClearUndoId = SmatchetToastManager::Instance().PushUndoable(
        SmatchetLocalization::T("assistant.chat_cleared", "Conversation cleared"), body, 8000,
        [dp, held]() {
            s_chatClearUndoId = 0;
            if (!dp->assistantHistory.empty()) {
                // Not reachable while the invariant above holds. If it ever is, the stored turns are
                // still on disk: say so rather than leave a silent half-restore.
                LOG_WARN("AiAssistantUi: the cleared conversation was not restored, new turns were added meanwhile");
                SmatchetToastManager::Instance().Push(
                    SmatchetLocalization::T("assistant.chat_restore_refused", "Conversation not restored"),
                    SmatchetLocalization::T("assistant.chat_restore_refused_body",
                                            "New messages were added after it was cleared."),
                    ToastType::Warning);
                return;
            }
            dp->assistantHistory = std::move(held->History);
            dp->assistantHistoryRowIds = std::move(held->RowIds);
            dp->assistantScrollToMessageIndex = static_cast<int>(dp->assistantHistory.size()) - 1;
        },
        [dp, appPtr, opened]() {
            s_chatClearUndoId = 0;
            if (appPtr->LocalCacheOpenGeneration() != opened) {
                // Another store opened meanwhile (Retry opening in Preferences after a session-only start): what it
                // holds is not what was cleared.
                LOG_INFO("AiAssistantUi: the stored conversation was kept, its file was opened after the clear");
                return;
            }
            EnqueueClearStoredChat(*appPtr, *dp);
        });
}

/// Once per run, when the draft store has finished reading its file: an unsent prompt kept by an earlier
/// run goes into the (still empty) model-side buffer, from where the seed below copies it into the box.
void RestoreAssistantDraftOnce(UiDrawSession& d) {
    static bool s_restoreDone = false;
    if (s_restoreDone || !smatchet::drafts::IsLoaded()) {
        return;
    }
    s_restoreDone = true;
    if (!d.assistantInputBuf.empty() || s_inputCharBuf[0] != '\0') {
        return; // text arrived another way (Lua, dictation) before the draft: that is newer
    }
    smatchet::drafts::DraftEntry draft;
    if (smatchet::drafts::Get(smatchet::ai::kAssistantDraftSurface, std::string(), draft) && !draft.Text.empty()) {
        smatchet::ai::AiComposerRestoreDraft(d, draft.Text);
    }
}

void SeedInputBufferFromModel(UiDrawSession& d) {
    RestoreAssistantDraftOnce(d);
    // Char buffer for InputTextMultiline lives at namespace scope so the
    // panel-open / panel-close path can drive dictation register / unregister
    // without exposing a getter. Mirroring through a std::string per-frame
    // keeps the rest of the codepaths (Send-button snapshot, Lua glue) free
    // of ImGui-specific resizable callbacks. Pre-seeded from
    // d.assistantInputBuf the first time the panel renders so Lua-supplied
    // text (Phase E) survives a panel reopen.
    // Re-seed when (a) first frame, or (b) the model-side `assistantInputBuf`
    // diverged from the char buffer (e.g. Lua glue poked it between frames,
    // or the panel was closed + reopened and external code edited the field).
    // Without this check, the char buffer kept the previous session's text
    // and Lua-supplied input on Phase E was silently lost.
    const std::size_t bufLen = std::strlen(s_inputCharBuf.data());
    const bool bytesDiffer = (d.assistantInputBuf.size() != bufLen) ||
                             (std::memcmp(s_inputCharBuf.data(), d.assistantInputBuf.data(), bufLen) != 0);
    // Direction-aware re-seed (see AiAssistantInputSeedDecision.h). The
    // decision is factored into a pure helper so the unit test can pin every
    // branch — the regression that motivated it was the Whisper dictation
    // router splicing text directly into `s_inputCharBuf` between frames
    // followed by the next frame unconditionally re-seeding from the still-
    // stale model, silently clobbering the splice.
    const bool willSeed = smatchet::ai::ShouldSeedAssistantInputFromModel(s_inputCharBufSeeded, bufLen,
                                                                          d.assistantInputBuf.size(), bytesDiffer);
    if (willSeed) {
        s_inputCharBufSeeded = true;
        const size_t copy = smatchet::ai::AiWholeCharBytes(d.assistantInputBuf, s_inputCharBuf.size() - 1);
        std::memcpy(s_inputCharBuf.data(), d.assistantInputBuf.data(), copy);
        s_inputCharBuf[copy] = '\0';
    }
}

// Measure the context the next turn would send, mapping each block's real body
// size into the pure consent inputs (security.md 2026-05-17 P2). Builds the same
// snapshot as BuildSendContext (audit-trail fetch deferred), so the modal shows
// the genuine byte counts that will leave the machine — not an estimate. The
// audit-trail body is the deferred sentinel here; its row is flagged deferred by
// BuildOutboundConsentRows and excluded from the displayed total.
smatchet::ai::OutboundConsentInputs MeasureOutboundConsentInputs(const UiDrawSession& d,
                                                                 const ViewDefinition* activeView) {
    smatchet::ai::OutboundConsentInputs in;
    in.EnableSelection = d.cfg.AssistantContextBlockSelection;
    in.EnableVisibleRows = d.cfg.AssistantContextBlockVisibleRows;
    in.EnableActiveTicket = d.cfg.AssistantContextBlockActiveTicket;
    in.EnableActiveView = d.cfg.AssistantContextBlockActiveView;
    in.EnableAuditTrail = d.cfg.AssistantContextBlockAuditTrail;
    const std::vector<AiContextBlock> blocks = BuildSendContext(d, activeView);
    for (std::vector<AiContextBlock>::const_iterator it = blocks.begin(); it != blocks.end(); ++it) {
        const std::size_t n = it->Body.size();
        if (it->Name == "selected_tickets") {
            in.SelectionBytes = n;
        } else if (it->Name == "visible_rows") {
            in.VisibleRowsBytes = n;
        } else if (it->Name == "active_ticket") {
            in.ActiveTicketBytes = n;
        } else if (it->Name == "active_view") {
            in.ActiveViewBytes = n;
        }
        // "audit_trail" body is the deferred sentinel — size unknown until the
        // worker fetches it at send time; shown as "fetched at send" in the modal.
    }
    return in;
}

// Send `text` as a chat turn — snapshot the context, call Submit, and on a
// successful ack append the user message to history + arm autoscroll. Returns
// whether the turn was taken. The message box is the caller's: the text can come
// from it or from the message that waited for the last reply.
bool SendAiTurn(UiDrawSession& d, const ViewDefinition* activeView, AiAssistantController* ctrl,
                const std::string& text) {
    // NOTE — the previous implementation flipped `assistantInFlight = true`
    // here unconditionally, BEFORE calling `ctrl->Submit(...)`. When Submit
    // short-circuited (no live client / queue shuttingDown), the flag
    // stayed true and the Send button stuck disabled for the rest of the
    // session — even after the user fixed their LLM setup in Preferences.
    // The fix: Submit now returns bool; we mutate UI state only after a
    // successful ack. On failure we surface a recoverable error strip and
    // leave the input buffer intact so the user can retry.
    if (ctrl == nullptr) {
        // Belt-and-braces — the sendDisabled predicate already gates this,
        // but a future caller might skip the gate. Keep the early-out so the
        // function is safe in isolation.
        d.assistantLastError = "AI assistant unavailable — try again after restarting Smatchet.";
        return false;
    }
    const uint64_t turnGen = ++d.assistantTurnGen;
    std::vector<AiContextBlock> context = BuildSendContext(d, activeView);
    // Phase C: build the 5-block auto-context snapshot on the UI thread (where
    // all the source state lives) and pass it through Submit. The controller
    // then concatenates these + the agents.md prefix on the worker before
    // calling IAiClient::SendStreaming. Disabled blocks contribute empty bodies
    // — the controller skips empty-body entries when emitting tag wrappers.
    const bool accepted =
        ctrl->Submit(turnGen, text, std::move(context), d.assistantPerTurnModel, d.assistantPerTurnEffort, true);
    if (!accepted) {
        // Submit rejected the turn (no live client or controller shutting
        // down). Roll back the turn-gen bump so a subsequent successful
        // Submit lands on a monotonically-fresh value, and surface a
        // user-facing recovery hint via assistantLastError. The caller
        // keeps the text so the user can retry after fixing their
        // provider configuration in Preferences.
        --d.assistantTurnGen;
        d.assistantLastError =
            "No active AI provider — open Preferences and pick a configured provider, then press Send again.";
        return false;
    }
    d.assistantInFlight = true;
    d.assistantStreamBuf.clear();
    AiMessage userMsg;
    userMsg.Role = "user";
    userMsg.Content = text;
    userMsg.CreatedAtUnixMs = smatchet::ai::NowUnixMs();
    userMsg.SentTo = ctrl->Destination();
    // Phase 3 of ai-chat-claude-desktop-parity. Take an Append snapshot BEFORE
    // moving the message into the history vector — the worker copy survives
    // independently of the UI state. Grow `assistantHistoryRowIds` in lock-step
    // with `assistantHistory`; the worker's on-append callback backfills the
    // sentinel `-1` slot with the SQLite row id when the INSERT completes.
    SettleChatClearUndo(); // a conversation cleared a moment ago is final before this message is stored
    AiMessage persistCopy = userMsg;
    const std::size_t newIdx = d.assistantHistory.size();
    d.assistantHistory.push_back(std::move(userMsg));
    d.assistantHistoryRowIds.push_back(-1);
    if (d.assistantHistoryHydrated) {
        // Coalescing Trim — successive Appends collapse into a single Trim in the worker queue, so
        // the cost is one O(N) erase on the worker side, not a SQLite DELETE per send.
        smatchet::ai::chat_persist::EnqueueAppendAndTrim(std::move(persistCopy), newIdx, d.cfg.AssistantHistoryMaxRows);
    }
    d.assistantAutoScrollAtTail = true;
    return true;
}

// Send what is in the message box. The box is emptied only once the turn is taken.
void DispatchAiSend(UiDrawSession& d, const ViewDefinition* activeView, AiAssistantController* ctrl) {
    // First-send outbound-context consent gate (security.md 2026-05-17 P2). On a
    // fresh profile, before any provider POST, disclose exactly which workspace
    // blocks (and how many bytes) are about to leave the machine. Measure the
    // real context now, stash it for the modal, raise the modal, and return
    // WITHOUT dispatching — the input buffer is left intact. The modal's accept
    // button records consent (persisted) and re-enters DispatchAiSend, where the
    // gate now passes and the turn sends with the user's text still in place.
    if (ctrl != nullptr && smatchet::ai::ShouldRequireOutboundConsent(d.cfg.AssistantOutboundConsentShown)) {
        d.assistantConsentRows = smatchet::ai::BuildOutboundConsentRows(MeasureOutboundConsentInputs(d, activeView));
        ImGui::OpenPopup(kOutboundConsentPopupId);
        return;
    }
    if (SendAiTurn(d, activeView, ctrl, d.assistantInputBuf)) {
        smatchet::ai::AiComposerSetText(d, std::string());
    }
}

// The message that waits for the reply. Runs every frame the panel is open, its tab shown or not.
void AdvanceQueuedMessage(AppController& app, UiDrawSession& d, const ViewDefinition* activeView) {
    if (!smatchet::ai::AiComposerHasQueued()) {
        return;
    }
    AiAssistantController* ctrl = app.HasAiAssistantController() ? &app.GetAiAssistantController() : nullptr;
    const bool canSend = ctrl != nullptr && d.assistantHistoryHydrated &&
                         !smatchet::ai::ShouldRequireOutboundConsent(d.cfg.AssistantOutboundConsentShown);
    smatchet::ai::AiComposerAdvanceQueue(d, canSend, app.IsWindowFocused(), [&](const std::string& text) {
        return SendAiTurn(d, activeView, ctrl, text);
    });
}

// Stop the reply. The user is taking over, so nothing is sent on its own: a waiting message goes back into the box, and
// dictated text stays there.
void StopReply(UiDrawSession& d, AiAssistantController* ctrl) {
    if (ctrl != nullptr) {
        ctrl->Cancel();
    }
    s_pendingAutoSend.store(false, std::memory_order_release);
    smatchet::ai::AiComposerStopAutoSend();
    smatchet::ai::AiComposerGiveBackQueued(d);
}

// First-send outbound-context consent modal (security.md 2026-05-17 P2). Opened
// by DispatchAiSend's gate on the first turn of a fresh profile; the per-block
// rows were measured at open time and stashed in `d.assistantConsentRows`. The
// popup is OpenPopup-modal so it can't race the Send/input row behind it. On
// accept it records consent (persisted) and re-enters DispatchAiSend so the same
// turn dispatches; on cancel it leaves consent unset (modal re-shows next
// attempt) with the typed text intact.
void DrawOutboundConsentModal(UiDrawSession& d, const ViewDefinition* activeView, AiAssistantController* ctrl) {
    // Keys: smatchet::ui::ConfirmFooter. A consent prompt, so Cancel takes the keyboard on open and Enter
    // cancels (the typed message stays); sending needs a deliberate click or Tab to the button.
    static smatchet::ui::DialogScopeState s_consentDialog;
    if (!smatchet::ui::BeginDialog(s_consentDialog, kOutboundConsentPopupId, nullptr,
                                   ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings)) {
        return;
    }
    ImGui::TextUnformatted("Smatchet is about to send context from your workspace to the configured AI provider.");
    ImGui::TextDisabled("This happens on every message. Toggle individual blocks with the context checkboxes.");
    ImGui::Spacing();
    ImGui::Separator();
    for (std::vector<smatchet::ai::OutboundConsentBlockRow>::const_iterator it = d.assistantConsentRows.begin();
         it != d.assistantConsentRows.end(); ++it) {
        if (!it->Enabled) {
            ImGui::TextDisabled("  [ ] %s  (off)", it->Name.c_str());
        } else if (it->DeferredFetch) {
            ImGui::Text("  [x] %s  (fetched at send)", it->Name.c_str());
        } else {
            ImGui::Text("  [x] %s  (~%zu bytes)", it->Name.c_str(), it->ApproxBytes);
        }
    }
    ImGui::Separator();
    const std::size_t total = smatchet::ai::SumOutboundConsentBytes(d.assistantConsentRows);
    ImGui::Text("Approx %zu bytes of context this turn", total);
    ImGui::SameLine();
    ImGui::TextDisabled("(audit-trail excluded; fetched on send if enabled)");
    if (ImGui::TreeNode("What gets sent")) {
        ImGui::TextWrapped("selected_tickets, visible_rows, active_ticket and active_view are pulled from the focused "
                           "grid pane — issue ids, summaries, statuses and field values already visible on screen. "
                           "audit_trail (off by default) additionally includes assignee emails and freeform comments. "
                           "Your global/project agents.md is prepended as the system prompt, and your typed message is "
                           "sent verbatim, with the earlier questions and replies of this conversation that went to "
                           "the same provider and model since Smatchet started. Nothing else leaves this machine.");
        ImGui::TreePop();
    }
    ImGui::Spacing();
    smatchet::ui::ConfirmFooterSpec spec = smatchet::ui::ConsentFooter("Send and don't ask again");
    spec.ButtonSize = ImVec2(220, 0);
    if (smatchet::ui::ConfirmFooter(s_consentDialog, spec) == smatchet::dialogkeys::ConfirmPick::Primary) {
        d.cfg.AssistantOutboundConsentShown = true;
        ScheduleConfigSaveDetached(d.cfg);
        ImGui::CloseCurrentPopup();
        DispatchAiSend(d, activeView, ctrl);
    }
    smatchet::ui::EndDialog(s_consentDialog);
}

// Notes which window to hand the keyboard back to. Call when the user asks for the panel.
void RecordFocusReturnWindow() {
    const ImGuiWindow* nav = ImGui::GetCurrentContext()->NavWindow;
    const ImGuiWindow* root = nav != nullptr ? nav->RootWindow : nullptr;
    if (root == nullptr) {
        s_focusReturnWindowId = 0;
        return;
    }
    const ImGuiWindow* panel = ImGui::FindWindowByName("Smatchet Assistant");
    if (panel != nullptr && root == panel->RootWindow) {
        return; // asked for again from inside the panel: the earlier window still stands
    }
    // A menu or popup the request came from is closing right now; never hand back to one.
    const bool usable = (root->Flags & (ImGuiWindowFlags_Popup | ImGuiWindowFlags_ChildMenu)) == 0;
    s_focusReturnWindowId = usable ? root->ID : 0;
}

// True once per request: on the frame the caret should go into the message box. A request made
// while a window is being dragged waits, because ImGui ignores a focus request during a drag; the
// age bound drops it when the drag outlasts it.
bool TakeAssistantCaretRequest() {
    if (s_caretRequestFrame < 0) {
        return false;
    }
    if (!smatchet::ai::AiCaretRequestFresh(s_caretRequestFrame, ImGui::GetFrameCount(), kCaretRequestMaxAgeFrames)) {
        s_caretRequestFrame = -1;
        return false;
    }
    const ImGuiContext& g = *ImGui::GetCurrentContext();
    if (g.MovingWindow != nullptr || ImGui::IsDragDropActive()) {
        return false;
    }
    s_caretRequestFrame = -1;
    return true;
}

// Esc for the input row. Call before the message box is drawn: an Esc the panel takes must not
// also reach the box, whose own Esc puts back the text from before the caret entered and so drops
// what was typed.
// - Only while the panel itself has the keyboard, this frame and the one before. A popup above the
//   panel keeps its Esc, and the Esc that closes such a popup does nothing here.
// - A dictated message is about to be sent, or the command list is open: that is what Esc ends.
// - A reply is coming in: stop it. The caret and the typed text stay.
// - Idle with the caret in the box: leave the box. LeaveAssistantInput does that after the box has
//   drawn, so text that dictation put in on this frame is kept too.
smatchet::ai::AiEscAction ReadAssistantEsc(UiDrawSession& d, AiAssistantController* ctrl) {
    const int frame = ImGui::GetFrameCount();
    if (s_caretRequestFrame < 0 && !ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows)) {
        s_focusReturnWindowId = 0; // the user went elsewhere themselves: nothing to hand back to
    }
    const bool ownsNow =
        ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows | ImGuiFocusedFlags_NoPopupHierarchy);
    const bool ownedLastFrame = s_panelOwnedKeyboardFrame == frame - 1;
    if (ownsNow) {
        s_panelOwnedKeyboardFrame = frame;
    }
    const bool caretInInput = s_inputItemId != 0 && ImGui::GetActiveID() == s_inputItemId;
    const bool taken = smatchet::ai::AiComposerTakeEsc();
    const smatchet::ai::AiEscAction esc =
        smatchet::ai::DecideAssistantEsc(!taken && ImGui::IsKeyPressed(ImGuiKey_Escape, false),
                                         ownsNow && ownedLastFrame, d.assistantInFlight, ctrl != nullptr, caretInInput);
    if ((taken || esc != smatchet::ai::AiEscAction::None) && caretInInput) {
        // The message box does not see this Esc, so it neither puts old text back nor drops the caret.
        ImGui::SetKeyOwner(ImGuiKey_Escape, ImGuiKeyOwner_Any, ImGuiInputFlags_LockThisFrame);
    }
    if (esc == smatchet::ai::AiEscAction::StopReply) {
        StopReply(d, ctrl);
        ++s_escStopCount;
    }
    return esc;
}

// Takes the caret out of the message box, keeping its text, and hands the keyboard back to the
// window the user asked for the panel from, when that window is still there.
void LeaveAssistantInput() {
    ImGuiWindow* back = s_focusReturnWindowId != 0 ? ImGui::FindWindowByID(s_focusReturnWindowId) : nullptr;
    const ImGuiWindow* self = ImGui::GetCurrentWindow()->RootWindow;
    s_focusReturnWindowId = 0;
    ImGui::ClearActiveID();
    if (back != nullptr && back != self && back->WasActive) {
        ImGui::FocusWindow(back);
    }
}

// Send what is in the box, or have it wait for the reply that is coming in. `onItsOwn`: the auto-send does it.
void SubmitBox(UiDrawSession& d, const ViewDefinition* activeView, AiAssistantController* ctrl,
               smatchet::ai::AiSubmitAction action, bool onItsOwn = false) {
    if (action == smatchet::ai::AiSubmitAction::Send) {
        DispatchAiSend(d, activeView, ctrl);
    } else if (action == smatchet::ai::AiSubmitAction::Queue) {
        smatchet::ai::AiComposerQueueBox(d, onItsOwn);
    } else if (action == smatchet::ai::AiSubmitAction::QueueFull) {
        smatchet::ai::AiComposerNoteQueueFull();
    }
}

// The Send button (Queue while a reply is coming in), Cancel for the reply, and the key hint.
void DrawSendAndCancel(UiDrawSession& d, const ViewDefinition* activeView, AiAssistantController* ctrl,
                       smatchet::ai::AiSubmitAction action) {
    const bool disabled =
        action == smatchet::ai::AiSubmitAction::Ignore || action == smatchet::ai::AiSubmitAction::QueueFull;
    ImGui::BeginDisabled(disabled);
    const bool pressed = d.assistantInFlight
                             ? ImGui::Button(SmatchetLocalization::Label("ai.queue.button", "Queue", "AiQueueSend"))
                             : ImGui::Button("Send");
    ImGui::EndDisabled();
    if (d.assistantInFlight) {
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip | ImGuiHoveredFlags_AllowWhenDisabled)) {
            ImGui::SetTooltip("%s",
                              SmatchetLocalization::T("ai.queue.button_tip", "Send it when the reply ends (Enter)"));
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel")) {
            StopReply(d, ctrl);
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip)) {
            ImGui::SetTooltip("%s", SmatchetLocalization::T("ai.cancel.tooltip", "Stop the reply (Esc)"));
        }
    }
    if (pressed && !smatchet::ai::AiComposerRunSlashCommand(d, true)) {
        SubmitBox(d, activeView, ctrl, action);
    }

    // Compact help so the keybinding is discoverable on first view.
    ImGui::SameLine();
    ImGui::TextDisabled("Enter sends, Ctrl+Enter = newline");
}

// Returns true when the user submitted (Enter pressed without Ctrl). Sends are dispatched here so
// the keyboard path matches the Send button click; the input buffer is cleared + focus restored.
bool DrawInputAndButtons(AppController& app, UiDrawSession& d, const ViewDefinition* activeView) {
    SeedInputBufferFromModel(d);

    const float inputH = ImGui::GetTextLineHeight() * kInputRowsTall;

    AiAssistantController* ctrl = app.HasAiAssistantController() ? &app.GetAiAssistantController() : nullptr;
    const smatchet::ai::AiEscAction esc = ReadAssistantEsc(d, ctrl);
    AdvanceQueuedMessage(app, d, activeView);
    smatchet::ai::AiComposerDrawRows(d);

    // Pillar 4 (aspirational keyboard-nav): Enter sends, Ctrl+Enter inserts newline.
    // ImGuiInputTextFlags_CtrlEnterForNewLine inverts the default multiline Enter
    // semantics so a bare Enter submits and Ctrl+Enter inserts a line break — see
    // imgui.h flag docs. EnterReturnsTrue makes the call return true on submit.
    // CallbackCharFilter only counts the text going in, so that what ImGui cuts from an over-long paste is
    // reported below instead of being lost silently.
    const ImGuiInputTextFlags inputFlags = ImGuiInputTextFlags_EnterReturnsTrue |
                                           ImGuiInputTextFlags_CtrlEnterForNewLine |
                                           ImGuiInputTextFlags_CallbackCharFilter;
    if (TakeAssistantCaretRequest()) {
        ImGui::SetKeyboardFocusHere(); // the next item: the message box
    }
    const int bytesBefore = static_cast<int>(std::strlen(s_inputCharBuf.data()));
    const int bytesSelected = SelectedInputBytes();
    const bool pasted = PasteKeyPressed(ImGuiInputFlags_None);
    const bool pasteRepeats = PasteKeyPressed(ImGuiInputFlags_Repeat);
    s_inputAcceptedBytes = 0;
    const bool enterSubmitted = smatchet::ai::AiComposerInput(d, inputH, inputFlags, &CountAcceptedInputBytes);
    s_inputItemId = ImGui::GetItemID();
    if (esc == smatchet::ai::AiEscAction::LeaveInput) {
        LeaveAssistantInput();
    }
    // Mirror char-buf back into the string field every frame so the Send-button click
    // below + the Lua glue see the latest value with no separate poke. Only assign when the
    // buffer actually differs — the panel redraws every frame, so an unconditional assign()
    // copies (and can reallocate) the std::string each frame even when nothing was typed. The
    // std::string vs const char* compare is allocation-free and skips the write in the steady
    // state.
    if (d.assistantInputBuf != s_inputCharBuf.data()) {
        d.assistantInputBuf.assign(s_inputCharBuf.data());
        // Kept as it is typed (an empty box erases it): a restart or a crash does not lose a long prompt.
        smatchet::ai::AiComposerStoreDraft(d);
    }

    AnnounceDroppedInput(bytesBefore, bytesSelected, pasted, pasteRepeats);

    // Defense-in-depth recovery: if a prior turn left `assistantInFlight = true`
    // but the controller has since gone away (mid-shutdown, controller torn
    // down by a panel toggle, or the historical pre-fix bug where Submit
    // dropped a call without clearing the flag), force-clear here so the
    // user gets the Send button back on the next frame. The companion fix
    // in `DispatchAiSend` only flips the flag on a successful Submit ack —
    // this branch handles legacy stuck state + future-proofs against any
    // unrelated path that leaves the flag dangling.
    if (d.assistantInFlight && ctrl == nullptr) {
        LOG_WARN("AiAssistantUi: clearing stuck assistantInFlight (controller is gone).");
        d.assistantInFlight = false;
    }

    // Asked anew each time: a send or a command earlier in this frame empties the box.
    const auto submitAction = [&]() {
        const bool sendDisabled = smatchet::ai::DecideSendDisabled(false, d.assistantInputBuf.empty(), ctrl != nullptr,
                                                                   !d.assistantHistoryHydrated);
        return smatchet::ai::DecideAiSubmit(d.assistantInFlight, sendDisabled, smatchet::ai::AiComposerHasQueued());
    };

    bool submittedByKey = false;
    if (smatchet::ai::AiComposerRunSlashCommand(d, enterSubmitted)) {
        // Enter or a click took the caret out of the box.
        if (ImGui::GetActiveID() != s_inputItemId) {
            ImGui::SetKeyboardFocusHere(-1);
        }
    } else if (enterSubmitted && submitAction() != smatchet::ai::AiSubmitAction::Ignore) {
        SubmitBox(d, activeView, ctrl, submitAction());
        // Re-focus the same multiline input so the user can keep typing without
        // clicking back in. -1 targets the previously-submitted item.
        ImGui::SetKeyboardFocusHere(-1);
        submittedByKey = true;
    }

    // Phase F — auto-send-on-punctuation hand-off. `s_pendingAutoSend` is set
    // by the dictation router callback (registered in
    // SmatchetDrawAiAssistantPanel) after a Whisper transcription lands on the
    // AI Assistant input AND ends with sentence-final punctuation. It is read
    // here, AFTER the InputText call this frame, so the buffer mirror in
    // `d.assistantInputBuf` is fresh. The message is sent after a short wait
    // that Esc or an edit ends (AiComposerStartAutoSend).
    if (s_pendingAutoSend.exchange(false, std::memory_order_acq_rel)) {
        smatchet::ai::AiComposerStartAutoSend(d);
    }
    if (smatchet::ai::AiComposerAutoSendDue(d, app.IsWindowFocused())) {
        SubmitBox(d, activeView, ctrl, submitAction(), /*onItsOwn=*/true);
    }

    DrawSendAndCancel(d, activeView, ctrl, submitAction());

    // Render the first-send consent modal here so it shares this window's id
    // stack with the OpenPopup raised inside DispatchAiSend's gate. No-op until
    // the gate opens it.
    DrawOutboundConsentModal(d, activeView, ctrl);

    return submittedByKey;
}

// Header row 1: provider label + swap-side toggle + clear-chat button (with its
// confirm modal). Extracted verbatim from SmatchetDrawAiAssistantPanel.
void DrawAssistantHeaderRow(AppController& app, UiDrawSession& d) {
    // Header strip: provider + swap-side toggle.
    {
        if (app.HasAiAssistantController()) {
            // The one chosen in Preferences, which is the one the next message goes to. Without the examples in
            // brackets some names carry: the buttons after it must stay in view in a narrow side bar.
            const char* const name = AiClientFactory::DisplayName(AiProviderFromKind(d.cfg.AiProviderKind));
            const char* const examples = std::strstr(name, " (");
            const std::size_t shown =
                examples != nullptr ? static_cast<std::size_t>(examples - name) : std::strlen(name);
            ImGui::TextDisabled("(%.*s)", static_cast<int>(shown), name);
            ImGui::SetItemTooltip("%s", name);
        } else {
            ImGui::TextDisabled("(no provider)");
        }
    }
    ImGui::SameLine();
    {
        // The swap button label inverts to telegraph the destination (where the panel
        // WILL move). When currently on the left primary side, the label reads "Right"
        // because clicking moves it to the right. Tooltip clarifies the action.
        // EFFECTIVE side, not the stored preference: when ApplyAssistantDocking's fallback
        // put the panel on the side the user did not ask for, the label has to describe
        // where the panel IS. The preference itself is left untouched (it is what the panel
        // returns to once its requested side bar exists), so the two can disagree here.
        const bool onRight =
            smatchet::ai::AiAssistantEffectiveOnSecondary(d.cfg.AssistantPanelOnSecondarySide, d.assistantSideFallback);
        const char* swapLabel = onRight ? "<- Left" : "Right ->";
        // The destination slot is not guaranteed to exist: a layout saved before the default one cut
        // kSecondarySideBar has nothing on the right to move into, and a user can drag any slot away.
        // Offering the swap anyway would flip the config (and this label) while the panel stayed
        // put — disable it instead.
        const ImGuiID swapTarget = SmatchetDockNodeIds::EnsureDockSlotAlive(
            onRight ? SmatchetDockNodeIds::kPrimarySideBar : SmatchetDockNodeIds::kSecondarySideBar);
        ImGui::BeginDisabled(swapTarget == 0);
        if (ImGui::SmallButton(swapLabel)) {
            d.cfg.AssistantPanelOnSecondarySide = !onRight;
            // Stale the moment the request changes; the dock write this arms re-resolves it.
            d.assistantSideFallback = -1;
            d.assistantPendingSideSwap = true;
            // Moving to the right side bar slot requires the slot to actually be
            // visible; otherwise the dock node may be empty and the new tab has
            // nowhere to land. Mirror the View menu's side-bar toggle pattern so
            // users don't get a vanishing panel.
            if (d.cfg.AssistantPanelOnSecondarySide && !d.cfg.ShowSecondarySideBar) {
                d.cfg.ShowSecondarySideBar = true;
            }
            ScheduleConfigSaveDetached(d.cfg);
        }
        ImGui::EndDisabled();
        // SetItemTooltip skips disabled items, and the disabled case is precisely the one that
        // needs explaining, so hover is tested with AllowWhenDisabled.
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
            if (swapTarget == 0) {
                ImGui::SetTooltip(
                    "%s", onRight ? SmatchetLocalization::T("assistant.swap.no_primary",
                                                            "This layout has no primary side bar for the panel to "
                                                            "move into. Windows > Reset Layout adds one.")
                                  : SmatchetLocalization::T("assistant.swap.no_secondary",
                                                            "This layout has no secondary side bar for the panel to "
                                                            "move into. Windows > Reset Layout adds one."));
            } else {
                ImGui::SetTooltip(onRight ? "Move panel to the left primary side bar."
                                          : "Move panel to the right secondary side bar.");
            }
        }
    }
    ImGui::SameLine();
    {
        // Phase 7 of ai-chat-claude-desktop-parity. Clear-chat header button — FA trash glyph when the icon
        // font is loaded, short text fallback otherwise. It asks nothing: the clear can be undone from its
        // toast for a few seconds (ClearConversationWithUndo).
        const bool faLoaded = SmatchetAreFaIconsLoaded();
        const char* clearLabel = faLoaded ? ICON_FA_TRASH : "Clear";
        const char* const refusal = smatchet::ai::AiComposerClearRefusal(d);
        ImGui::BeginDisabled(refusal != nullptr);
        const bool clearPressed = ImGui::SmallButton(clearLabel);
        ImGui::EndDisabled();
        if (clearPressed || smatchet::ai::AiComposerTakeClearRequest()) { // the button, or /clear in the box
            if (refusal != nullptr) {                                     // a reply started since /clear was typed
                smatchet::ai::AiComposerNoteClearBusy(d);
            } else {
                // A dictated message about to go out would end the undo with it: it stays in the box instead.
                smatchet::ai::AiComposerStopAutoSend();
                ClearConversationWithUndo(app, d);
            }
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
            ImGui::SetTooltip("%s", refusal != nullptr
                                        ? refusal
                                        : SmatchetLocalization::T("assistant.clear_tip",
                                                                  "Clear the conversation. The notification's Undo "
                                                                  "brings it back."));
        }
    }
}

// Header row 2: per-turn model + reasoning-effort overrides. Empty
// `assistantPerTurnModel` / `assistantPerTurnEffort` mean "use the Preferences
// default for the active provider". Extracted verbatim from
// SmatchetDrawAiAssistantPanel; provider/model/effort resolution now flows
// through the pure helpers in SmatchetAiAssistantUi_detail.h.
void DrawPerTurnModelEffortRow(UiDrawSession& d) {
    const AiProvider activeProvider = smatchet::ai::AiResolveProvider(d.cfg.AiProviderKind);
    const std::vector<smatchet::ai::ModelOption> catalog = smatchet::ai::KnownModels(activeProvider);
    // Display list is the default sentinel followed by each catalog model.
    // Picking the sentinel clears the per-turn override.
    std::vector<std::string> displayStrings;
    displayStrings.reserve(catalog.size() + 1);
    displayStrings.push_back(std::string("<default model>"));
    std::transform(catalog.begin(), catalog.end(), std::back_inserter(displayStrings),
                   [](const smatchet::ai::ModelOption& m) { return m.DisplayName; });
    std::vector<const char*> displayPtrs;
    displayPtrs.reserve(displayStrings.size());
    std::transform(displayStrings.begin(), displayStrings.end(), std::back_inserter(displayPtrs),
                   [](const std::string& s) { return s.c_str(); });

    // When the saved per-turn override doesn't match any entry in the active
    // provider's catalog (e.g. user switched providers leaving a stale id, or
    // typed a custom name from another build), fall back to free-form input
    // so the UI accurately reflects what the next Send will actually use —
    // showing `<default model>` while a hidden non-catalog override is still
    // active is a major UX trap (CodeRabbit comment 3255682299).
    std::vector<std::string> catalogIds;
    catalogIds.reserve(catalog.size());
    std::transform(catalog.begin(), catalog.end(), std::back_inserter(catalogIds),
                   [](const smatchet::ai::ModelOption& m) { return m.Id; });
    const smatchet::ai::AiModelComboResolution modelRes =
        smatchet::ai::AiResolveModelCombo(catalogIds, d.assistantPerTurnModel);
    int comboIdx = modelRes.comboIndex;

    ImGui::SetNextItemWidth(ImGui::GetTextLineHeight() * 12.0f);
    if (modelRes.useFreeformInput) {
        // Provider has no published catalog (Ollama variants). Free-form
        // InputText sized to look like the Combo above.
        SmatchetInput::TextOptions model;
        model.hint = "<default model>";
        SmatchetInput::Text("##AiTurnModel", d.assistantPerTurnModel, model);
        ImGui::SetItemTooltip("Per-turn model override. Leave blank to use the Preferences-saved value for this "
                              "provider.");
    } else {
        if (ImGui::Combo("##AiTurnModel", &comboIdx, displayPtrs.data(), static_cast<int>(displayPtrs.size()))) {
            if (comboIdx == 0) {
                d.assistantPerTurnModel.clear();
            } else {
                d.assistantPerTurnModel = catalog.at(static_cast<std::size_t>(comboIdx - 1)).Id;
            }
        }
        ImGui::SetItemTooltip("Per-turn model override. Pick <default model> to inherit the Preferences value.");
    }
    ImGui::SameLine();
    // Reasoning-effort Combo. Same 4-value enum as cfg.AiReasoningEffort.
    const char* kEffortLabels[] = {"<default effort>", "Low", "Medium", "High"};
    const char* kEffortIds[] = {"", "low", "medium", "high"};
    int effortIdx = smatchet::ai::AiEffortComboIndex(d.assistantPerTurnEffort);
    ImGui::SetNextItemWidth(ImGui::GetTextLineHeight() * 10.0f);
    if (ImGui::Combo("##AiTurnEffort", &effortIdx, kEffortLabels, 4)) {
        d.assistantPerTurnEffort = kEffortIds[effortIdx];
    }
    ImGui::SetItemTooltip("Per-turn OpenAI `reasoning_effort` override.");
    ImGui::SameLine();
    SmatchetHelpMarker::Render("ai.turn_effort.help",
                               "How long a reasoning model thinks, for the next messages. Sent to OpenAI reasoning "
                               "models (o-series, GPT-5 and later), DeepSeek and local OpenAI-compatible "
                               "servers; other models do not get it.");
}

// Phase 7 of ai-chat-claude-desktop-parity. Copy-toast strip — ghosted 1-line
// confirmation set by the per-message Copy button, auto-dismissing on time-out.
// When not visible the slot is a plain Dummy of `toastRowH` so the input row
// above doesn't shift. Extracted verbatim from SmatchetDrawAiAssistantPanel.
void DrawCopyToastStrip(UiDrawSession& d, float toastRowH) {
    const std::int64_t nowMs = smatchet::ai::NowUnixMs();
    if (nowMs < d.assistantCopyToastUntilMs && !d.assistantCopyToastLabel.empty()) {
        // Fade out over the last 250 ms so the dismissal is less abrupt.
        const std::int64_t remainingMs = d.assistantCopyToastUntilMs - nowMs;
        constexpr std::int64_t kFadeOutMs = 250;
        const float alpha =
            smatchet::ai::AiToastAlpha(static_cast<long long>(remainingMs), static_cast<long long>(kFadeOutMs));
        ImVec4 copyToastCol = SmatchetTheme::GetActiveSemanticColors().SuccessText;
        copyToastCol.w = alpha;
        ImGui::PushStyleColor(ImGuiCol_Text, copyToastCol);
        ImGui::TextUnformatted(d.assistantCopyToastLabel.c_str());
        ImGui::PopStyleColor();
    } else {
        ImGui::Dummy(ImVec2(0.0f, toastRowH));
    }
}

// Register the chat-input buffer with the dictation router for the
// duration of the panel being open. Re-registering each frame is cheap
// (router treats the buf pointer as an idempotent key). Phase F — uses
// the AI-Assistant flavour so the post-insertion auto-send-on-punctuation
// check can identify this splice target. The callback is registered once
// (idempotent flag); it simply flips a static atomic that the next panel
// draw observes — keeps the work on the UI thread without re-entering
// ImGui state from the dispatcher drain context.
void RegisterAssistantDictationInput() {
    g_dictationRouter.RegisterAiAssistantInputText(s_inputCharBuf.data(), s_inputCharBuf.size(), nullptr);
    if (!s_autoSendCallbackRegistered) {
        s_autoSendCallbackRegistered = true;
        g_dictationRouter.SetAiAssistantSendCallback(
            []() { s_pendingAutoSend.store(smatchet::ai::AiComposerTakesAutoSend(), std::memory_order_release); });
    }
}

// Dictated text that no text field took: show the panel and put the text in the message box, where the user can see
// it, rather than lose it. It is never sent on its own. While a dialog or a menu is open the panel stays as it is:
// focusing it would close them, with anything in them that is not kept as a draft. A notice says where the text went.
void RegisterUnclaimedDictation(UiDrawSession& d) {
    static bool s_registered = false;
    if (s_registered) {
        return;
    }
    s_registered = true;
    UiDrawSession* const dp = &d; // the app's one session object
    g_dictationRouter.SetUnclaimedTextCallback([dp](const std::string& text) {
        SeedInputBufferFromModel(*dp); // a draft of an earlier run comes first
        smatchet::ai::AiComposerSetText(*dp, smatchet::ai::AiAppendDictated(s_inputCharBuf.data(), text));
        if (ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopup)) {
            SmatchetToastManager::Instance().Push(
                SmatchetLocalization::T("ai.dictation_kept.title", "Dictated text kept"),
                SmatchetLocalization::T("ai.dictation_kept.body",
                                        "No field took the dictated text. It is in the Assistant's message box."),
                ToastType::Info, 6000);
            return;
        }
        dp->assistantPanelOpen = true;
        dp->requestAssistantFocus = true;
    });
}

// Pillar 2 (UI never freezes): dock-integrated window — ImGui's dock manager
// owns layout, sizing, and the resize/swap chrome. The panel attaches to the
// primary side bar (left) by default and migrates to the secondary side bar
// (right) when the user toggles the swap button. A pending-side request fires
// SetNextWindowDockID with ImGuiCond_Always so the move actually takes effect,
// otherwise FirstUseEver lets the user's saved imgui.ini state win.
void ApplyAssistantDocking(UiDrawSession& d, bool& needsReDock) {
    const ImGuiID primaryDockId = SmatchetDockNodeIds::kPrimarySideBar;
    const ImGuiID secondaryDockId = SmatchetDockNodeIds::kSecondarySideBar;
    const ImGuiID wantDockId = d.cfg.AssistantPanelOnSecondarySide ? secondaryDockId : primaryDockId;
    // A layout saved before the default one cut kSecondarySideBar does not have it, and a write to a
    // dead id docks into an orphan node: the panel looks docked on the right but owns no dockspace
    // slot and pops out on the first splitter drag. Fall back to the side that does exist; if neither
    // does, drop the request rather than mint a fake node.
    ImGuiID targetDockId = SmatchetDockNodeIds::EnsureDockSlotAlive(wantDockId);
    if (targetDockId == 0) {
        targetDockId =
            SmatchetDockNodeIds::EnsureDockSlotAlive(wantDockId == secondaryDockId ? primaryDockId : secondaryDockId);
    }
    // Where the panel actually lands is recorded as a SESSION-ONLY override, and only on a
    // frame that really issues a dock write. It must not touch the config: the fallback
    // above fires on every layout without kSecondarySideBar for a stored
    // `AssistantPanelOnSecondarySide = true`, so persisting it silently overwrote the
    // user's preference with `false` on the first frame — and the swap button is disabled in
    // exactly that state, leaving no way back. Session-only means the stored preference is
    // honoured again as soon as a real secondary node exists.
    const bool wantSecondary = wantDockId == secondaryDockId;
    if (d.assistantPendingSideSwap || needsReDock) {
        // Cleared only once a live slot has actually accepted the move. targetDockId is 0
        // only when BOTH side bars are dead, and Reset Layout re-cuts them — dropping the
        // request there would silently lose a swap the user asked for and make them click
        // again. Both flags live on UiDrawSession (session-only, never persisted), so the
        // cost of holding one is two map lookups a frame until a slot exists.
        if (SmatchetDockNodeIds::DockNextWindow(targetDockId, true)) {
            // The side it leaves keeps its slot, so the swap button can bring it back.
            const ImGuiID otherDockId = targetDockId == secondaryDockId ? primaryDockId : secondaryDockId;
            SmatchetDockNodeIds::LeaveSlotAlive("Smatchet Assistant", otherDockId);
            d.assistantPendingSideSwap = false;
            needsReDock = false;
            d.assistantSideFallback =
                smatchet::ai::AiAssistantSideFallbackAfterDock(wantSecondary, targetDockId == secondaryDockId);
        }
    } else {
        // Deliberately NOT recording the fallback here (#2171): FirstUseEver is a no-op for a
        // window restored from imgui.ini, so `targetDockId` says nothing about where the panel
        // is. RecordAssistantSideFromLiveDock reads the real dock node after Begin instead.
        SmatchetDockNodeIds::DockNextWindow(targetDockId, false);
    }
}

// Called between the panel's Begin and End: derive the session-only side fallback from the
// dock node the window is ACTUALLY in, so the swap button's label, its target and
// AiAssistantEffectiveOnSecondary describe the panel's real side even when the FirstUseEver
// write above did not apply (#2171). Floating / docked elsewhere: the previous value stands.
void RecordAssistantSideFromLiveDock(UiDrawSession& d) {
    if (!ImGui::IsWindowDocked()) {
        return;
    }
    const ImGuiID dockId = ImGui::GetWindowDockID();
    const bool inSecondary = SmatchetDockNodeIds::DockNodeIsWithinSlot(dockId, SmatchetDockNodeIds::kSecondarySideBar);
    const bool inPrimary =
        !inSecondary && SmatchetDockNodeIds::DockNodeIsWithinSlot(dockId, SmatchetDockNodeIds::kPrimarySideBar);
    d.assistantSideFallback = smatchet::ai::AiAssistantSideFallbackFromLiveDock(
        d.cfg.AssistantPanelOnSecondarySide, inPrimary, inSecondary, d.assistantSideFallback);
}

} // namespace

// Externally-linked wrapper over the TU-internal ClearAiRenderCaches() (anonymous
// namespace) so callers that swap `assistantHistory` wholesale — e.g. a scenario
// restoring saved history — can invalidate the index-keyed render caches.
void SmatchetClearAiRenderCaches() { ClearAiRenderCaches(); }

int SmatchetAiAssistantEscStopCountForTest() { return s_escStopCount; }

void SmatchetDrawAiAssistantPanel(AppController& app, UiDrawSession& d, const ViewDefinition* activeView,
                                  bool embedded) {
    HydrateFromConfigOnce(app, d);
    smatchet::ai::AiComposerBind(s_inputCharBuf.data(), s_inputCharBuf.size());
    RegisterUnclaimedDictation(d);
    // In embedded mode (dual-ui slice 4) the mobile AI page draws this body straight into the
    // mobile page child, so the open-state gate and the surrounding dock-window chrome are both
    // bypassed. The desktop path below stays unchanged from the pre-slice-4 flow.
    if (!embedded) {
        if (!d.assistantPanelOpen) {
            // Drop the chat-input registration with the dictation router so the
            // panel-closed state never receives transcribed text. The wrapper-level
            // hook would unregister on blur anyway, but the panel-level explicit
            // call is the belt to the wrapper's suspenders.
            g_dictationRouter.UnregisterInputText(s_inputCharBuf.data());
            s_caretRequestFrame = -1;
            s_pendingAutoSend.store(false, std::memory_order_release);
            smatchet::ai::AiComposerPanelClosed(d);
            // Persist a closed state at most once per close event (idempotent if already false).
            PersistOpenStateImmediate(d);
            return;
        }
    }
    RegisterAssistantDictationInput();

    if (!embedded) {
        static bool s_assistantNeedsReDock = false;
        ApplyAssistantDocking(d, s_assistantNeedsReDock);

        if (d.requestAssistantFocus) {
            ImGui::SetNextWindowFocus();
            // The user asked for the panel: the caret goes into the message box once it is drawn.
            s_caretRequestFrame = ImGui::GetFrameCount();
            RecordFocusReturnWindow();
        }

        // The panel is now a dockable, resizable window — drop the floating-only flags
        // (NoDocking / NoSavedSettings / NoTitleBar / NoMove / NoResize). NoCollapse is
        // kept because dock-tab collapse fights the open/close persistence contract.
        const ImGuiWindowFlags kFlags = ImGuiWindowFlags_NoCollapse;

        SmatchetWindowExpand::BeginWindow(d, "Smatchet Assistant");
        if (!ImGui::Begin("Smatchet Assistant", &d.assistantPanelOpen, kFlags)) {
            // A collapsed / inactive-tab panel is still docked somewhere; keep the side truthful.
            RecordAssistantSideFromLiveDock(d);
            ImGui::End();
            if (d.requestAssistantFocus) {
                d.requestAssistantFocus = false;
            }
            // Hidden with no request for the panel under way: the user has moved on, so the window noted
            // for handing the keyboard back to no longer stands. ReadAssistantEsc drops it the same way,
            // but it does not run while the panel is hidden.
            s_focusReturnWindowId = smatchet::ai::AiFocusReturnWindowWhileHidden(
                s_focusReturnWindowId, smatchet::ai::AiCaretRequestFresh(s_caretRequestFrame, ImGui::GetFrameCount(),
                                                                         kCaretRequestMaxAgeFrames));
            // Panel is hidden — collapsed, or its docked tab is inactive. Intentionally do
            // NOT unregister the dictation buffer here — local-model
            // transcription can take multiple seconds, during which the user
            // may have flipped to another dock tab. Unregistering here would
            // leave the post-back with no target and silently drop the
            // transcribed text. The buffer stays alive (static storage); the
            // registration is dropped only when the panel actually closes
            // (`!d.assistantPanelOpen`) at the top of this function.
            AdvanceQueuedMessage(app, d, activeView);
            PersistOpenStateImmediate(d);
            return;
        }
        RecordAssistantSideFromLiveDock(d);
        SmatchetWindowExpand::DrawToggle(d);
        if (d.requestAssistantFocus) {
            ImGui::SetWindowFocus();
            d.requestAssistantFocus = false;
        }
        // Expanded is undocked ON PURPOSE — arming here would make ApplyAssistantDocking
        // issue SetNextWindowDockID before the next BeginWindow, competing with the
        // fullscreen pin (the same reason SmatchetPerfUi guards its own latch).
        if (!ImGui::IsWindowDocked() && !SmatchetWindowExpand::IsCurrentWindowExpanded(d) && !ImGui::IsMouseDown(0) &&
            !ImGui::IsMouseReleased(0)) {
            s_assistantNeedsReDock = true;
        }
    }

    DrawAssistantHeaderRow(app, d);
    DrawPerTurnModelEffortRow(d);
    ImGui::Separator();

    const ImVec2 avail = ImGui::GetContentRegionAvail();
    // Reserve a row for the per-block context checkboxes drawn just above the
    // input strip + a 1-line slot at the bottom of the panel for the Phase 7
    // copy-toast strip. Slot reserved unconditionally so the toast appearing /
    // disappearing never shifts the input row's Y position — the design plan's
    // explicit anti-jitter contract.
    const float checkboxRowH = ImGui::GetFrameHeightWithSpacing();
    const float toastRowH = ImGui::GetTextLineHeightWithSpacing();
    const float composerRowsH = smatchet::ai::AiComposerBeginFrame(d);
    DrawHistoryArea(app, d, avail.y - checkboxRowH - toastRowH - composerRowsH);
    DrawErrorStrip(d);
    DrawContextBlockCheckboxes(d);
    DrawInputAndButtons(app, d, activeView);

    DrawCopyToastStrip(d, toastRowH);

    if (!embedded) {
        ImGui::End();

        // Persist toggle changes (close X click, Windows-menu toggle externally) on the same
        // tick so the open/closed state survives an app crash mid-frame.
        PersistOpenStateImmediate(d);
    }
}

#endif // SMATCHET_WITH_AI
