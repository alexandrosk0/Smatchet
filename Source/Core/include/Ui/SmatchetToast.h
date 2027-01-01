#pragma once

#include <string>
#include <vector>
#include <chrono>
#include <cstddef>
#include "imgui.h"
#include "ToastHistoryPure.h" // ToastType, ToastRowAction, ToastHistoryEntry, PushBoundedHistory
#include "UndoLedgerPure.h"   // smatchet::undo::UndoLedger — the actions behind an Undo button
#include <cstdint>
#include <functional>

struct ToastNotification {
    std::string Title;
    std::string Message;
    ToastType Type = ToastType::Info;
    std::chrono::steady_clock::time_point Expiry;
    float FadeIn = 0.0f;              // 0..1
    bool Sticky = false;              // never auto-expires; requires an explicit dismiss (Error toasts)
    ToastRowAction RowAction;         // optional; the history entry's action (transient click opens the center)
    bool RunRowActionOnClick = false; // a click on the toast itself runs RowAction
    bool OpenCenterOnClick = false;   // a click on the toast itself opens the Notification Center (errors always do)
    std::uint64_t UndoId = 0;         // nonzero: the toast has an Undo button for this ledger entry
    int Slot = 0;                     // lowest number no other live toast had at the push; names its hit window
    std::uint64_t Serial = 0;         // this toast alone; a slot is reused
};

// The toast button the mouse went down on, and where it was then. A toast can move before the release: it slides in,
// and it shifts when a toast below it arrives or ends.
struct ToastPress {
    ImGuiID Item = 0;
    std::uint64_t Toast = 0; // ToastNotification::Serial
    ImVec2 Min;
    ImVec2 Max;
    bool OnClose = false; // the press was on the close cross
};

class SmatchetToastManager {
  public:
    static SmatchetToastManager& Instance();

    // Phone: a toast is as wide as the screen allows, sized by the text, and sits above the bottom navigation
    // (`bottomInset` pixels). Set by SmatchetUI every frame; off draws the desktop toast.
    void SetPhoneLayout(bool phone, float bottomInset) {
        m_phoneLayout = phone;
        m_bottomInset = bottomInset;
    }

    void Push(const std::string& title, const std::string& message, ToastType type = ToastType::Info,
              int durationMs = 4000);
    // Overload carrying the per-entry Notification Center row action; otherwise identical.
    void Push(const std::string& title, const std::string& message, ToastType type, int durationMs,
              ToastRowAction rowAction);
    // As above, and a click on the toast itself runs `rowAction` too.
    void PushClickable(const std::string& title, const std::string& message, ToastType type, int durationMs,
                       ToastRowAction rowAction);
    // As Push with a row action, and a click on the toast itself opens the Notification Center, where the entry keeps
    // its full text and its action.
    void PushOpensCenter(const std::string& title, const std::string& message, ToastType type, int durationMs,
                         ToastRowAction rowAction = ToastRowAction());
    // An action that was done at once and can be taken back while this toast is up. The toast shows an
    // Undo button and names Ctrl+Z. Undo (the button, or Ctrl+Z with no text field active, no modal
    // open and no focused grid claiming it) runs `undo`; any other way the toast goes away (it expires, is dismissed or
    // pushed out at the live cap, DismissAllLive, CommitPendingUndos at shutdown) runs `commit`. Exactly one of the two
    // runs, once, on the UI thread; either may be empty.
    // Returns the undo id, for CommitUndo.
    // `opensCenter`: a click on the toast (not its Undo button) opens the Notification Center.
    std::uint64_t PushUndoable(const std::string& title, const std::string& message, int durationMs,
                               std::function<void()> undo, std::function<void()> commit, bool opensCenter = false,
                               ToastType type = ToastType::Success, ToastRowAction rowAction = ToastRowAction());
    // Settles one pending undo now as a commit and takes the Undo button off its toast (the toast stays
    // until it expires). For an action that must be final before something else happens: a chat clear
    // before the next message is stored. False when `undoId` already settled.
    bool CommitUndo(std::uint64_t undoId);
    // True while the toast of `undoId` is on screen with its Undo button.
    bool IsUndoLive(std::uint64_t undoId) const;
    // Updates a live undoable toast in place instead of pushing another: new text, a fresh lifetime and a new `undo`.
    // The action it offered before settles as a commit. The toast becomes the newest one (Ctrl+Z takes it first), and
    // the history keeps one entry for it. Returns the new undo id; when `undoId` is no longer live, a new toast is
    // pushed.
    std::uint64_t ReplaceUndoable(std::uint64_t undoId, const std::string& title, const std::string& message,
                                  int durationMs, std::function<void()> undo);
    // Settles one pending undo as a commit and takes its toast down. False when `undoId` already settled.
    bool DismissUndoable(std::uint64_t undoId);
    // Undoes the newest undoable toast on screen (what Ctrl+Z does). False when there is none.
    bool UndoNewest();
    // Runs the commit of every pending undo now. Shutdown calls it while the services the commits write
    // through are still running; the toasts stay up without their Undo button.
    void CommitPendingUndos();
    // The end-of-frame half of Ctrl+Z (called from an ImGui RenderPre hook, not by other code): runs the
    // undo only when no text field (a plain input, or an editor widget that sets io.WantTextInput while
    // it is drawn) and no modal has the keyboard, and no focused grid claimed the press (ClaimUndoShortcut).
    void ResolveUndoShortcut();
    // A check that, while it returns true, holds the toast's Ctrl+Z: the shortcut capture registers one, so a
    // Ctrl+Z pressed to bind it is not also an undo. Null (the default) holds nothing.
    static void SetUndoShortcutBlocker(bool (*blocker)());
    // The focused grid handled this frame's Ctrl+Z itself (it undid, or reported there is nothing to undo, in
    // its own pane): the end-of-frame hook then leaves every toast's undo alone, so the chord never takes back
    // another pane's or surface's action. Cleared by the hook on every frame.
    void ClaimUndoShortcut();
    // The context the end-of-frame hook was installed in is being destroyed (an ImGui Shutdown hook calls
    // this): forget it, so a new context, which may reuse the address, gets the hook again.
    void ForgetUndoHookContext();
    // Undoable toasts on screen (tests).
    std::size_t LiveUndoableCount() const;
    // The invisible window that takes the clicks on live toast `index` (0 is the oldest). It goes by the
    // toast's slot, not its place in the list: when an older toast ends while the mouse is down on this one, the click
    // is not lost.
    std::string HitWindowName(std::size_t index) const;
    void Render();

