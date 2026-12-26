#pragma once

// How often the user was told why a dictation ended, read from the toast history.

#include "SmatchetLocalization.h"
#include "Ui/SmatchetToast.h"
#include "WhisperConsentGate.h"

#include <string>

namespace dictation_ui_test {

inline int NoticeCount(smatchet::whisper::feedback::DictationFailure kind) {
    const auto copy = smatchet::whisper::feedback::CopyFor(kind);
    const std::string body = SmatchetLocalization::T(copy.bodyKey, copy.bodyFallback);
    int count = 0;
    for (const ToastHistoryEntry& entry : SmatchetToastManager::Instance().History()) {
        count += entry.Message == body ? 1 : 0;
    }
    return count;
}

} // namespace dictation_ui_test
