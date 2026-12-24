#pragma once

// Concrete declaration for the dictation insertion router. Always-compiled
// header (declarations only) — the implementation TU is chosen at CMake time:
//   - DictationInsertionRouter_Whisper.cpp when SMATCHET_WITH_WHISPER=ON
//   - DictationInsertionRouter_Stubs.cpp   when SMATCHET_WITH_WHISPER=OFF
// Both TUs export the exact same symbols; the CI matrix builds both gating
// states (see § CI matrix in docs/plans/shipped/whisper-dictation.md) so drift
// between them is caught at link time, not at runtime.

#include "IDictationHost.h"

#include <atomic>
#include <cstddef>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

class DictationInsertionRouter : public IDictationHost {
  public:
    DictationInsertionRouter();
    ~DictationInsertionRouter() override;

    DictationInsertionRouter(const DictationInsertionRouter&) = delete;
    DictationInsertionRouter& operator=(const DictationInsertionRouter&) = delete;

    void RegisterInputText(char* buf, std::size_t cap, int* cursor) override;
    void UnregisterInputText(char* buf) override;
    void Insert(const std::string& text) override;
    bool IsRecording() const override;

    /// Like `RegisterInputText` but additionally records the ImGui item id of the widget that draws the buffer, so
    /// `InsertIntoFocusedInputText` can pick the field that has the caret. Only for a buffer whose owner registers it
    /// itself, keeps it alive while it is registered and unregisters it before it goes (the AI Assistant input, the
    /// long-text editor): the router writes through the pointer. Every other field is an item target (below).
    /// `drawnFrame` is the ImGui frame the widget was drawn in, or 0 for a registration that
    /// `DropTargetsNotDrawnSince` must leave alone. `itemId` is a plain `unsigned int` (an `ImGuiID`) to keep
    /// `imgui.h` out of this header.
    void RegisterInputTextWithItemId(char* buf, std::size_t cap, int* cursor, unsigned int itemId, int drawnFrame = 0);

    /// True while `buf` is registered by its owner. UI thread.
    bool OwnsBuffer(const char* buf) const;

    /// A text field known only by its ImGui item id. The router keeps no pointer to its value: a string moves its
    /// storage as it grows, and a buffer can be a local of the function that draws it or go away with its row,
    /// popup or window. Text for the field waits here until the field is drawn next and takes it with
    /// `TakeItemTargetText`, so it can only ever land in storage that is alive. `drawnFrame` is the frame the field
    /// was drawn in; draw it again and register it again, or `DropTargetsNotDrawnSince` drops it. A field that is
    /// focused without the caret (keyboard navigation is on it) sets `takesTextWithoutCaret`. UI thread.
    void RegisterItemTarget(unsigned int itemId, int drawnFrame, bool takesTextWithoutCaret = false);

    /// Drop the item target (it lost the focus), with any text still waiting for it.
    void UnregisterItemTarget(unsigned int itemId);

    /// The text waiting for the item target `itemId`, once; empty when there is none.
    std::string TakeItemTargetText(unsigned int itemId);

    /// Drop every field last drawn before `frame`, with any text waiting for it: its popup, row or window closed
    /// while it had the focus. Registrations without a frame stay. UI thread, once per frame.
    void DropTargetsNotDrawnSince(int frame);

    /// Insert as much of `text` as fits into the NUL-terminated `buf` of `cap` bytes, at `*cursor` when that is a
    /// position in the text and at its end otherwise. Never splits a UTF-8 character, always leaves a terminator and
    /// moves `*cursor` behind the inserted text. Returns the bytes inserted.
    static std::size_t SpliceText(char* buf, std::size_t cap, int* cursor, const std::string& text);

    /// Gives `text` to the field that has the keyboard; `activeId` is the caller's `ImGui::GetActiveID()`. A field
    /// with that id gets it. With another active item nobody does: the text is dropped rather than written into a
    /// field the user is not in. With no active item it goes to the item target that is focused without the caret,
    /// else to the first registered buffer. False when no field takes the text.
    bool InsertIntoFocusedInputText(const std::string& text, unsigned int activeId);

    /// The same with no active item. For callers without an ImGui frame (scenarios, tests).
    bool InsertIntoFocusedInputText(const std::string& text);

