#pragma once

// The worklog dialog's recently used durations and descriptions, one list of each per tracker site.

#include <string>

namespace TicketFieldEditorWorklog {

/// Remembers what a worklog that was sent or queued used. UI thread.
void RememberWorklogValues(const std::string& backendKey, const std::string& timeSpent, const std::string& description);

/// One row (wrapping) of buttons for the recent durations / descriptions of `backendKey`; draws nothing when there are
/// none. True when one was picked: `outPicked` is then its whole text.
bool DrawRecentTimes(const std::string& backendKey, std::string& outPicked);
bool DrawRecentDescriptions(const std::string& backendKey, std::string& outPicked);

} // namespace TicketFieldEditorWorklog
