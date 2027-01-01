#include "SmatchetToast.h"
#include "TunableLimits.h"
#include "SmatchetLocalization.h"
#include "SmatchetTheme.h"
#include "imgui_internal.h" // BringWindowToDisplayFront — toast hit-window stays above all windows
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace {
// Set by the shortcut capture (SmatchetHotkeyCapture.cpp): true while a capture is armed.
bool (*s_undoShortcutBlocker)() = nullptr;
} // namespace

std::size_t SmatchetToastManager::MaxLiveToasts() {
    return static_cast<std::size_t>(smatchet::limits::Get().ToastMaxLive);
}

std::size_t SmatchetToastManager::HistoryCap() {
    return static_cast<std::size_t>(smatchet::limits::Get().ToastHistoryMax);
}

SmatchetToastManager& SmatchetToastManager::Instance() {
    static SmatchetToastManager instance;
    return instance;
}

void SmatchetToastManager::Push(const std::string& title, const std::string& message, ToastType type, int durationMs) {
    PushImpl(title, message, type, durationMs, ToastRowAction(), false, 0);
}

void SmatchetToastManager::PushClickable(const std::string& title, const std::string& message, ToastType type,
                                         int durationMs, ToastRowAction rowAction) {
    PushImpl(title, message, type, durationMs, std::move(rowAction), true, 0);
}

void SmatchetToastManager::Push(const std::string& title, const std::string& message, ToastType type, int durationMs,
                                ToastRowAction rowAction) {
    PushImpl(title, message, type, durationMs, std::move(rowAction), false, 0);
}

void SmatchetToastManager::PushOpensCenter(const std::string& title, const std::string& message, ToastType type,
                                           int durationMs, ToastRowAction rowAction) {
    PushImpl(title, message, type, durationMs, std::move(rowAction), false, 0, true);
}

std::uint64_t SmatchetToastManager::PushUndoable(const std::string& title, const std::string& message, int durationMs,
                                                 std::function<void()> undo, std::function<void()> commit,
                                                 bool opensCenter, ToastType type, ToastRowAction rowAction) {
    const std::uint64_t undoId = m_undo.Add(std::move(undo), std::move(commit));
    PushImpl(title, message, type, durationMs, std::move(rowAction), false, undoId, opensCenter);
    return undoId;
}

bool SmatchetToastManager::CommitUndo(std::uint64_t undoId) {
    if (undoId == 0) {
        return false;
    }
    for (ToastNotification& t : m_toasts) {
        if (t.UndoId == undoId) {
            t.UndoId = 0;
        }
    }
    return m_undo.Commit(undoId);
}

std::size_t SmatchetToastManager::FindUndoable(std::uint64_t undoId) const {
    const auto now = std::chrono::steady_clock::now();
    const auto it = std::find_if(m_toasts.begin(), m_toasts.end(), [&](const ToastNotification& t) {
        return undoId != 0 && t.UndoId == undoId && (t.Sticky || now < t.Expiry);
    });
    return static_cast<std::size_t>(it - m_toasts.begin());
}

bool SmatchetToastManager::IsUndoLive(std::uint64_t undoId) const { return FindUndoable(undoId) < m_toasts.size(); }

std::uint64_t SmatchetToastManager::ReplaceUndoable(std::uint64_t undoId, const std::string& title,
                                                    const std::string& message, int durationMs,
                                                    std::function<void()> undo) {
    const std::size_t at = FindUndoable(undoId);
    if (at == m_toasts.size()) {
        return PushUndoable(title, message, durationMs, std::move(undo), std::function<void()>());
    }
    const std::uint64_t newId = m_undo.Add(std::move(undo), std::function<void()>());
    ToastNotification toast = std::move(m_toasts[at]);
    m_toasts.erase(m_toasts.begin() + static_cast<std::ptrdiff_t>(at));
    toast.Title = title;
    toast.Message = message;
    toast.Expiry = std::chrono::steady_clock::now() + std::chrono::milliseconds(durationMs);
    toast.UndoId = newId;
    m_toasts.push_back(std::move(toast));
    const auto kept = std::find_if(m_history.begin(), m_history.end(),
                                   [undoId](const ToastHistoryEntry& entry) { return entry.UndoId == undoId; });
    if (kept != m_history.end()) {
        ToastHistoryEntry entry = std::move(*kept);
        m_history.erase(kept);
        entry.CreatedAt = std::chrono::system_clock::now();
        entry.Title = title;
        entry.Message = message;
        entry.UndoId = newId;
        m_history.push_back(std::move(entry));
    }
    m_undo.Commit(undoId); // last: a commit may push a toast of its own
    return newId;
}

