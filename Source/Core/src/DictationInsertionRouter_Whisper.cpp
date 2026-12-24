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
    // Update-in-place when re-registering an already-tracked buffer — common in
    // ImGui frames where the same widget re-asserts its registration each draw.
    for (std::size_t i = 0; i < entries_.size(); ++i) {
        if (entries_[i].Buf == buf) {
            entries_[i].Cap = cap;
            entries_[i].Cursor = cursor;
            // Only overwrite ItemId if the caller supplied a non-zero one;
            // preserves the legacy "registered without id" entry's value when
            // mixed with another caller (defensive — should not happen in
            // practice since each buf has one owner).
            if (itemId != 0) {
                entries_[i].ItemId = itemId;
                entries_[i].DrawnFrame = drawnFrame;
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
    entries_.push_back(std::move(e));
}

void DictationInsertionRouter::UnregisterInputText(char* buf) {
    if (buf == nullptr) {
        return;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    // Clear the AI Assistant slot if its buffer is the one being unregistered.
    // Otherwise the next `IsFocusedTargetAiAssistant()` call would compare
    // against a freed/reused buffer address — `char*` allocators routinely
    // reuse the same address after free, which would silently misroute the
    // auto-send-on-punctuation flow to a non-AI-Assistant input.
    if (aiAssistantBuf_ == buf) {
        aiAssistantBuf_ = nullptr;
    }
    auto it = std::remove_if(entries_.begin(), entries_.end(), [buf](const Entry& e) { return e.Buf == buf; });
    entries_.erase(it, entries_.end());
}

bool DictationInsertionRouter::OwnsBuffer(const char* buf) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return buf != nullptr &&
           std::any_of(entries_.begin(), entries_.end(), [buf](const Entry& e) { return e.Buf == buf; });
}

DictationInsertionRouter::Entry* DictationInsertionRouter::FindItemTarget(unsigned int itemId) {
    const auto it = std::find_if(entries_.begin(), entries_.end(),
                                 [itemId](const Entry& e) { return e.Buf == nullptr && e.ItemId == itemId; });
    return it != entries_.end() ? &*it : nullptr;
}

void DictationInsertionRouter::RegisterItemTarget(unsigned int itemId, int drawnFrame, bool takesTextWithoutCaret) {
    if (itemId == 0) {
        return;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    Entry* target = FindItemTarget(itemId);
    if (target == nullptr) {
        entries_.emplace_back();
        target = &entries_.back();
        target->ItemId = itemId;
    }
    target->DrawnFrame = drawnFrame;
    target->TakesTextWithoutCaret = takesTextWithoutCaret;
}

void DictationInsertionRouter::UnregisterItemTarget(unsigned int itemId) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = std::remove_if(entries_.begin(), entries_.end(),
                             [itemId](const Entry& e) { return e.Buf == nullptr && e.ItemId == itemId; });
    entries_.erase(it, entries_.end());
}

std::string DictationInsertionRouter::TakeItemTargetText(unsigned int itemId) {
    std::string text;
    if (!itemTextWaiting_.load(std::memory_order_acquire)) {
        return text;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if (Entry* const target = FindItemTarget(itemId)) {
        text.swap(target->Pending);
    }
    const bool waiting =
        std::any_of(entries_.begin(), entries_.end(), [](const Entry& e) { return !e.Pending.empty(); });
    itemTextWaiting_.store(waiting, std::memory_order_release);
    return text;
}

void DictationInsertionRouter::DropTargetsNotDrawnSince(int frame) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = std::remove_if(entries_.begin(), entries_.end(),
                             [frame](const Entry& e) { return e.DrawnFrame != 0 && e.DrawnFrame < frame; });
    entries_.erase(it, entries_.end());
}

const DictationInsertionRouter::Entry* DictationInsertionRouter::FirstBufferEntry() const {
    const auto it = std::find_if(entries_.begin(), entries_.end(), [](const Entry& e) { return e.Buf != nullptr; });
    return it != entries_.end() ? &*it : nullptr;
}

const DictationInsertionRouter::Entry* DictationInsertionRouter::SelectTarget(unsigned int activeId) const {
    if (activeId != 0) {
        const auto it =
            std::find_if(entries_.begin(), entries_.end(), [activeId](const Entry& e) { return e.ItemId == activeId; });
        return it != entries_.end() ? &*it : nullptr;
    }
    const auto focused =
        std::find_if(entries_.begin(), entries_.end(), [](const Entry& e) { return e.TakesTextWithoutCaret; });
    if (focused != entries_.end()) {
        return &*focused;
    }
    // The AI Assistant panel registers its box in every frame it is open, also behind another dock tab. Only the item
    // id says that the box was drawn with the focus; without one, text would go into a box the user does not see.
    const char* const assistant = aiAssistantBuf_;
    const auto buffer = std::find_if(entries_.begin(), entries_.end(), [assistant](const Entry& e) {
        return e.Buf != nullptr && (e.Buf != assistant || e.ItemId != 0u);
    });
    return buffer != entries_.end() ? &*buffer : nullptr;
}

std::size_t DictationInsertionRouter::SpliceText(char* buf, std::size_t cap, int* cursor, const std::string& text) {
    if (buf == nullptr || cap == 0) {
        return 0;
    }
    std::size_t existing = BoundedStrlen(buf, cap);
    if (existing == cap) {
        // No NUL within the capacity: force one in, so the rest of the splice math is sound.
        existing = cap - 1;
        buf[existing] = '\0';
    }
    const std::size_t available = cap - existing - 1;
    const std::size_t copyLen = Utf8SafeTruncate(text.data(), (std::min)(text.size(), available));
    if (copyLen == 0) {
        return 0;
    }
    const std::size_t insertAt = (cursor != nullptr && *cursor >= 0 && static_cast<std::size_t>(*cursor) <= existing)
                                     ? static_cast<std::size_t>(*cursor)
                                     : existing;
    if (insertAt < existing) {
        std::memmove(buf + insertAt + copyLen, buf + insertAt, existing - insertAt);
    }
    std::memcpy(buf + insertAt, text.data(), copyLen);
    buf[existing + copyLen] = '\0';
    if (cursor != nullptr) {
        *cursor = static_cast<int>(insertAt + copyLen);
    }
    return copyLen;
}

void DictationInsertionRouter::Insert(const std::string& text) {
    // Back-stop entry point for tests and single-target callers: the first registered buffer.
    std::lock_guard<std::mutex> lock(mutex_);
    const Entry* const target = FirstBufferEntry();
    if (target == nullptr) {
        LOG_DEBUG("DictationInsertionRouter::Insert: no registered target; dropping %zu bytes", text.size());
        return;
    }
    if (SpliceText(target->Buf, target->Cap, target->Cursor, text) == 0) {
        LOG_DEBUG("DictationInsertionRouter::Insert: buffer at capacity (%zu); dropping", target->Cap);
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
}

bool DictationInsertionRouter::TakeDiscardRequest() {
    return discardRequested_.exchange(false, std::memory_order_acq_rel);
}

void DictationInsertionRouter::ClearDiscardRequest() { discardRequested_.store(false, std::memory_order_release); }

void DictationInsertionRouter::SetRecording(bool active) {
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

bool DictationInsertionRouter::InsertIntoFocusedInputText(const std::string& text) {
    return InsertIntoFocusedInputText(text, 0);
}

bool DictationInsertionRouter::InsertIntoFocusedInputText(const std::string& text, unsigned int activeId) {
    // UI-thread-only: workers post their completion to the main thread before they call this.
    std::lock_guard<std::mutex> lock(mutex_);
    const Entry* const selected = SelectTarget(activeId);
    // Which field was picked is the one line that answers "I dictated and nothing landed where I expected".
    if (selected == nullptr) {
        LOG_DEBUG("DictationInsertionRouter: no field for activeId=%u among %zu; dropping %zu bytes", activeId,
                  entries_.size(), text.size());
        return false;
    }
    LOG_DEBUG("DictationInsertionRouter: activeId=%u entries=%zu picked itemId=%u ownedBuffer=%d isAiAssistant=%d "
              "(%zu bytes)",
              activeId, entries_.size(), selected->ItemId, selected->Buf != nullptr ? 1 : 0,
              selected->Buf != nullptr && selected->Buf == aiAssistantBuf_ ? 1 : 0, text.size());
    if (selected->Buf == nullptr) {
        // The field takes the text itself when it is drawn next, so nothing here points into it.
        if (Entry* const target = FindItemTarget(selected->ItemId)) {
            target->Pending += text;
            itemTextWaiting_.store(true, std::memory_order_release);
        }
        return true;
    }
    // ImGui keeps its own copy of the text of an active field and would write that back over the splice; the pending
    // id has the field re-read its buffer. An entry without an item id (a scenario, a test) has no such copy.
    if (SpliceText(selected->Buf, selected->Cap, selected->Cursor, text) != 0 && selected->ItemId != 0u) {
        pendingReloadItemId_.store(selected->ItemId, std::memory_order_release);
    }
    return true;
}

unsigned int DictationInsertionRouter::ConsumePendingReloadItemId() {
    const unsigned int id = pendingReloadItemId_.exchange(0u, std::memory_order_acq_rel);
    if (id != 0u) {
        lastConsumedReloadItemId_.store(id, std::memory_order_release);
    }
    return id;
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
    // The panel registers the buffer without an id every frame; only the drawn, focused box adds its id. So an id says
    // that the user really is in that box, which is the only state in which auto-send may fire.
    const Entry* const target = SelectTarget(activeId);
    return target != nullptr && target->Buf != nullptr && target->Buf == aiAssistantBuf_ && target->ItemId != 0u;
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
