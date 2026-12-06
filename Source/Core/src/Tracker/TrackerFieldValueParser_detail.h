#pragma once

// Private to the TrackerFieldValueParser*.cpp companion TUs: the file-local helpers that more than one
// of the split translation units need. Everything else the parser exposes is in the public
// Tracker/TrackerFieldValueParser.h; do not include this header from outside this directory.

#include <nlohmann/json_fwd.hpp>

#include <sstream>
#include <string>

/** Drop trailing zeros (and a dangling '.') from a plain decimal; scientific notation is left alone. */
std::string TrimTrailingZeros(const std::string& number);

/** Serialize a server-controlled value; a value nested past the ADF depth cap yields a bounded marker
 *  instead of recursing the serializer (Pillar 3). */
std::string SafeJsonDump(const nlohmann::json& v);

/** Depth-capped ADF text walk shared by the comment path and the object-value normalizer. */
void ExtractAdfTextToStream(const nlohmann::json& node, std::ostringstream& out, int depth = 0);

/** True when `o` carries any Jira timetracking key (original/remaining estimate, time spent). */
bool JsonLooksLikeJiraTimetracking(const nlohmann::json& o);
