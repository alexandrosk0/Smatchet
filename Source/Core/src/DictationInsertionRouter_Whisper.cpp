// Real implementation of DictationInsertionRouter. Compiled when
// SMATCHET_WITH_WHISPER=ON (selected via the `list(APPEND CORE_SOURCES …)`
// switch in the root CMakeLists.txt, mirror of the
// AppController_LuaBindings.cpp / AppController_LuaStubs.cpp pattern).
//
// Tracks focused InputText buffers (Register / Unregister round-trip) and
// splices transcribed text into the currently-focused buffer with UTF-8-safe
// truncation when the buffer is near capacity. IsRecording() is the live mic
// state; today it reflects the router's idle default — the audio-capture
// thread (WhisperPlugin / Phase E hotkey) drives it once wired.

#include "DictationInsertionRouter.h"

#include "Logger.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <utility>

namespace {

// Whether `text` ends with sentence-final punctuation, ignoring trailing whitespace.
bool EndsWithSentencePunctuation(const std::string& text) {
    for (std::size_t i = text.size(); i > 0; --i) {
        const char c = text[i - 1];
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
            continue;
        }
        return c == '.' || c == '!' || c == '?';
    }
    return false;
}

// Walk backwards from `len` to find the last byte index that is the start of a
// complete UTF-8 code point given the bytes preceding it. Returns the largest
// index `i` such that the prefix [0, i) is a complete UTF-8 string. UTF-8
// continuation bytes have the bit pattern 10xxxxxx (0x80..0xBF); any other
// byte is the start of a new code point. Walking past at most 3 continuation
// bytes is sufficient because UTF-8 code points are at most 4 bytes.
std::size_t Utf8SafeTruncate(const char* data, std::size_t len) {
    if (data == nullptr || len == 0) {
        return 0;
    }
    std::size_t i = len;
    // Step back over continuation bytes 10xxxxxx — at most 3 of them.
    for (std::size_t step = 0; step < 4 && i > 0; ++step) {
        const unsigned char b = static_cast<unsigned char>(data[i - 1]);
        if ((b & 0xC0u) != 0x80u) {
            // i-1 is a lead byte. Decide whether the sequence starting at i-1
            // is complete: expected length is encoded in the lead byte.
            std::size_t expected = 1;
            if ((b & 0xE0u) == 0xC0u) {
                expected = 2;
            } else if ((b & 0xF0u) == 0xE0u) {
                expected = 3;
            } else if ((b & 0xF8u) == 0xF0u) {
                expected = 4;
            }
            const std::size_t have = len - (i - 1);
            if (have >= expected) {
                return len; // sequence is complete — keep all bytes.
            }
            return i - 1; // truncate the incomplete trailing sequence.
        }
        --i;
    }
    // Either we ran out of input (i == 0) or saw more than 3 continuation
    // bytes in a row (malformed UTF-8). Truncate to the last known boundary.
    return i;
}

// Bounded length scan: returns the index of the first NUL byte in [0, cap),
// or cap if no terminator exists within the buffer. Prevents the overread UB
// that std::strlen risks on transiently-unterminated buffers (e.g. ImGui can
// resize/move buffer contents between frames; a worker thread arriving with
// a stale pointer must not walk past the registered capacity).
std::size_t BoundedStrlen(const char* buf, std::size_t cap) {
    if (buf == nullptr || cap == 0) {
        return 0;
    }
    std::size_t n = 0;
    while (n < cap && buf[n] != '\0') {
        ++n;
    }
    return n;
}

// `pos` moved back to the start of the code point it falls inside, and to `len` when it is past the text.
std::size_t Utf8BoundaryAtOrBefore(const char* buf, std::size_t len, std::size_t pos) {
    std::size_t i = (std::min)(pos, len);
    while (i > 0 && i < len && (static_cast<unsigned char>(buf[i]) & 0xC0u) == 0x80u) {
        --i;
    }
    return i;
}

} // namespace