bool SmatchetToastManager::DismissUndoable(std::uint64_t undoId) {
    if (undoId == 0) {
        return false;
    }
    m_toasts.erase(std::remove_if(m_toasts.begin(), m_toasts.end(),
                                  [undoId](const ToastNotification& t) { return t.UndoId == undoId; }),
                   m_toasts.end());
    return m_undo.Commit(undoId);
}

void SmatchetToastManager::PushImpl(const std::string& title, const std::string& message, ToastType type,
                                    int durationMs, ToastRowAction rowAction, bool runRowActionOnClick,
                                    std::uint64_t undoId, bool openCenterOnClick) {
    ToastNotification toast;
    toast.Title = title;
    toast.Message = message;
    toast.Type = type;
    toast.Expiry = std::chrono::steady_clock::now() + std::chrono::milliseconds(durationMs);
    toast.FadeIn = 0.0f;
    // Errors never auto-expire: a failure that fades on the "Copied to clipboard" schedule
    // can vanish before it is read. Sticky toasts stay until the user dismisses them.
    toast.Sticky = (type == ToastType::Error);
    toast.RowAction = rowAction;
    toast.RunRowActionOnClick = runRowActionOnClick;
    toast.UndoId = undoId;
    toast.OpenCenterOnClick = openCenterOnClick;
    while (std::any_of(m_toasts.begin(), m_toasts.end(),
                       [&toast](const ToastNotification& live) { return live.Slot == toast.Slot; })) {
        ++toast.Slot;
    }
    toast.Serial = ++m_lastSerial;
    m_toasts.push_back(std::move(toast));
    // Bound the live stack: sticky error toasts never expire, so a burst of failures
    // (e.g. one toast per failed bulk edit) would otherwise pile past the viewport top
    // and demand one dismissal click each. Oldest-first eviction — the evicted toast's
    // history entry and, for errors, the unread-error badge keep the trail visible. An
    // evicted undoable toast commits its action (its Undo button is gone).
    const std::size_t maxLive = MaxLiveToasts();
    while (m_toasts.size() > maxLive) {
        const std::uint64_t evictedUndo = m_toasts.front().UndoId;
        m_toasts.erase(m_toasts.begin());
        m_undo.Commit(evictedUndo);
    }
    if (type == ToastType::Error) {
        ++m_unreadErrorCount;
    }

    // Every toast is retained in the bounded session history (the transient fades; this persists).
    ToastHistoryEntry entry;
    entry.CreatedAt = std::chrono::system_clock::now();
    entry.Title = title;
    entry.Message = message;
    entry.Type = type;
    entry.RowAction = std::move(rowAction);
    entry.UndoId = undoId;
    PushBoundedHistory(m_history, std::move(entry), HistoryCap());
}

bool SmatchetToastManager::UndoNewest() {
    const auto now = std::chrono::steady_clock::now();
    for (std::size_t i = m_toasts.size(); i > 0; --i) {
        const ToastNotification& t = m_toasts[i - 1];
        if (t.UndoId == 0 || (!t.Sticky && now >= t.Expiry)) {
            continue;
        }
        const std::uint64_t undoId = t.UndoId;
        m_toasts.erase(m_toasts.begin() + static_cast<std::ptrdiff_t>(i - 1));
        return m_undo.Undo(undoId);
    }
    return false;
}

void SmatchetToastManager::CommitPendingUndos() {
    for (ToastNotification& t : m_toasts) {
        t.UndoId = 0;
    }
    m_undo.CommitAll();
}

std::string SmatchetToastManager::HitWindowName(std::size_t index) const {
    return "##toast_hit_" + std::to_string(m_toasts[index].Slot);
}

std::size_t SmatchetToastManager::LiveUndoableCount() const {
    const auto now = std::chrono::steady_clock::now();
    std::size_t n = 0;
    for (const ToastNotification& t : m_toasts) {
        if (t.UndoId != 0 && (t.Sticky || now < t.Expiry)) {
            ++n;
        }
    }
    return n;
}

