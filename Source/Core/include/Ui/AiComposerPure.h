#pragma once

// Decisions of the Assistant's message box while a reply is coming in and after dictation: the one message that waits
// for the reply (Enter during a reply), and the short wait before a dictated message is sent. No ImGui, no clock.

#include "AiTypes.h"
#include "StringUtil.h"
#include "TextMatchPure.h"

#include <cstddef>
#include <string>

namespace smatchet {
namespace ai {

/// How much of `text` fits in `maxBytes` without cutting a character.
inline std::size_t AiWholeCharBytes(const std::string& text, std::size_t maxBytes) {
    return smatchet::textmatch::CapAtCharBoundary(text.data(), text.size(), maxBytes);
}

/// What Enter (or the Send button) does with the text in the box.
enum class AiSubmitAction { Ignore, Send, Queue, QueueFull };

/// Only one message waits: a second one stays in the box, so nothing the user typed is replaced.
/// `sendDisabled`: nothing to send or nothing to send it with, whether a reply is coming in or not.
inline AiSubmitAction DecideAiSubmit(bool inFlight, bool sendDisabled, bool hasQueued) {
    if (sendDisabled) {
        return AiSubmitAction::Ignore;
    }
    if (!inFlight) {
        return AiSubmitAction::Send;
    }
    return hasQueued ? AiSubmitAction::QueueFull : AiSubmitAction::Queue;
}

enum class AiQueueStep { Wait, Send, GiveBack };

/// The waiting message, each frame. It is sent only after a complete answer: a reply that was stopped or failed, or a
/// send that would need the user first (`canSend` false), gives the text back instead.
inline AiQueueStep DecideAiQueueStep(bool inFlight, bool lastReplyComplete, bool canSend) {
    if (inFlight) {
        return AiQueueStep::Wait;
    }
    return lastReplyComplete && canSend ? AiQueueStep::Send : AiQueueStep::GiveBack;
}

/// Whether the last row of the conversation is an answer that ran to its end. A stopped or failed reply is kept with
/// a marker AiAssistantController adds; one that failed before any text leaves the user's own message last.
inline bool AiLastReplyComplete(const std::string& lastRole, const std::string& lastContent) {
    return lastRole == "assistant" && !EndsWithAscii(lastContent, kAiCancelledMarker) &&
           !EndsWithAscii(lastContent, kAiInterruptedMarker);
}

/// The waiting message put back in front of what is in the box now.
inline std::string AiJoinQueuedAndTyped(const std::string& queued, const std::string& typed) {
    if (queued.empty() || typed.empty()) {
        return queued + typed;
    }
    return queued + "\n" + typed;
}

/// `spoken` after what is in the box, with a space between two words.
inline std::string AiAppendDictated(const std::string& typed, const std::string& spoken) {
    if (typed.empty() || spoken.empty()) {
        return typed + spoken;
    }
    const auto isSpace = [](char c) { return c == ' ' || c == '\n' || c == '\t' || c == '\r'; };
    const bool gap = isSpace(typed.back()) || isSpace(spoken.front());
    return typed + (gap ? "" : " ") + spoken;
}

/// How long a dictated message waits before it is sent, so that Esc can still stop it.
constexpr double kAiAutoSendDelaySec = 1.5;

enum class AiAutoSendStep { Idle, Waiting, SendNow };

/// The countdown before a dictated message is sent. `frame` is the UI frame of the call.
class AiAutoSendCountdown {
  public:
    void Start(double now, int frame, const std::string& text) {
        if (!text.empty()) {
            Hold(now);
            lastFrame_ = frame;
            text_ = text;
            active_ = true;
        }
    }
    void Cancel() { active_ = false; }
    bool Active() const { return active_; }
    /// The user cannot see the cue now: the full wait starts again.
    void Hold(double now) { fireAt_ = now + kAiAutoSendDelaySec; }
    /// Every frame the cue is shown; after a frame without it (a hidden tab, another page) the full wait starts again.
    /// `text` is what the box holds. A change means the user is editing it: nothing is sent.
    AiAutoSendStep Step(double now, int frame, const std::string& text) {
        if (!active_) {
            return AiAutoSendStep::Idle;
        }
        if (frame - lastFrame_ > 1) {
            Hold(now);
        }
        lastFrame_ = frame;
        if (text != text_) {
            active_ = false;
            return AiAutoSendStep::Idle;
        }
        if (now < fireAt_) {
            return AiAutoSendStep::Waiting;
        }
        active_ = false;
        return AiAutoSendStep::SendNow;
    }

  private:
    bool active_ = false;
    double fireAt_ = 0.0;
    int lastFrame_ = 0;
    std::string text_;
};

} // namespace ai
} // namespace smatchet