    /// Count of currently-registered InputText buffers. Test-only convenience.
    std::size_t RegisteredCountForTest() const;

    /// Live mic toggle. Set by the WhisperPlugin hotkey hook thread on
    /// press / release; read by the UI thread (status-bar indicator + overlay
    /// amplitude meter). Backed by `std::atomic<bool>` so the hook thread can
    /// flip the flag without a mutex round-trip — the UI never blocks on
    /// `IsRecording()`. Mirrors the SetLastPeakAmplitude / GetLastPeakAmplitude
    /// pair below — the producer is always the capture thread, the consumer
    /// is always the UI thread.
    void SetRecording(bool active);

    /// Cancel the clip being recorded (Esc or Cancel on the recording overlay): the recording indicator
    /// goes off now, and the release that ends the press drops the audio instead of transcribing and
    /// inserting it. UI thread; lock-free.
    void RequestDiscard();

    /// True once per requested discard, then false (test-and-clear). Read by the release worker after it
    /// stops the capture. Any thread; lock-free.
    bool TakeDiscardRequest();

    /// Forget a discard nobody took. The press that starts a new clip calls it, so a cancel that landed
    /// after the previous release cannot drop the next clip. Any thread; lock-free.
    void ClearDiscardRequest();

    /// Worker -> UI hand-off for the per-frame amplitude meter. The capture
    /// thread writes the peak |sample| / 32768.0 seen in the last drained
    /// chunk; the overlay reads on every frame. `std::atomic<float>` is
    /// lock-free on every Smatchet host (Win32 / MSYS2 UCRT), so this never
    /// reaches the WASAPI mutex from the UI thread.
    void SetLastPeakAmplitude(float peak0to1);

    /// Last peak amplitude reported by the capture thread, clamped to [0, 1].
    /// Returns 0 when no capture has run since the last `Reset` / startup.
    float GetLastPeakAmplitude() const;

    /// Register `buf` as the AI Assistant chat-input buffer. Same shape as
    /// `RegisterInputText` but additionally records the buf pointer in an
    /// `aiAssistantBuf_` slot so `IsFocusedTargetAiAssistant` can answer
    /// truthfully. Phase F — wires the auto-send-on-punctuation flow without
    /// teaching the generic InputText hook about the AI Assistant.
    void RegisterAiAssistantInputText(char* buf, std::size_t cap, int* cursor);

    /// True when `InsertIntoFocusedInputText` with this `activeId` picks the AI Assistant chat input and that box was
    /// drawn with the focus. Call it after an insertion with the `activeId` the insertion used. UI thread.
    bool IsFocusedTargetAiAssistant(unsigned int activeId = 0) const;

    /// Register a one-time send callback the router fires on auto-send. The
    /// callback runs on the UI thread (caller is responsible for being on
    /// the UI thread before invoking via the worker → MainThreadDispatcher
    /// path). Stored under the same mutex as `entries_`; copying a
    /// `std::function` is cheap.
    void SetAiAssistantSendCallback(std::function<void()> cb);

    /// Trigger the AI Assistant send callback, if one is registered. Used by
    /// the post-insertion auto-send-on-punctuation path. No-op when no
    /// callback was registered (e.g. AI panel never opened this session).
    void TriggerAiAssistantSend();

    /// Reflects whether a transcription worker is currently in flight (i.e.
    /// the user has released the hotkey, audio is queued, but text has not
    /// yet been spliced). UI uses this to draw a "Transcribing..." indicator
    /// next to the existing "REC" red text — closes the visual gap between
    /// recording stop and text insertion (multiple seconds for local-model
    /// inference). Backed by `std::atomic<bool>` so workers can flip it
    /// without taking the entries mutex.
    bool IsTranscribing() const;

    /// Set/clear the transcription-in-flight flag. Producer is the
    /// WhisperPlugin release worker (sets true on dispatch, false on
    /// post-back); consumer is the UI thread polling for the indicator.
    void SetTranscribing(bool active);

