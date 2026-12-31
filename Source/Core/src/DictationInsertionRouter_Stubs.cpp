// No-op implementation of DictationInsertionRouter. Compiled when
// SMATCHET_WITH_WHISPER=OFF (the OFF branch of the source-list conditional in
// the root CMakeLists.txt). Mirrors the AppController_LuaStubs.cpp discipline:
// same exported symbols as the real TU, so call sites under SmatchetUI /
// SmatchetAiAssistantUi / TicketFieldEditor / SmatchetCommandPaletteUi need
// no per-callsite SMATCHET_WITH_WHISPER ifdefs.
//
// Drift between this stubs TU and DictationInsertionRouter_Whisper.cpp is
// caught at CI link time by the build-windows-no-whisper job in
// .github/workflows/build-and-test.yml — same regression-prevention shape as
// the existing Lua bindings / stubs gate.

#include "DictationInsertionRouter.h"

#include <cstddef>
#include <string>

DictationInsertionRouter g_dictationRouter;

DictationInsertionRouter::DictationInsertionRouter() = default;
DictationInsertionRouter::~DictationInsertionRouter() = default;

void DictationInsertionRouter::RegisterInputText(char* /*buf*/, std::size_t /*cap*/, int* /*cursor*/) {}

void DictationInsertionRouter::UnregisterInputText(char* /*buf*/) {}

void DictationInsertionRouter::Insert(const std::string& /*text*/) {}

bool DictationInsertionRouter::IsRecording() const { return false; }

void DictationInsertionRouter::SetRecording(bool /*active*/) {
    // No-op in stub mode — drift between this TU and the real one is caught at
    // CI link time by the build-windows-no-whisper job. Mirrors the symbol
    // surface so call sites under SmatchetWhisperOverlayUi / WhisperPlugin
    // need no per-callsite SMATCHET_WITH_WHISPER guards on the setter.
}

void DictationInsertionRouter::RequestDiscard() {}

void DictationInsertionRouter::SetDiscardCallback(std::function<void()> /*cb*/) {}

void DictationInsertionRouter::SetRecordingLatched(bool /*latched*/) {}

bool DictationInsertionRouter::IsRecordingLatched() const { return false; }

void DictationInsertionRouter::SetUnclaimedTextCallback(std::function<void(const std::string&)> /*cb*/) {}

bool DictationInsertionRouter::TakeDiscardRequest() { return false; }

void DictationInsertionRouter::ClearDiscardRequest() {}

bool DictationInsertionRouter::IsTranscribing() const { return false; }

void DictationInsertionRouter::SetTranscribing(bool /*active*/) {}

void DictationInsertionRouter::SetLastPeakAmplitude(float /*peak0to1*/) {}

float DictationInsertionRouter::GetLastPeakAmplitude() const { return 0.0f; }

void DictationInsertionRouter::InsertIntoFocusedInputText(const std::string& /*text*/) {}

void DictationInsertionRouter::InsertIntoFocusedInputText(const std::string& /*text*/, unsigned int /*activeId*/,
                                                          bool /*mayAutoSend*/) {}

void DictationInsertionRouter::RegisterInputTextWithItemId(char* /*buf*/, std::size_t /*cap*/, int* /*cursor*/,
                                                           unsigned int /*itemId*/, int /*drawnFrame*/) {}

void DictationInsertionRouter::DropFieldsNotDrawnSince(int /*frame*/) {}

void DictationInsertionRouter::SetInputTextSelection(const char* /*buf*/, int /*selStart*/, int /*selEnd*/) {}

int DictationInsertionRouter::ConsumedReloadCaret() const { return 0; }

bool DictationInsertionRouter::LastInsertEndedTheText() const { return false; }

bool DictationInsertionRouter::SendIfDictationEndedTheMessage(const std::string& /*text*/, bool /*enabled*/) {
    return false;
}

void DictationInsertionRouter::RegisterStringTarget(unsigned int /*itemId*/, bool /*ownsKeyboard*/,
                                                    int /*drawnFrame*/) {}

void DictationInsertionRouter::UnregisterStringTarget(unsigned int /*itemId*/) {}

std::string DictationInsertionRouter::TakeStringTargetText(unsigned int /*itemId*/) { return std::string(); }

std::size_t DictationInsertionRouter::RegisteredCountForTest() const { return 0; }

void DictationInsertionRouter::RegisterAiAssistantInputText(char* /*buf*/, std::size_t /*cap*/, int* /*cursor*/) {
    // Same no-op rationale as RegisterInputText — drift between this TU and
    // the real impl is caught at CI link time by build-windows-no-whisper.
}

bool DictationInsertionRouter::IsFocusedTargetAiAssistant(unsigned int /*activeId*/) const { return false; }

void DictationInsertionRouter::SetAiAssistantSendCallback(std::function<void()> /*cb*/) {}

void DictationInsertionRouter::TriggerAiAssistantSend() {}

unsigned int DictationInsertionRouter::ConsumePendingReloadItemId() {
    // No-op in stub mode — no live ImGui state to reload.
    return 0u;
}

unsigned int DictationInsertionRouter::TakeLastConsumedReloadItemIdForTest() { return 0u; }
