#pragma once

// Finds a test's own toasts in the history. Once frames run, the background sync and other work add toasts too, so
// a test must not judge the whole history (its size, that it is empty, its last entry).

#include "Ui/SmatchetToast.h"

#include <cstddef>
#include <string>
#include <vector>

namespace toast_ui_test {

inline bool ToastHolds(const ToastHistoryEntry& entry, const std::string& text) {
    return entry.Title.find(text) != std::string::npos || entry.Message.find(text) != std::string::npos;
}

// The newest toast with `text` in its title or message, or null. The pointer is good until the next toast.
inline const ToastHistoryEntry* FindToast(const std::string& text) {
    const std::vector<ToastHistoryEntry>& history = SmatchetToastManager::Instance().History();
    for (std::size_t i = history.size(); i > 0; --i) {
        if (ToastHolds(history[i - 1], text)) {
            return &history[i - 1];
        }
    }
    return nullptr;
}

// The newest toast whose title is exactly `title`, or null. The pointer is good until the next toast.
inline const ToastHistoryEntry* FindToastTitled(const std::string& title) {
    const std::vector<ToastHistoryEntry>& history = SmatchetToastManager::Instance().History();
    for (std::size_t i = history.size(); i > 0; --i) {
        if (history[i - 1].Title == title) {
            return &history[i - 1];
        }
    }
    return nullptr;
}

// How many toasts have `text` in their title or message.
inline std::size_t CountToasts(const std::string& text) {
    std::size_t count = 0;
    for (const ToastHistoryEntry& entry : SmatchetToastManager::Instance().History()) {
        count += ToastHolds(entry, text) ? 1 : 0;
    }
    return count;
}

} // namespace toast_ui_test
