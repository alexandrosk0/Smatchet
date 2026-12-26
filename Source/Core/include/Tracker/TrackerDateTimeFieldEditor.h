#pragma once

#include "LocalCacheManager.h"
#include "SpreadsheetState.h"
#include "TrackerFieldSchema.h"
#include <functional>
#include <string>
#include <vector>

namespace TrackerDateTimeFieldEditor {

bool IsTrackerDateTimePickerField(const TrackerField& field);

using QueueDateTimeEditFn =
    std::function<void(const std::string& issueId, const TrackerField& field, const std::vector<std::string>& values)>;

void RenderDateTimeFieldEditor(const CachedTicket& ticket, const TrackerField& field, const std::string& currentValue,
                               SpreadsheetState& state, const QueueDateTimeEditFn& queueEdit,
                               const std::string& dateFormatOption = {}, int thresholdDays = 0,
                               bool singleClickToEdit = true);

/// A date (and time) field with a calendar button. Returns true when `ioValue` changed. With `outRefused`, typed text
/// that does not read as a date stays in the field when the caret leaves it, with the reason under it (hidden
/// while a popup is open or another item is in use), and `*outRefused` is true while the field holds such text: the
/// caller must not act on `ioValue` then. Without it the field goes back to its value and a toast says why.
bool RenderGenericDatePicker(const char* label, std::string& ioValue, bool isDateTime, float totalWidth = 340.0f,
                             bool* outRefused = nullptr);

/// What the user did in DrawFullDateTimePicker this frame.
enum class FullPickerOutcome { None, Apply, Clear, Cancel };

/// The body of the grid cell's own date / date-time editor (typed date, calendar, time of day, Apply / Clear / Cancel),
/// drawn inside the caller's window so another editor can offer the same input. `seedValue` is the value the picker
/// starts on (the empty string starts on today); pass `restart` on the first frame of each session. On Apply
/// `outValue` is the date (or date-time) in the form trackers store it. One picker is open at a time. `allowClear`
/// false takes the Clear button off, for a field that must keep a value.
FullPickerOutcome DrawFullDateTimePicker(const std::string& seedValue, bool isDateTime, bool restart,
                                         std::string& outValue, bool allowClear = true);

} // namespace TrackerDateTimeFieldEditor