    /// Test-and-clear an ImGui item id that needs its `ImGuiInputTextState`
    /// reloaded from `buf` on the next frame. Set by
    /// `InsertIntoFocusedInputText` whenever a splice lands while the target
    /// widget is currently the active ImGui item — ImGui caches the buffer
    /// contents in `state->TextA` and ignores the external `buf` unless
    /// `state->WantReloadUserBuf` is true (see imgui_widgets.cpp:4821), so a
    /// splice into a focused InputText would otherwise be silently overwritten
    /// when InputText runs later in the same frame. One function drains it:
    /// `SmatchetLocalizedImGui::ApplyPendingDictationReload()`, which
    /// `SmatchetUI` calls at the top of its draw and again after the in-frame
    /// dispatcher drain, before the panels draw. It calls
    /// `ImGui::GetInputTextState(id)->ReloadUserBufAndMoveToEnd()`, which is
    /// right whichever field the id names. Returns 0 when no reload is pending.
    unsigned int ConsumePendingReloadItemId();

    /// Test-and-clear the last non-zero id `ConsumePendingReloadItemId`
    /// returned. The central drain consumes the pending id before a scenario
    /// or test can, so this is how they see that a reload was armed and
    /// drained. Returns 0 when none was consumed since the last call.
    unsigned int TakeLastConsumedReloadItemIdForTest();

  private:
    struct Entry {
        char* Buf = nullptr; // null for an item target
        std::size_t Cap = 0;
        int* Cursor = nullptr;
        // The ImGui item id of the widget, or 0 for a buffer registered without one.
        unsigned int ItemId = 0;
        // The frame the widget was last drawn in; 0 when the registration does not say.
        int DrawnFrame = 0;
        bool TakesTextWithoutCaret = false; // item target only
        std::string Pending;                // item target only: text waiting for the field to take it
    };

    /// The entry `InsertIntoFocusedInputText` gives its text to, or null. Caller holds mutex_.
    const Entry* SelectTarget(unsigned int activeId) const;

    /// The first entry with a buffer to splice into, or null. Caller holds mutex_.
    const Entry* FirstBufferEntry() const;

    /// The item target `itemId`, or null. Caller holds mutex_.
    Entry* FindItemTarget(unsigned int itemId);

    mutable std::mutex mutex_;
    std::vector<Entry> entries_;

    // Phase F — AI Assistant identification + auto-send hook. The router stores
    // the AI Assistant's char-buffer pointer separately from the generic
    // entries list; equality on the buf pointer is the cheap "is the focused
    // splice target the AI Assistant?" answer.
    char* aiAssistantBuf_ = nullptr;
    std::function<void()> aiAssistantSendCb_;

    // Set/read across threads — no mutex round-trip on the UI poll path.
    std::atomic<bool> recording_{false};
    std::atomic<bool> transcribing_{false};
    std::atomic<bool> discardRequested_{false};
    // Set while any item target may have text waiting, so that a field drawn without one does not take the mutex.
    std::atomic<bool> itemTextWaiting_{false};
    std::atomic<float> lastPeakAmplitude_{0.0f};

    // Set by `InsertIntoFocusedInputText` when a splice lands into a buf whose
    // owning widget is currently active in ImGui (the typical Whisper-dictation
    // path — the AI Assistant chat input is focused while the user holds the
    // hotkey). Drained by `ConsumePendingReloadItemId` on the UI thread the
    // following frame so the InputText draw can call
    // `ReloadUserBufAndMoveToEnd()` and pick up the splice. Atomic so the
    // splice path (which already holds entries mutex_) can set it without an
    // additional lock; drain is single-reader on the UI thread.
    std::atomic<unsigned int> pendingReloadItemId_{0u};
    // The last non-zero id ConsumePendingReloadItemId returned, for
    // TakeLastConsumedReloadItemIdForTest.
    std::atomic<unsigned int> lastConsumedReloadItemId_{0u};
};

/// Process-wide router instance. Defined exactly once — in
/// DictationInsertionRouter_Whisper.cpp when SMATCHET_WITH_WHISPER=ON, or in
/// DictationInsertionRouter_Stubs.cpp when OFF. UI call sites (the
/// SmatchetLocalizedImGui::InputText wrapper plus the four explicit
/// registration sites — AI Assistant input, long-text editor buffer, Command
/// Palette filter, focused-InputText catch-all) reach the router through this
/// symbol; the stubs TU exports the same name as a no-op shell so call sites
/// need zero per-callsite `#if defined(SMATCHET_WITH_WHISPER)` guards.
extern DictationInsertionRouter g_dictationRouter;