DictationInsertionRouter g_dictationRouter;

DictationInsertionRouter::DictationInsertionRouter() = default;
DictationInsertionRouter::~DictationInsertionRouter() = default;

void DictationInsertionRouter::RegisterInputText(char* buf, std::size_t cap, int* cursor) {
    // Legacy entry point — leaves ItemId at its existing value (0 for fresh
    // entries) so callers that don't carry an ImGui item id behave exactly as
    // before. Callers from ImGui wrappers should use
    // `RegisterInputTextWithItemId` to enable focused-target dispatch.
    RegisterInputTextWithItemId(buf, cap, cursor, 0);
}

void DictationInsertionRouter::RegisterInputTextWithItemId(char* buf, std::size_t cap, int* cursor, unsigned int itemId,
                                                           int drawnFrame) {
    if (buf == nullptr || cap == 0) {
        return;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    // Update the sticky shadow — survives the wrapper's blur-time
    // unregister so a slow transcription post-back still has a target.
    shadowBuf_ = buf;
    shadowCap_ = cap;
    shadowCursor_ = cursor;
    if (itemId != 0) {
        shadowItemId_ = itemId;
    }
    // Update-in-place when re-registering an already-tracked buffer — common in
    // ImGui frames where the same widget re-asserts its registration each draw.
    for (std::size_t i = 0; i < entries_.size(); ++i) {
        if (entries_[i].Buf == buf) {
            entries_[i].Cap = cap;
            entries_[i].Cursor = cursor;
            entries_[i].DrawnFrame = drawnFrame;
            // Only overwrite ItemId if the caller supplied a non-zero one;
            // preserves the legacy "registered without id" entry's value when
            // mixed with another caller (defensive — should not happen in
            // practice since each buf has one owner).
            if (itemId != 0) {
                entries_[i].ItemId = itemId;
            }
            return;
        }
    }
    Entry e;
    e.Buf = buf;
    e.Cap = cap;
    e.Cursor = cursor;
    e.ItemId = itemId;
    e.DrawnFrame = drawnFrame;
    entries_.push_back(e);
}

void DictationInsertionRouter::SetInputTextSelection(const char* buf, int selStart, int selEnd) {
    std::lock_guard<std::mutex> lock(mutex_);
    for (Entry& e : entries_) {
        if (e.Buf == buf) {
            const bool known = selStart >= 0 && selEnd >= 0;
            e.SelStart = known ? (std::min)(selStart, selEnd) : -1;
            e.SelEnd = known ? (std::max)(selStart, selEnd) : -1;
            return;
        }
    }
}

void DictationInsertionRouter::UnregisterInputText(char* buf) {
    if (buf == nullptr) {
        return;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    UnregisterBufferLocked(buf);
}

void DictationInsertionRouter::DropFieldsNotDrawnSince(int frame) {
    std::lock_guard<std::mutex> lock(mutex_);
    for (std::size_t i = entries_.size(); i > 0; --i) {
        const Entry& e = entries_[i - 1];
        if (e.DrawnFrame < 0 || e.DrawnFrame >= frame) {
            continue;
        }
        if (e.Buf != nullptr) {
            UnregisterBufferLocked(e.Buf); // one entry per buffer, so exactly this one goes
        } else if (e.Pending.empty()) {
            entries_.erase(entries_.begin() + static_cast<std::ptrdiff_t>(i - 1));
        }
    }
}

void DictationInsertionRouter::UnregisterBufferLocked(char* buf) {
    // Clear the AI Assistant slot if its buffer is the one being unregistered.
    // Otherwise the next `IsFocusedTargetAiAssistant()` call would compare
    // against a freed/reused buffer address — `char*` allocators routinely
    // reuse the same address after free, which would silently misroute the
    // auto-send-on-punctuation flow to a non-AI-Assistant input.
    if (aiAssistantBuf_ == buf) {
        aiAssistantBuf_ = nullptr;
    }
    // Clear the sticky shadow too when its buf is the one being unregistered.
    // Without this, closing the AI Assistant panel (which Unregister-s the chat
    // input buffer) left `shadowBuf_` pointing at the now-detached buffer; a
    // subsequent transcription with no other focused InputText would fall back
    // to the shadow and silently splice into the closed panel's hidden buffer.
    // The user-perceived bug was: "I dictated, the log says inserted N bytes,
    // but I see nothing anywhere." See DictationInsertionRouter.test.cpp
    // "shadow cleared when its buf is unregistered" for the regression gate.
    if (shadowBuf_ == buf) {
        shadowBuf_ = nullptr;
        shadowCap_ = 0;
        shadowCursor_ = nullptr;
        shadowItemId_ = 0;
    }
    auto it = std::remove_if(entries_.begin(), entries_.end(), [buf](const Entry& e) { return e.Buf == buf; });
    entries_.erase(it, entries_.end());
}

void DictationInsertionRouter::RegisterStringTarget(unsigned int itemId, bool ownsKeyboard, int drawnFrame) {
    if (itemId == 0) {
        return;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    for (Entry& e : entries_) {
        if (e.Buf == nullptr && e.ItemId == itemId) {
            e.DrawnFrame = drawnFrame;
            return;
        }
    }
    Entry e;
    e.ItemId = itemId;
    e.OwnsKeyboard = ownsKeyboard;
    e.DrawnFrame = drawnFrame;
    entries_.push_back(std::move(e));
}

std::size_t DictationInsertionRouter::ClaimedIndex(unsigned int activeId) const {
    std::size_t owner = entries_.size();
    for (std::size_t i = 0; i < entries_.size(); ++i) {
        if (activeId != 0 && entries_[i].ItemId == activeId) {
            return i;
        }
        if (entries_[i].OwnsKeyboard && owner == entries_.size()) {
            owner = i;
        }
    }
    return owner;
}

void DictationInsertionRouter::UnregisterStringTarget(unsigned int itemId) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = std::remove_if(entries_.begin(), entries_.end(),
                             [itemId](const Entry& e) { return e.Buf == nullptr && e.ItemId == itemId; });
    entries_.erase(it, entries_.end());
}

std::string DictationInsertionRouter::TakeStringTargetText(unsigned int itemId) {
    std::string text;
    std::lock_guard<std::mutex> lock(mutex_);
    for (Entry& e : entries_) {
        if (e.Buf == nullptr && e.ItemId == itemId) {
            text.swap(e.Pending);
            break;
        }
    }
    return text;
}

const DictationInsertionRouter::Entry* DictationInsertionRouter::FirstBufferEntry() const {
    for (const Entry& e : entries_) {
        if (e.Buf != nullptr) {
            return &e;
        }
    }
    return nullptr;
}

DictationInsertionRouter::Entry* DictationInsertionRouter::FirstBufferEntry() {
    return const_cast<Entry*>(static_cast<const DictationInsertionRouter*>(this)->FirstBufferEntry());
}

void DictationInsertionRouter::Insert(const std::string& text) {
    // Top-level insertion path — splice into the first registered buffer.
    // Phase D contract: callers reaching this path have one active target
    // (today: the post-transcription path uses InsertIntoFocusedInputText
    // which already picks the focused buffer; Insert remains as a back-stop
    // entry point for tests and future single-target callers).
    std::lock_guard<std::mutex> lock(mutex_);
    Entry* const target = FirstBufferEntry();
    if (target == nullptr) {
        LOG_DEBUG("DictationInsertionRouter::Insert: no registered target; dropping %zu bytes", text.size());
        return;
    }
    Entry& e = *target;
    std::size_t existing = BoundedStrlen(e.Buf, e.Cap);
    if (existing == e.Cap) {
        // Buffer lacks a NUL terminator within its registered capacity; force
        // one in and clamp `existing` so the rest of the splice math is sound.
        e.Buf[e.Cap - 1] = '\0';
        existing = e.Cap - 1;
    }
    const std::size_t insertAt =
        (e.Cursor != nullptr && *e.Cursor >= 0 && static_cast<std::size_t>(*e.Cursor) <= existing)
            ? static_cast<std::size_t>(*e.Cursor)
            : existing;
    // Budget: leave room for at least one byte + terminator. UTF-8 truncation
    // happens against the incoming text so we never split a code point.
    if (existing + 1 >= e.Cap) {
        LOG_DEBUG("DictationInsertionRouter::Insert: buffer at capacity (%zu/%zu); dropping", existing, e.Cap);
        return;
    }
    const std::size_t available = e.Cap - existing - 1; // bytes free for new content.
    std::size_t copyLen = (std::min)(text.size(), available);
    copyLen = Utf8SafeTruncate(text.data(), copyLen);
    if (copyLen == 0) {
        return;
    }
    // Shift suffix right by copyLen bytes (when inserting in the middle).
    if (insertAt < existing) {
        std::memmove(e.Buf + insertAt + copyLen, e.Buf + insertAt, existing - insertAt);
    }
    std::memcpy(e.Buf + insertAt, text.data(), copyLen);
    e.Buf[existing + copyLen] = '\0';
    if (e.Cursor != nullptr) {
        *e.Cursor = static_cast<int>(insertAt + copyLen);
    }
}

bool DictationInsertionRouter::IsRecording() const {
    // Reflects the live mic state set by the WhisperPlugin hotkey hook
    // (see Source/Plugins/Whisper/WhisperPlugin.cpp). Hook thread flips this on
    // press / release; UI thread polls every frame for the status-bar `REC`
    // indicator + the floating amplitude-meter overlay.
    return recording_.load(std::memory_order_acquire);
}

void DictationInsertionRouter::RequestDiscard() {
    // Flag first, then the indicator: a release that sees recording off has also seen the flag.
    discardRequested_.store(true, std::memory_order_release);
    SetRecording(false);
    std::function<void()> cb;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        cb = discardCb_;
    }
    if (cb) {
        cb();
    }
}

void DictationInsertionRouter::SetDiscardCallback(std::function<void()> cb) {
    std::lock_guard<std::mutex> lock(mutex_);
    discardCb_ = std::move(cb);
}

void DictationInsertionRouter::SetRecordingLatched(bool latched) {
    recordingLatched_.store(latched, std::memory_order_release);
}

bool DictationInsertionRouter::IsRecordingLatched() const { return recordingLatched_.load(std::memory_order_acquire); }

void DictationInsertionRouter::SetUnclaimedTextCallback(std::function<void(const std::string&)> cb) {
    std::lock_guard<std::mutex> lock(mutex_);
    unclaimedTextCb_ = std::move(cb);
}

bool DictationInsertionRouter::TakeDiscardRequest() {
    return discardRequested_.exchange(false, std::memory_order_acq_rel);
}

void DictationInsertionRouter::ClearDiscardRequest() { discardRequested_.store(false, std::memory_order_release); }

void DictationInsertionRouter::SetRecording(bool active) {
    recordingLatched_.store(false, std::memory_order_release);
    recording_.store(active, std::memory_order_release);
    if (!active) {
        // Drop the residual amplitude reading so the overlay doesn't show a
        // stale peak after the hotkey is released.
        lastPeakAmplitude_.store(0.0f, std::memory_order_release);
    }
}

bool DictationInsertionRouter::IsTranscribing() const { return transcribing_.load(std::memory_order_acquire); }

void DictationInsertionRouter::SetTranscribing(bool active) { transcribing_.store(active, std::memory_order_release); }

void DictationInsertionRouter::SetLastPeakAmplitude(float peak0to1) {
    float clamped = peak0to1;
    if (clamped < 0.0f)
        clamped = 0.0f;
    if (clamped > 1.0f)
        clamped = 1.0f;
    lastPeakAmplitude_.store(clamped, std::memory_order_release);
}

float DictationInsertionRouter::GetLastPeakAmplitude() const {
    return lastPeakAmplitude_.load(std::memory_order_acquire);
}

void DictationInsertionRouter::InsertIntoFocusedInputText(const std::string& text) {
    // Legacy entry point — no caller-supplied active id; fall through to the
    // explicit overload with activeId=0 (entries_.front() fallback path).
    InsertIntoFocusedInputText(text, 0);
}

void DictationInsertionRouter::InsertIntoFocusedInputText(const std::string& text, unsigned int activeId,
                                                          bool mayAutoSend) {
    // UI-thread-only contract: callers post worker-thread completions back to
    // the main thread via MainThreadDispatcher::PostToMainThread before
    // invoking this method. Splices `text` into whichever registered buffer
    // currently has ImGui focus; text with no field to go to is handed to the
    // unclaimed-text callback, and dropped only when there is none.
    //
    // Selection: prefer the registered entry whose ItemId matches `activeId`
    // (the text field with the caret), then a text editor that owns the keyboard. Only a caller that names no
    // active item (activeId=0) falls back to the first entry with a buffer.
    std::unique_lock<std::mutex> lock(mutex_);
    lastInsertEndedTheText_ = false;
    lastInsertWasForAiAssistant_ = false;
    const std::size_t claimed = ClaimedIndex(activeId);
    Entry* selected = claimed < entries_.size() ? &entries_[claimed] : nullptr;
    if (selected != nullptr && selected->Buf == nullptr) {
        // A std::string field: it takes the text itself on its next draw, so nothing here points into it.
        selected->Pending += text;
        LOG_DEBUG("DictationInsertionRouter: %zu bytes wait for the string field itemId=%u", text.size(),
                  selected->ItemId);
        return;
    }
    // An active item no entry has the id of: the caret is in a field the router does not know, and another field, often
    // one off screen, must not get its text (#3319).
    const bool caretElsewhere = selected == nullptr && activeId != 0;
    if (selected == nullptr && !caretElsewhere) {
        selected = FirstBufferEntry();
    }
    // Sticky-shadow fallback when entries_ is empty (wrapper-hook blur
    // unregistered the widget between hotkey-release and transcription
    // completion). Materialise into a local Entry so the splice math
    // below works unchanged. See header for the dangling-pointer
    // discussion: a registered buffer must outlive its registration.
    Entry shadowEntry;
    if (selected == nullptr && !caretElsewhere && shadowBuf_ != nullptr && shadowCap_ > 0) {
        shadowEntry.Buf = shadowBuf_;
        shadowEntry.Cap = shadowCap_;
        shadowEntry.Cursor = shadowCursor_;
        shadowEntry.ItemId = shadowItemId_;
        selected = &shadowEntry;
        LOG_DEBUG("DictationInsertionRouter::InsertIntoFocusedInputText: entries_ empty, "
                  "using shadow target (buf=%p)",
                  static_cast<const void*>(shadowEntry.Buf));
    }
    if (selected == nullptr) {
        const std::function<void(const std::string&)> unclaimed = unclaimedTextCb_;
        lock.unlock(); // the callback may call back into the router
        LOG_DEBUG("DictationInsertionRouter::InsertIntoFocusedInputText: no target (activeId=%u); %s %zu bytes",
                  activeId, unclaimed ? "handing over" : "dropping", text.size());
        if (unclaimed) {
            unclaimed(text);
        }
        return;
    }
    // Boundary log — worker -> UI hand-off + which buffer was actually picked.
    // This is the single most valuable diagnostic line for "I dictated but
    // nothing landed in the field I expected": it confirms the splice target,
    // the path taken (active-id match vs entries.front() vs shadow), and
    // whether the AI Assistant chat input was the target. Kept permanent at
    // LOG_DEBUG so verbose logs are opt-in but reachable without rebuilding.
    LOG_DEBUG("DictationInsertionRouter: splice activeId=%u entries=%zu picked buf=%p itemId=%u "
              "isAiAssistant=%d (%zu bytes)",
              activeId, entries_.size(), static_cast<const void*>(selected->Buf), selected->ItemId,
              selected->Buf == aiAssistantBuf_ ? 1 : 0, text.size());
    const bool usedShadowTarget = (selected == &shadowEntry);
    // No item id: only the panel registered the input, the widget did not have the keyboard.
    lastInsertWasForAiAssistant_ =
        mayAutoSend && !usedShadowTarget && selected->Buf == aiAssistantBuf_ && selected->ItemId != 0u;
    SpliceTextIntoEntry(*selected, text, usedShadowTarget);
}

void DictationInsertionRouter::SpliceTextIntoEntry(Entry& e, const std::string& text, bool usedShadowTarget) {
    if (e.Buf == nullptr || e.Cap == 0) {
        return;
    }
    std::size_t existing = BoundedStrlen(e.Buf, e.Cap);
    if (existing == e.Cap) {
        e.Buf[e.Cap - 1] = '\0';
        existing = e.Cap - 1;
    }
    // [insertAt, replaceEnd) is what the text replaces: nothing at a plain caret.
    std::size_t insertAt = existing;
    std::size_t replaceEnd = existing;
    if (e.Cursor != nullptr && *e.Cursor >= 0 && static_cast<std::size_t>(*e.Cursor) <= existing) {
        insertAt = replaceEnd = static_cast<std::size_t>(*e.Cursor);
    } else if (e.SelStart >= 0 && e.SelEnd >= e.SelStart) {
        insertAt = Utf8BoundaryAtOrBefore(e.Buf, existing, static_cast<std::size_t>(e.SelStart));
        replaceEnd = Utf8BoundaryAtOrBefore(e.Buf, existing, static_cast<std::size_t>(e.SelEnd));
    }
    const std::size_t kept = existing - (replaceEnd - insertAt);
    if (kept + 1 >= e.Cap) {
        LOG_DEBUG("DictationInsertionRouter::InsertIntoFocusedInputText: buffer at capacity "
                  "(%zu/%zu); dropping",
                  existing, e.Cap);
        return;
    }
    const std::size_t available = e.Cap - kept - 1;
    std::size_t copyLen = (std::min)(text.size(), available);
    copyLen = Utf8SafeTruncate(text.data(), copyLen);
    if (copyLen == 0) {
        return;
    }
    if (replaceEnd < existing) {
        std::memmove(e.Buf + insertAt + copyLen, e.Buf + replaceEnd, existing - replaceEnd);
    }
    std::memcpy(e.Buf + insertAt, text.data(), copyLen);
    e.Buf[kept + copyLen] = '\0';
    lastInsertEndedTheText_ = replaceEnd == existing;
    const int caret = static_cast<int>(insertAt + copyLen);
    if (e.Cursor != nullptr) {
        *e.Cursor = caret;
    }
    // A second splice before the widget draws again follows this one.
    if (e.SelStart >= 0) {
        e.SelStart = e.SelEnd = caret;
    }
    // Signal the InputText draw site that ImGui's internal state buffer needs
    // a reload from `e.Buf`. Without this, when the splice target is the
    // currently-focused widget ImGui ignores `buf` and overwrites it with the
    // stale internal `state->TextA` later in the same frame, silently erasing
    // the splice. See header comment on `pendingReloadItemId_`. We prefer
    // `e.ItemId` (the entries_ id, real ImGui id when the wrapper hook
    // captured it). `shadowItemId_` is only used as fallback when we actually
    // selected via the shadow path — otherwise a stale shadow id could trigger
    // an erroneous reload on a different widget that just happens to share the
    // entries_.front() slot with ItemId=0 (panel-level idempotent register).
    // A zero result means no consumer-side reload is needed (test driver or
    // scenario runner with no live ImGui frame).
    const unsigned int reloadId = (e.ItemId != 0u) ? e.ItemId : (usedShadowTarget ? shadowItemId_ : 0u);
    if (reloadId != 0u) {
        reloadCaret_.store(caret, std::memory_order_relaxed);
        pendingReloadItemId_.store(reloadId, std::memory_order_release);
    }
}

unsigned int DictationInsertionRouter::ConsumePendingReloadItemId() {
    const unsigned int id = pendingReloadItemId_.exchange(0u, std::memory_order_acq_rel);
    if (id != 0u) {
        lastConsumedReloadItemId_.store(id, std::memory_order_release);
    }
    return id;
}

int DictationInsertionRouter::ConsumedReloadCaret() const { return reloadCaret_.load(std::memory_order_relaxed); }

bool DictationInsertionRouter::LastInsertEndedTheText() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return lastInsertEndedTheText_;
}

