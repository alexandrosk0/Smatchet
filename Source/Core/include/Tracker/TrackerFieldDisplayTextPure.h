#pragma once

// TrackerFieldDisplayTextPure: from a field's displayed text back to the values its editor submits. The offline
// conflict dialog resolves to text ("Red, Blue", "In Review"), while BuildFieldPayload takes one string per value and,
// on most fields, an option id. No HTTP, SQLite or ImGui.

#include "SmatchetResult.h"
#include "Tracker/TrackerFieldSchema.h"

#include <nlohmann/json.hpp>

#include <string>
#include <vector>

namespace tracker_field_text {

/// How a tracker refers to an option, a user or a label in a field update.
enum class ChoiceRef : unsigned char {
    NameAllowed, ///< Jira, GitHub: some fields also take the displayed name
    IdOnly,      ///< Plane, Linear: only a record id, so a name the catalog cannot map is never sent
};

/// The values to hand to BuildFieldPayload for `text`, the form the grid shows `field` in. A multi-value field gives
/// one entry per value (none when `text` is blank), split at commas unless the comma is part of an option's name.
/// Option names become ids, and a cascading "parent > child" its encoded selection. A field without choices gives
/// `text` as it is. Err, with the reason, when a value cannot be mapped to something the tracker takes, when options
/// with different ids share its name, or when the commas can be read in more than one way. A blank text clears: no
/// values for a choice, an empty text elsewhere.
Result<std::vector<std::string>> ValuesFromText(const TrackerField& field, const std::string& text, ChoiceRef ref);

/// True when an edit queued as `queued` (the value under the field's own key) takes a plain text in its place, for a
/// field whose catalog entry is not loaded: only a string that is not itself a record id or a date.
bool IsPlainTextValue(const nlohmann::json& queued);

} // namespace tracker_field_text