    // Bounded, session-only history of every toast raised (newest last). Drawn newest-first
    // by the Notification Center (S3); each entry keeps its RowAction.
    const std::vector<ToastHistoryEntry>& History() const { return m_history; }
    void ClearHistory() { m_history.clear(); }

    // Live (on-screen) toast count. Bounded by MaxLiveToasts() — a burst of failures (one
    // sticky error toast each) must not stack past the top of the viewport; the oldest
    // live toast is dropped instead (its history entry + the unread-error badge persist).
    std::size_t LiveCount() const { return m_toasts.size(); }
    // True while a toast with this title and message is on screen. It stops being true when the toast
    // expires, is dismissed, or is pushed out at the live cap; the history does not count.
    bool HasLive(const std::string& title, const std::string& message) const;
    // Dismiss every live toast at once (history untouched). Pending undos commit.
    void DismissAllLive();
    // Takes the history and every live toast away, for when another user goes on: nothing the previous one was told
    // stays. A toast whose undo is still pending stays until it settles, or the action could not be taken back.
    void ForgetAll();
    // Live-stack cap: limits::Get().ToastMaxLive (default 6). A function, not a constant, so a
    // changed config takes effect on the next Push.
    static std::size_t MaxLiveToasts();

    // Open-center request: set when a transient toast is clicked; the UI polls + consumes it
    // once per open. Kept on the manager (not a global) so every Push surface shares it.
    void RequestOpenCenter() { m_openCenterRequested = true; }
    bool ConsumeOpenCenterRequest();

    // Unread-error trail: incremented on every Error push, cleared when the Notification
    // Center renders (MarkHistorySeen). Drives the persistent status-bar badge so a
    // dismissed/faded error toast still leaves a visible signal.
    int UnreadErrorCount() const { return m_unreadErrorCount; }
    void MarkHistorySeen() { m_unreadErrorCount = 0; }

  private:
    bool m_phoneLayout = false;
    float m_bottomInset = 0.0f;
    // The one push path. `undoId` is set before the toast joins the list: a pending undo committed by
    // the live-cap eviction may itself push a toast, so `m_toasts.back()` is not reliably this one after.
    void PushImpl(const std::string& title, const std::string& message, ToastType type, int durationMs,
                  ToastRowAction rowAction, bool runRowActionOnClick, std::uint64_t undoId,
                  bool openCenterOnClick = false);
    // Ctrl+Z: Render notes the press; ImGui's end-of-frame hook decides (ResolveUndoShortcut), once every
    // window of the frame has had its say on whether a text field has the keyboard.
    void HandleUndoShortcut();
    // Whether the toasts take the mouse this frame. Not while a modal dialog is open: ImGui gives the mouse to nothing
    // outside the dialog, so a toast over one of its buttons would block that button and could not be clicked away
    // itself. Not while a button is held that went down off the toasts: the release belongs to what was pressed, also
    // when a toast arrives over it in between.
    bool TakesMouse();
    // Index in m_toasts of the unexpired toast of `undoId`; m_toasts.size() when there is none.
    std::size_t FindUndoable(std::uint64_t undoId) const;

    std::vector<ToastNotification> m_toasts;
    ToastPress m_press;
    bool m_mouseHeld = false;      // a mouse button was down at the last Render
    bool m_pressElsewhere = false; // that press began off the toasts
    std::uint64_t m_lastSerial = 0;
    smatchet::undo::UndoLedger m_undo;
    bool m_undoKeyPressed = false;             // Ctrl+Z was pressed this frame; resolved at frame end
    bool m_undoKeyClaimed = false;             // a focused grid took this frame's Ctrl+Z (ClaimUndoShortcut)
    const void* m_undoHookedContext = nullptr; // the ImGui context the end-of-frame hook is installed in
    std::vector<ToastHistoryEntry> m_history;
    bool m_openCenterRequested = false;
    int m_unreadErrorCount = 0;
    // History cap: limits::Get().ToastHistoryMax (default 200).
    static std::size_t HistoryCap();
};
