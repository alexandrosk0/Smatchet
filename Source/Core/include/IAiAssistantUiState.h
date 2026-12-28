#pragma once

// Narrow seam over the `g_ui` chat fields AiAssistantController touches (all on the UI thread,
// inside MainThreadDispatcher posts). Routing through it lets the controller link + run without the
// ImGui-bound UiDrawSession, so the streaming hand-off can run under ThreadSanitizer with a fake
// (docs/plans/active/tsan-imgui-linked-target.md, slice 2b). Accessors return the same mutable
// refs the controller already used, so its cap/flush/trim logic is preserved verbatim.
//
// LIFETIME CONTRACT: a posted lambda may drain AFTER the controller is destroyed (the dispatcher
// tasks hold no controller state), so the production impl must outlive it — bind to the
// process-lifetime GetGlobalAiAssistantUiState() (AiAssistantUiStateAdapter.h), never a member.

#include <cstdint>
#include <string>
#include <vector>

#include "AiTypes.h" // AiMessage, AiProvider

struct TrackerConfig;

struct IAiAssistantUiState {
    virtual ~IAiAssistantUiState() = default;

    virtual std::uint64_t AssistantTurnGen() const = 0;       // stale-callback guard
    virtual bool AssistantHistoryHydrated() const = 0;        // gates persist enqueues
    virtual int AssistantHistoryMaxRows() const = 0;          // cfg value; caller defaults <= 0
    virtual AiProvider AssistantProvider() const = 0;         // the one chosen in Preferences
    virtual const TrackerConfig& AssistantConfig() const = 0; // the settings the panel shows

    /// Increments the turn-gen counter and returns the new value, mirroring
    /// `SmatchetAiAssistantUi.cpp`'s `++d.assistantTurnGen` at the panel Send site. Any
    /// caller that Submit()s a turn MUST bump through here (not read-only AssistantTurnGen())
    /// so the turn's own dispatcher callbacks compare equal against a live gen instead of
    /// being silently dropped as stale (CPP_CODE_AUDIT.md #33 — PromptAi turns were seeded
    /// from an unrelated 1<<32 counter that could never match this one).
    virtual std::uint64_t BumpAssistantTurnGen() = 0;
    /// Rolls back a bump from BumpAssistantTurnGen() when Submit() rejects the turn — mirrors
    /// the panel's `--d.assistantTurnGen` so a later successful Submit still lands on a
    /// monotonically-fresh value.
    virtual void RollbackAssistantTurnGen() = 0;

    virtual std::string& AssistantStreamBuf() = 0;
    virtual std::vector<AiMessage>& AssistantHistory() = 0;
    virtual std::vector<std::int64_t>& AssistantHistoryRowIds() = 0;
    virtual std::string& AssistantLastError() = 0;

    /// The turn whose text is in AssistantStreamBuf(). A newer turn's first chunk finds another turn here and
    /// must not be appended to that turn's text.
    virtual std::uint64_t& AssistantStreamOwner() = 0;

    /// Whether the last turn, of the panel or of a script, ended with a whole reply. False while a turn runs, and after
    /// one that failed, was stopped, was cut off or brought no text. A message waiting in the box is sent only if true.
    virtual bool& AssistantLastTurnComplete() = 0;

    virtual bool AssistantInFlight() const = 0;
    virtual void SetAssistantInFlight(bool inFlight) = 0;
};