void SmatchetToastManager::DismissAllLive() {
    std::vector<std::uint64_t> undoIds;
    for (const ToastNotification& t : m_toasts) {
        if (t.UndoId != 0) {
            undoIds.push_back(t.UndoId);
        }
    }
    m_toasts.clear();
    for (const std::uint64_t id : undoIds) {
        m_undo.Commit(id);
    }
}

void SmatchetToastManager::ForgetAll() {
    m_toasts.erase(std::remove_if(m_toasts.begin(), m_toasts.end(),
                                  [](const ToastNotification& toast) { return toast.UndoId == 0; }),
                   m_toasts.end());
    ClearHistory();
    MarkHistorySeen();
}

namespace {

// ImGui RenderPre hook: the frame is complete, so io.WantTextInput reflects every widget that drew.
void ToastUndoShortcutHook(ImGuiContext*, ImGuiContextHook* hook) {
    static_cast<SmatchetToastManager*>(hook->UserData)->ResolveUndoShortcut();
}

// ImGui Shutdown hook: the context is going away, and a context made later may get the same address.
void ToastUndoShutdownHook(ImGuiContext*, ImGuiContextHook* hook) {
    static_cast<SmatchetToastManager*>(hook->UserData)->ForgetUndoHookContext();
}

} // namespace

void SmatchetToastManager::HandleUndoShortcut() {
    ImGuiContext* const ctx = ImGui::GetCurrentContext();
    if (ctx != nullptr && m_undoHookedContext != ctx) {
        ImGuiContextHook hook;
        hook.Type = ImGuiContextHookType_RenderPre;
        hook.Callback = &ToastUndoShortcutHook;
        hook.UserData = this;
        ImGui::AddContextHook(ctx, &hook);
        ImGuiContextHook shutdownHook;
        shutdownHook.Type = ImGuiContextHookType_Shutdown;
        shutdownHook.Callback = &ToastUndoShutdownHook;
        shutdownHook.UserData = this;
        ImGui::AddContextHook(ctx, &shutdownHook);
        m_undoHookedContext = ctx;
    }
    // Only noted here: a text editor draws after this toast pass and sets io.WantTextInput as it does,
    // so the answer to "does a text field have the keyboard" is known at the end of the frame.
    if (ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_Z)) {
        m_undoKeyPressed = true;
    }
}

void SmatchetToastManager::ForgetUndoHookContext() {
    m_undoHookedContext = nullptr;
    m_undoKeyPressed = false;
    m_undoKeyClaimed = false;
}

void SmatchetToastManager::SetUndoShortcutBlocker(bool (*blocker)()) { s_undoShortcutBlocker = blocker; }

void SmatchetToastManager::ClaimUndoShortcut() { m_undoKeyClaimed = true; }

void SmatchetToastManager::ResolveUndoShortcut() {
    // The claim lives for one frame, whether or not the toast pass saw the press.
    const bool claimed = m_undoKeyClaimed;
    m_undoKeyClaimed = false;
    if (!m_undoKeyPressed) {
        return;
    }
    m_undoKeyPressed = false;
    if (claimed) {
        return;
    }
    // Ctrl+Z belongs to a text field while one is being typed in, to a popup (a modal, a menu, a dropdown) while one
    // is open, and to a shortcut capture while one is armed (it is the combo being bound, not an undo).
    if (ImGui::GetIO().WantTextInput ||
        ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel) ||
        (s_undoShortcutBlocker != nullptr && s_undoShortcutBlocker())) {
        return;
    }
    UndoNewest();
}

bool SmatchetToastManager::HasLive(const std::string& title, const std::string& message) const {
    // A toast past its time is still in the list until the next Render() removes it. It is not on
    // screen any more, so it does not count.
    const auto now = std::chrono::steady_clock::now();
    for (const ToastNotification& t : m_toasts) {
        if (!t.Sticky && now >= t.Expiry) {
            continue;
        }
        if (t.Title == title && t.Message == message) {
            return true;
        }
    }
    return false;
}

bool SmatchetToastManager::ConsumeOpenCenterRequest() {
    const bool requested = m_openCenterRequested;
    m_openCenterRequested = false;
    return requested;
}

