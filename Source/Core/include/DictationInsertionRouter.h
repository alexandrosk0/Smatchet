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

    /// Like `RegisterInputText` but additionally records the ImGui item id
    /// (`ImGui::GetItemID()` for the just-drawn widget). Phase F+ uses the id
    /// so `InsertIntoFocusedInputText` can pick the *actually-focused* entry
    /// via `ImGui::GetActiveID()` instead of unconditionally splicing into
    /// the first registered one. `itemId` is `unsigned int` to avoid pulling
    /// `imgui.h` into this header — values come from `ImGui::GetItemID()`
    /// which returns `ImGuiID` (a `typedef unsigned int`).
    ///
    /// `drawnFrame` is the frame the field was drawn in; the entry then lasts only while it is drawn
    /// (`DropFieldsNotDrawnSince`). -1: the caller owns the entry until it unregisters it. The last
    /// registration decides, so a panel that registers its input each frame keeps it while it is hidden.
    void RegisterInputTextWithItemId(char* buf, std::size_t cap, int* cursor, unsigned int itemId, int drawnFrame = -1);

    /// Unregister every field last drawn before `frame`. A field whose window goes away while it has the caret
    /// is never drawn blurred, so nothing else drops it, and text dictated later would vanish into it.
    void DropFieldsNotDrawnSince(int frame);

    /// Record where the caret is in the registered `buf`, as byte offsets into its text: the next splice
    /// replaces [selStart, selEnd) and lands there. Equal offsets are a plain caret; a negative one means the
    /// caret is unknown, and the splice goes to the end of the text. The offsets describe the text as it was
    /// drawn, so they apply to the registration only, never to the sticky shadow, and a splice moves them past
    /// its own text. No-op for a buffer that is not registered. A `Cursor` given at registration wins.
    void SetInputTextSelection(const char* buf, int selStart, int selEnd);

    /// A focused field whose value is a `std::string`. The router keeps only the item id, never a pointer: a
    /// string moves its storage as it grows and its owner can go away between two frames. Text inserted while
    /// the field is the active item waits until the field is drawn next and takes it with
    /// `TakeStringTargetText`. Such an entry is only ever picked by an exact `activeId` match, never as a
    /// fallback. Re-registering a tracked id does nothing. UI thread, like every InputText hook.
    ///
    /// `ownsKeyboard` is for a text editor that is its own window, not an ImGui item, so `GetActiveID()` never
    /// names it: while registered it also takes the text no registered field matches, before any buffer does.
    /// Only for an editor nothing else can type past, such as one in a modal. Its owner registers it on every draw and
    /// passes that frame in `drawnFrame`, so the claim ends when it is no longer drawn, unless text still waits for it.
    void RegisterStringTarget(unsigned int itemId, bool ownsKeyboard = false, int drawnFrame = -1);

    /// Drop the string field (it lost the caret), with any text still waiting for it.
    void UnregisterStringTarget(unsigned int itemId);

    /// The text waiting for the string field `itemId`, once; empty when there is none.
    std::string TakeStringTargetText(unsigned int itemId);

    /// UI-thread variant of `InsertIntoFocusedInputText` that takes the
    /// id of the text field with the caret, or 0 for none. Prefers the
    /// registered entry whose `ItemId` matches `activeId`, then a text editor
    /// that owns the keyboard. With neither, an id the router does not know
    /// sends the text to the unclaimed-text callback, never to another field
    /// (#3319), and 0 falls back to the first registered buffer. Without
    /// `mayAutoSend`, SendIfDictationEndedTheMessage never sends this text.
    void InsertIntoFocusedInputText(const std::string& text, unsigned int activeId, bool mayAutoSend = true);

    /// UI-thread-only entry point: splice `text` into whichever registered
    /// InputText buffer currently has ImGui focus. No-op when no registered
    /// InputText is focused. Phase B adds the signature so Phase D surfaces
    /// (focused InputText, AI Assistant chat, grid long-text editor, Command
    /// Palette) can wire up without re-touching the router header; full
    /// splice-at-cursor + ImGui::GetActiveID() probing lands in Phase D.
    void InsertIntoFocusedInputText(const std::string& text);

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
    /// inserting it. UI thread.
    void RequestDiscard();

    /// Runs on the UI thread after each RequestDiscard. The dictation plugin ends a latched recording with it: no
    /// key release will come for one. Null removes it.
    void SetDiscardCallback(std::function<void()> cb);

    /// The recording goes on without the hotkey held (tap to start and stop), so the overlay tells the user to press
    /// it again. SetRecording drops it. Any thread; lock-free.
    void SetRecordingLatched(bool latched);
    bool IsRecordingLatched() const;

    /// Gets the dictated text no field took (none registered, none left recently), instead of the text being lost.
    /// Runs on the UI thread, outside the router's lock.
    void SetUnclaimedTextCallback(std::function<void(const std::string&)> cb);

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
    /// `aiAssistantBuf_` slot, so an insert knows when it went into the AI
    /// Assistant (`SendIfDictationEndedTheMessage`) without teaching the generic
    /// InputText hook about it.
    void RegisterAiAssistantInputText(char* buf, std::size_t cap, int* cursor);

    /// Returns true when the splice target the next `InsertIntoFocusedInputText`
    /// would use is the AI Assistant chat input. Cheap; safe to
    /// call after every insertion on the UI thread, with the `activeId` that insertion used: text that went to
    /// a string field was not meant for the AI Assistant, even when its (hidden) panel is still registered.
    /// Auto-send does not ask this: it goes by the field the insert picked (`SendIfDictationEndedTheMessage`).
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
    /// dispatcher drain, before the panels draw. It has that widget re-read its
    /// buffer with the caret at `ConsumedReloadCaret()`, which is right
    /// whichever field the id names. Returns 0 when no reload is pending.
    unsigned int ConsumePendingReloadItemId();

    /// Byte offset just after the text of the splice that armed the last reload: where the reloaded widget
    /// puts its caret. Meaningful after `ConsumePendingReloadItemId` returned non-zero. UI thread.
    int ConsumedReloadCaret() const;

    /// Whether the last insert put its text at the end of the field. False when it went in the middle, or was
    /// dropped. Auto-send asks it: a sentence dictated into the middle of a message does not finish the message.
    bool LastInsertEndedTheText() const;

    /// Auto-send after the insert of `text`: when `enabled`, that insert went into the AI Assistant input, `text`
    /// ends a sentence and it landed at the end of the message, fire the send callback. It goes by the field the
    /// insert picked, not by what is registered now: a hidden panel's input stays registered while the user
    /// dictates elsewhere. Returns whether it sent. UI thread.
    bool SendIfDictationEndedTheMessage(const std::string& text, bool enabled);

    /// Test-and-clear the last non-zero id `ConsumePendingReloadItemId`
    /// returned. The central drain consumes the pending id before a scenario
    /// or test can, so this is how they see that a reload was armed and
    /// drained. Returns 0 when none was consumed since the last call.
    unsigned int TakeLastConsumedReloadItemIdForTest();

  private:
    struct Entry {
        char* Buf = nullptr;
        std::size_t Cap = 0;
        int* Cursor = nullptr;
        // ImGui::GetItemID() of the widget that registered this buf, or 0 for
        // entries registered through the legacy `RegisterInputText(buf, cap, cursor)`
        // call. `InsertIntoFocusedInputText(text, activeId)` prefers a matching
        // ItemId over any fallback.
        unsigned int ItemId = 0;
        // Selection as of the widget's last draw (SetInputTextSelection), or -1 when unknown.
        int SelStart = -1;
        int SelEnd = -1;
        // The frame of that draw, or -1 when the entry lasts until its owner unregisters it.
        int DrawnFrame = -1;
        // A `RegisterStringTarget` entry (Buf is null): text waiting for the field to take it.
        std::string Pending;
        // Such an entry that also takes text meant for no registered field (`ownsKeyboard`).
        bool OwnsKeyboard = false;
    };

    /// Forget `buf`: its entry, the sticky shadow and the AI Assistant slot. Caller holds mutex_.
    void UnregisterBufferLocked(char* buf);

    /// Index of the entry an insert with `activeId` goes to by its own claim: an exact id match, else the text
    /// editor that owns the keyboard. entries_.size() when there is neither. Caller
    /// holds mutex_.
    std::size_t ClaimedIndex(unsigned int activeId) const;

    /// The first entry with a buffer to splice into, or null. Caller holds mutex_.
    Entry* FirstBufferEntry();
    const Entry* FirstBufferEntry() const;

    /// Splice `text` into entry `e` at its cursor, over its selection, or at the end, UTF-8-safe and capacity-bounded,
    /// then arm pendingReloadItemId_ so the focused InputText reloads. Caller holds mutex_.
    void SpliceTextIntoEntry(Entry& e, const std::string& text, bool usedShadowTarget);

    mutable std::mutex mutex_;
    std::vector<Entry> entries_;

    // "Sticky shadow" of the most-recently-focused widget. The wrapper hook
    // in SmatchetLocalizedImGui calls UnregisterInputText every frame the
    // widget is blurred — that's correct for the per-frame entries_ vector
    // but causes silent text-drop when a multi-second transcription pipeline
    // finishes AFTER the wrapper has already blurred the widget. The shadow
    // mirrors the last register so InsertIntoFocusedInputText can fall back
    // to it when entries_ is empty and no field has the caret. Cleared
    // only when the shadow's buf is the one being explicitly unregistered
    // (panel-close paths) so dangling-pointer aliasing is impossible.
    //
    // CPP_CODE_AUDIT.md #21: this holds only while every registered buffer
    // outlives its registration. The focused-InputText catch-all registers
    // whatever buffer a caller passes, so a field over a frame-local buffer must
    // use SmatchetInput::Text over a std::string or plain ImGui (Issues #3301,
    // #3320). A caller that registers a heap buffer and frees it without calling
    // UnregisterInputText first lets a later splice write into freed memory; the
    // cases that did were Issue #3319. The owner of a heap buffer MUST call
    // UnregisterInputText before it frees or moves the buffer, not just on blur.
    char* shadowBuf_ = nullptr;
    std::size_t shadowCap_ = 0;
    int* shadowCursor_ = nullptr;
    unsigned int shadowItemId_ = 0;

    // Phase F — AI Assistant identification + auto-send hook. The router stores
    // the AI Assistant's char-buffer pointer separately from the generic
    // entries list; equality on the buf pointer is the cheap "is the focused
    // splice target the AI Assistant?" answer.
    char* aiAssistantBuf_ = nullptr;
    std::function<void()> aiAssistantSendCb_;
    std::function<void()> discardCb_;                         // guarded by mutex_
    std::function<void(const std::string&)> unclaimedTextCb_; // guarded by mutex_

    // Set/read across threads — no mutex round-trip on the UI poll path.
    std::atomic<bool> recording_{false};
    std::atomic<bool> recordingLatched_{false};
    std::atomic<bool> transcribing_{false};
    std::atomic<bool> discardRequested_{false};
    std::atomic<float> lastPeakAmplitude_{0.0f};

    // Set by `InsertIntoFocusedInputText` when a splice lands into a buf whose
    // owning widget is currently active in ImGui (the typical Whisper-dictation
    // path — the AI Assistant chat input is focused while the user holds the
    // hotkey). Drained by `ConsumePendingReloadItemId` on the UI thread the
    // following frame so the InputText draw re-reads
    // its buffer and picks up the splice. Atomic so the
    // splice path (which already holds entries mutex_) can set it without an
    // additional lock; drain is single-reader on the UI thread.
    std::atomic<unsigned int> pendingReloadItemId_{0u};
    bool lastInsertEndedTheText_ = false;      // guarded by mutex_
    bool lastInsertWasForAiAssistant_ = false; // guarded by mutex_
    // Where that widget's caret goes, stored before the id is armed.
    std::atomic<int> reloadCaret_{0};
    // The last non-zero id ConsumePendingReloadItemId returned, for
    // TakeLastConsumedReloadItemIdForTest.
    std::atomic<unsigned int> lastConsumedReloadItemId_{0u};
};

/// Process-wide router instance. Defined exactly once — in
/// DictationInsertionRouter_Whisper.cpp when SMATCHET_WITH_WHISPER=ON, or in
/// DictationInsertionRouter_Stubs.cpp when OFF. UI call sites (the
/// SmatchetLocalizedImGui::InputText wrapper plus the explicit
/// registration sites — AI Assistant input, long-text editor, Command
/// Palette filter, Lua text fields) reach the router through this
/// symbol; the stubs TU exports the same name as a no-op shell so call sites
/// need zero per-callsite `#if defined(SMATCHET_WITH_WHISPER)` guards.
extern DictationInsertionRouter g_dictationRouter;