unsigned int DictationInsertionRouter::TakeLastConsumedReloadItemIdForTest() {
    return lastConsumedReloadItemId_.exchange(0u, std::memory_order_acq_rel);
}

std::size_t DictationInsertionRouter::RegisteredCountForTest() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return entries_.size();
}

void DictationInsertionRouter::RegisterAiAssistantInputText(char* buf, std::size_t cap, int* cursor) {
    // Same register path as the generic InputText hook; the additional state is
    // a stored buffer pointer the post-insertion auto-send check uses to
    // identify the splice target as the AI Assistant input. AI Assistant calls
    // this every frame the panel is open (idempotent on re-register).
    RegisterInputText(buf, cap, cursor);
    std::lock_guard<std::mutex> lock(mutex_);
    aiAssistantBuf_ = buf;
}

bool DictationInsertionRouter::IsFocusedTargetAiAssistant(unsigned int activeId) const {
    std::lock_guard<std::mutex> lock(mutex_);
    // The field InsertIntoFocusedInputText would pick, in the same order.
    const std::size_t claimed = ClaimedIndex(activeId);
    const Entry* target = nullptr;
    if (claimed < entries_.size()) {
        target = &entries_[claimed];
    } else if (activeId == 0) {
        target = FirstBufferEntry();
    }
    if (target == nullptr || target->Buf == nullptr || target->Buf != aiAssistantBuf_) {
        return false;
    }
    // Require a non-zero ItemId on the entry. The AI Assistant panel
    // registers the chat-input buffer once per frame (panel-level call) with
    // ItemId=0 to keep the sticky shadow up to date; the wrapper-level
    // InputTextMultiline hook then either re-registers with the real ImGui
    // item id (when actually focused) or unregisters the buffer (when blurred).
    // So a non-zero ItemId is the cheap, race-free way to say "the AI input
    // was genuinely the focused widget at last-frame end", which is the only
    // state in which the auto-send-on-punctuation flow should fire. Without
    // this gate, the panel-level idempotent re-register on a frame where the
    // wrapper-unregister had not yet run could let auto-send misfire and ship
    // the dictated text to the model without the user intending a send.
    return target->ItemId != 0u;
}

void DictationInsertionRouter::SetAiAssistantSendCallback(std::function<void()> cb) {
    std::lock_guard<std::mutex> lock(mutex_);
    aiAssistantSendCb_ = std::move(cb);
}

void DictationInsertionRouter::TriggerAiAssistantSend() {
    std::function<void()> cb;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        cb = aiAssistantSendCb_;
    }
    if (cb) {
        cb();
    }
}

bool DictationInsertionRouter::SendIfDictationEndedTheMessage(const std::string& text, bool enabled) {
    if (!enabled || !EndsWithSentencePunctuation(text)) {
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!lastInsertEndedTheText_ || !lastInsertWasForAiAssistant_) {
            return false;
        }
    }
    TriggerAiAssistantSend();
    return true;
}