namespace {

// Geometry of one toast's Undo button, bottom-right inside the toast.
struct ToastUndoButton {
    bool Present = false;
    ImVec2 Min;
    ImVec2 Max;
    const char* Label = "";
    const char* KeyHint = "";
};

// `s` scales the fixed distances with the text: 1 on the desktop. `phone`: there is no Ctrl+Z to name.
ToastUndoButton LayoutToastUndoButton(bool present, const ImVec2& rectMax, float s, bool phone) {
    ToastUndoButton b;
    if (!present) {
        return b;
    }
    b.Present = true;
    b.Label = SmatchetLocalization::T("toast.undo", "Undo");
    b.KeyHint = phone ? "" : SmatchetLocalization::T("toast.undo_key", "Ctrl+Z");
    const ImVec2 labelSize = ImGui::CalcTextSize(b.Label);
    const ImVec2 size(labelSize.x + 16.0f * s, labelSize.y + 6.0f * s);
    b.Max = ImVec2(rectMax.x - 10.0f * s, rectMax.y - 8.0f * s);
    b.Min = ImVec2(b.Max.x - size.x, b.Max.y - size.y);
    return b;
}

// Height the Undo row adds under the message.
float ToastUndoRowHeight(bool present, float s) { return present ? ImGui::GetTextLineHeight() + 12.0f * s : 0.0f; }

// Painted on the foreground list with the rest of the toast (the hit window under it draws nothing).
void PaintToastUndoButton(ImDrawList* dl, const ToastUndoButton& b, bool hovered, float alpha, const ImVec4& text) {
    if (!b.Present) {
        return;
    }
    const ImVec4 base = ImGui::GetStyleColorVec4(hovered ? ImGuiCol_ButtonHovered : ImGuiCol_Button);
    dl->AddRectFilled(b.Min, b.Max, ImGui::GetColorU32(ImVec4(base.x, base.y, base.z, base.w * alpha)), 4.0f);
    const ImVec2 labelSize = ImGui::CalcTextSize(b.Label);
    const ImU32 textCol = ImGui::GetColorU32(ImVec4(text.x, text.y, text.z, alpha));
    dl->AddText(
        ImVec2(b.Min.x + (b.Max.x - b.Min.x - labelSize.x) * 0.5f, b.Min.y + (b.Max.y - b.Min.y - labelSize.y) * 0.5f),
        textCol, b.Label);
    const ImVec2 hintSize = ImGui::CalcTextSize(b.KeyHint);
    const ImU32 hintCol = ImGui::GetColorU32(ImVec4(text.x, text.y, text.z, 0.6f * alpha));
    dl->AddText(ImVec2(b.Min.x - hintSize.x - 8.0f, b.Min.y + (b.Max.y - b.Min.y - labelSize.y) * 0.5f), hintCol,
                b.KeyHint);
}

// Close cross, drawn as two strokes (no font dependency).
void PaintToastCloseCross(ImDrawList* dl, const ImVec2& min, const ImVec2& max, const ImVec4& text, float alpha) {
    const float inset = 4.0f;
    const ImU32 col = ImGui::GetColorU32(ImVec4(text.x, text.y, text.z, alpha));
    dl->AddLine(ImVec2(min.x + inset, min.y + inset), ImVec2(max.x - inset, max.y - inset), col, 1.5f);
    dl->AddLine(ImVec2(max.x - inset, min.y + inset), ImVec2(min.x + inset, max.y - inset), col, 1.5f);
}

ImVec4 ToastAccentColor(ToastType type) {
    switch (type) {
    case ToastType::Success:
        return SmatchetTheme::Colors::StatusDone;
    case ToastType::Error:
        return SmatchetTheme::Colors::StatusBlocked;
    case ToastType::Warning:
        return SmatchetTheme::Colors::PriorityMedium;
    default:
        return SmatchetTheme::Colors::StatusInProgress;
    }
}

// A phone's toast is as wide as the screen and grows with the text.
struct ToastMetrics {
    float Scale;
    float Padding;
    float Width;
};

ToastMetrics MetricsFor(bool phone, float screenWidth) {
    if (!phone) {
        return {1.0f, 20.0f, 320.0f};
    }
    const float scale = ImGui::GetFontSize() / 16.0f;
    const float padding = 8.0f * scale;
    return {scale, padding, screenWidth - padding * 2.0f};
}

// What the hit window saw this frame for one toast.
struct ToastHit {
    bool Hovered = false;
    bool CloseHovered = false;
    bool BodyClicked = false;
    bool CloseClicked = false; // the body click was on the close cross
    bool UndoHovered = false;
    bool UndoClicked = false;
};

// Call right after a toast button: true when it was clicked. `clicked` is ImGui's answer, which wants the mouse over
// the button at the release. When the toast moved in between, the release counts where the button was pressed.
// `toast` is the serial: a new toast may take the slot, and so the button id, of a pressed one that is gone.
bool ToastButtonClicked(bool clicked, bool onClose, std::uint64_t toast, ToastPress& press) {
    const ImGuiID item = ImGui::GetItemID();
    if (ImGui::IsItemActivated()) {
        press.Item = item;
        press.Toast = toast;
        press.Min = ImGui::GetItemRectMin();
        press.Max = ImGui::GetItemRectMax();
        press.OnClose = onClose;
    }
    return clicked ||
           (press.Item == item && press.Toast == toast && ImGui::IsItemDeactivated() &&
            ImGui::IsMouseReleased(ImGuiMouseButton_Left) && ImGui::IsMouseHoveringRect(press.Min, press.Max, false));
}

// Input CAPTURE (P2-H6): the visuals paint on the foreground draw list, but hit-testing goes through a
// real (invisible) ImGui window pinned over the toast rect and brought to the display front — so a
// dismissal click is consumed by the toast instead of ALSO landing on whatever grid row / button /
// scrollbar sits underneath, and hover no longer highlights widgets through the toast. The Undo button
// is a second invisible button over the body; the body allows the overlap, so the button takes the
// click. With `takesMouse` false the window lets the mouse through to what is under it.
ToastHit HitTestToast(const std::string& windowName, const ImVec2& pos, const ImVec2& size, const ImVec2& closeMin,
                      const ImVec2& closeMax, const ToastUndoButton& undo, const ToastNotification& toast,
                      ToastPress& press, bool takesMouse) {
    ToastHit hit;
    ImGui::SetNextWindowPos(pos);
    ImGui::SetNextWindowSize(size);
    ImGuiWindowFlags hitFlags =
        ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav |
        ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoDocking;
    if (!takesMouse) {
        hitFlags |= ImGuiWindowFlags_NoMouseInputs;
    }
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    if (ImGui::Begin(windowName.c_str(), nullptr, hitFlags)) {
        // Keep the hit window above every other window so clicks over the toast
        // always route here (the painted toast is on the foreground list anyway).
        ImGui::BringWindowToDisplayFront(ImGui::GetCurrentWindow());
        if (undo.Present) {
            ImGui::SetNextItemAllowOverlap();
        }
        const bool overClose = ImGui::IsMouseHoveringRect(closeMin, closeMax, false);
        const bool bodyClicked = ImGui::InvisibleButton("body", size);
        hit.Hovered = ImGui::IsItemHovered();
        hit.BodyClicked = ToastButtonClicked(bodyClicked, overClose, toast.Serial, press);
        // A toast that moved may have taken its cross away from the mouse, or put it there: go by the press then.
        const ImVec2 bodyMin = ImGui::GetItemRectMin();
        const bool moved = bodyMin.x != press.Min.x || bodyMin.y != press.Min.y;
        hit.CloseClicked = hit.BodyClicked && (moved ? press.OnClose : overClose);
        if (undo.Present) {
            ImGui::SetCursorScreenPos(undo.Min);
            // By undo id too: a slot is reused, and a press on one toast's Undo must not end as another's.
            ImGui::PushID(std::to_string(toast.UndoId).c_str());
            const bool undoClicked =
                ImGui::InvisibleButton("undo", ImVec2(undo.Max.x - undo.Min.x, undo.Max.y - undo.Min.y));
            hit.UndoClicked = ToastButtonClicked(undoClicked, false, toast.Serial, press);
            hit.UndoHovered = ImGui::IsItemHovered();
            ImGui::PopID();
            hit.Hovered = hit.Hovered || hit.UndoHovered;
        }
        hit.CloseHovered = hit.Hovered && overClose;
        if (hit.Hovered) {
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        }
    }
    ImGui::End();
    ImGui::PopStyleVar(2);
    return hit;
}

} // namespace

bool SmatchetToastManager::TakesMouse() {
    const bool held = ImGui::IsAnyMouseDown();
    if (held && !m_mouseHeld) {
        const ImGuiWindow* const hovered = GImGui->HoveredWindow;
        m_pressElsewhere = true;
        for (std::size_t i = 0; hovered != nullptr && m_pressElsewhere && i < m_toasts.size(); ++i) {
            m_pressElsewhere = HitWindowName(i) != hovered->Name;
        }
    }
    m_mouseHeld = held;
    return ImGui::GetTopMostPopupModal() == nullptr && !(held && m_pressElsewhere);
}

void SmatchetToastManager::Render() {
    const bool takesMouse = TakesMouse(); // also with no toast up: one may arrive before the button is released
    if (m_toasts.empty())
        return;

    auto now = std::chrono::steady_clock::now();

    // Remove expired toasts. Sticky toasts (errors) never auto-expire — they wait for an
    // explicit dismiss so a failure can't vanish unread. An expired undoable toast commits
    // its action; the commits run after the erase because a commit may push a toast.
    std::vector<std::uint64_t> expiredUndos;
    for (const ToastNotification& t : m_toasts) {
        if (!t.Sticky && now >= t.Expiry && t.UndoId != 0) {
            expiredUndos.push_back(t.UndoId);
        }
    }
    m_toasts.erase(std::remove_if(m_toasts.begin(), m_toasts.end(),
                                  [&](const ToastNotification& t) { return !t.Sticky && now >= t.Expiry; }),
                   m_toasts.end());
    for (const std::uint64_t id : expiredUndos) {
        m_undo.Commit(id);
    }

    HandleUndoShortcut();
    if (m_toasts.empty())
        return;

    ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImVec2 workPos = viewport->WorkPos;
    ImVec2 workSize = viewport->WorkSize;

    const ToastMetrics metrics = MetricsFor(m_phoneLayout, workSize.x);
    const float s = metrics.Scale;
    const float padding = metrics.Padding;
    const float toastWidth = metrics.Width;
    float currentY = workPos.y + workSize.y - m_bottomInset - padding;

    ImDrawList* dl = ImGui::GetForegroundDrawList();

    int dismissIndex = -1;      // applied after the loop (never mutate m_toasts mid-walk)
    int undoIndex = -1;         // likewise: the Undo button was pressed on this toast
    ToastRowAction clickAction; // run after the loop, so it may push toasts

    for (int i = static_cast<int>(m_toasts.size()) - 1; i >= 0; --i) {
        auto& t = m_toasts[i];
        const char* title = SmatchetLocalization::TranslateSource(t.Title.c_str());
        const char* message = SmatchetLocalization::TranslateSource(t.Message.c_str());

        // Update fade
        t.FadeIn = (std::min)(1.0f, t.FadeIn + ImGui::GetIO().DeltaTime * 4.0f);

        // Calculate size
        ImVec2 titleSize = ImGui::CalcTextSize(title);
        float wrapWidth = toastWidth - 30.0f * s;
        ImVec2 msgSize = ImGui::CalcTextSize(message, nullptr, false, wrapWidth);
        float toastHeight = titleSize.y + msgSize.y + 25.0f * s;
        if (!message || message[0] == '\0')
            toastHeight = titleSize.y + 20.0f * s;
        toastHeight += ToastUndoRowHeight(t.UndoId != 0, s);

        ImVec2 pos(workPos.x + workSize.x - toastWidth - padding, currentY - toastHeight);

        // Animation offset
        float offsetX = (1.0f - t.FadeIn) * 50.0f;
        pos.x += offsetX;

        // Click semantics (near-universal convention): clicking a toast DISMISSES it. An
        // error toast additionally opens the Notification Center, which keeps the failure
        // trail one click away without teleporting the user for routine info/success
        // toasts. The Undo button undoes instead of dismissing.
        ImVec2 rectMax(pos.x + toastWidth, pos.y + toastHeight);
        const float closeSize = 16.0f * s;
        ImVec2 closeMin(rectMax.x - closeSize - 6.0f * s, pos.y + 6.0f * s);
        ImVec2 closeMax(closeMin.x + closeSize, closeMin.y + closeSize);
        const ToastUndoButton undoButton = LayoutToastUndoButton(t.UndoId != 0, rectMax, s, m_phoneLayout);
        const ToastHit hit =
            HitTestToast(HitWindowName(static_cast<std::size_t>(i)), pos, ImVec2(toastWidth, toastHeight), closeMin,
                         closeMax, undoButton, t, m_press, takesMouse);
        const bool hovered = hit.Hovered;
        const bool closeHovered = hit.CloseHovered;
        if (hit.UndoClicked) {
            undoIndex = i;
        } else if (hit.BodyClicked) {
            if ((t.Type == ToastType::Error || t.OpenCenterOnClick) && !hit.CloseClicked) {
                m_openCenterRequested = true;
            }
            if (t.RunRowActionOnClick && !hit.CloseClicked) {
                clickAction = t.RowAction;
            }
            dismissIndex = i;
        }

        float alpha = t.FadeIn;
        if (!t.Sticky) {
            auto timeRemaining = std::chrono::duration_cast<std::chrono::milliseconds>(t.Expiry - now).count();
            if (timeRemaining < 500)
                alpha *= (timeRemaining / 500.0f);
        }

        // Surface colors come from the ACTIVE theme (popup bg / border / text), so a light
        // or high-contrast theme yields a matching toast instead of a hardcoded dark box.
        // Only the semantic accent bar keeps its fixed status color.
        const ImVec4 themeBg = ImGui::GetStyleColorVec4(ImGuiCol_PopupBg);
        const ImVec4 themeBorder = ImGui::GetStyleColorVec4(ImGuiCol_Border);
        const ImVec4 themeText = ImGui::GetStyleColorVec4(ImGuiCol_Text);
        ImU32 bgCol = ImGui::GetColorU32(ImVec4(themeBg.x, themeBg.y, themeBg.z, 0.95f * alpha));
        ImU32 borderCol =
            ImGui::GetColorU32(ImVec4(themeBorder.x, themeBorder.y, themeBorder.z, themeBorder.w * alpha));

        const ImVec4 accentColor = ToastAccentColor(t.Type);
        ImU32 accentU32 = ImGui::GetColorU32(ImVec4(accentColor.x, accentColor.y, accentColor.z, alpha));

        // Draw background
        dl->AddRectFilled(pos, ImVec2(pos.x + toastWidth, pos.y + toastHeight), bgCol, 6.0f);
        dl->AddRect(pos, ImVec2(pos.x + toastWidth, pos.y + toastHeight), borderCol, 6.0f);

        // Draw accent bar on the left
        dl->AddRectFilled(pos, ImVec2(pos.x + 4.0f * s, pos.y + toastHeight), accentU32, 6.0f,
                          ImDrawFlags_RoundCornersLeft);

        // Draw Text
        ImU32 textCol = ImGui::GetColorU32(ImVec4(themeText.x, themeText.y, themeText.z, alpha));
        dl->AddText(ImVec2(pos.x + 15.0f * s, pos.y + 10.0f * s), textCol, title);

        if (message && message[0] != '\0') {
            ImU32 msgCol = ImGui::GetColorU32(ImVec4(themeText.x, themeText.y, themeText.z, 0.8f * alpha));
            dl->AddText(nullptr, 0.0f, ImVec2(pos.x + 15.0f * s, pos.y + 10.0f * s + titleSize.y + 5.0f * s), msgCol,
                        message, nullptr, wrapWidth);
        }
        PaintToastUndoButton(dl, undoButton, hit.UndoHovered, alpha, themeText);

        if (hovered) {
            PaintToastCloseCross(dl, closeMin, closeMax, themeText, closeHovered ? alpha : 0.6f * alpha);
        }

        currentY -= (toastHeight + 10.0f * s);
    }

    if (undoIndex >= 0 && undoIndex < static_cast<int>(m_toasts.size())) {
        const std::uint64_t undoId = m_toasts[static_cast<std::size_t>(undoIndex)].UndoId;
        m_toasts.erase(m_toasts.begin() + undoIndex);
        m_undo.Undo(undoId);
    } else if (dismissIndex >= 0 && dismissIndex < static_cast<int>(m_toasts.size())) {
        const std::uint64_t undoId = m_toasts[static_cast<std::size_t>(dismissIndex)].UndoId;
        m_toasts.erase(m_toasts.begin() + dismissIndex);
        m_undo.Commit(undoId);
    }
    if (clickAction) {
        clickAction();
    }
}
