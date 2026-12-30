#ifndef SMATCHET_ISSUE_TABLE_SERIALIZER_H
#define SMATCHET_ISSUE_TABLE_SERIALIZER_H

#include <string>
#include <vector>

#include "IssueDraft.h"
#include "LocalCacheManager.h"
#include "TrackerFieldSchema.h"

/**
 * Tabular (CSV/TSV) and JSON (de)serialization for issue drafts + cached tickets.
 *
 * - Import: parses text from a file or clipboard into a vector of IssueDraft.
 *   Header row is interpreted as field IDs first; if a column isn't a known
 *   field id, it falls back to the catalog display name (case-insensitive) and
 *   then to a small set of special keys ("project", "issuetype", "parent",
 *   "attachments"). A "key" / "issue key" column sets ExistingIssueKey; bulk
 *   create pipeline then updates that issue instead of POSTing a new one.
 *   JSON import accepts either an array of objects or {"issues": [...]} wrappers.
 *   Per-row errors are collected but do not abort the whole batch.
 *
 * - Export: writes tickets to CSV/TSV/JSON using the provided field ids as
 *   columns. Missing values render as empty strings.
 */
namespace IssueTableSerializer {

enum class Format { Auto, Csv, Tsv, Json };

struct ImportRow {
    IssueDraft Draft;
    int SourceLine = 0;
    std::string Error;
};

struct ImportResult {
    std::vector<ImportRow> Rows;
    Format DetectedFormat = Format::Auto;
    std::string Error;
};

/**
 * Cheap format sniffer: JSON if starts with [ or {, TSV if header contains
 * tabs, CSV otherwise.
 */
Format DetectFormat(const std::string& text);

ImportResult ParseDrafts(const std::string& text, Format fmt, const std::vector<TrackerField>& catalog,
                         const std::string& fallbackProjectKey, const std::string& fallbackIssueTypeId,
                         const std::string& fallbackIssueTypeName);

/**
 * Map a CSV/JSON/Lua column header or loose key to an internal draft key or
 * tracker field id (same rules as CSV/JSON import).
 */
std::string ResolveColumnKey(const std::string& header, const std::vector<TrackerField>& catalog);

/** Apply one resolved key/value to an IssueDraft (project, issuetype, parent, attachments, fields). */
void ApplyKeyValueToDraft(IssueDraft& draft, const std::string& key, const std::string& rawValue);

/** The issue type a script's create table names. */
struct ScriptIssueType {
    std::string Id;
    std::string Name;
    bool Given = false;
};

/** Apply one key of a script's create table to `draft`. The issue type goes to `type` instead: Lua visits the keys in
 * no fixed order, so call ApplyIssueTypeToDraft once after the last key. */
void ApplyScriptCreateKey(IssueDraft& draft, ScriptIssueType& type, const std::string& rawKey, const std::string& value,
                          const std::vector<TrackerField>& catalog);

/** Give `draft` the type the script named, by id, by name or by both. The one it left out is cleared, because the draft
 * starts with another issue's type. A script that named none keeps that type. */
void ApplyIssueTypeToDraft(IssueDraft& draft, const ScriptIssueType& type);

/**
 * Serialize tickets to `fmt`. `fieldIds` = column order; if empty, uses union
 * of keys across all tickets (sorted for stability).
 */
std::string SerializeTickets(const std::vector<CachedTicket>& tickets, const std::vector<std::string>& fieldIds,
                             Format fmt);

} // namespace IssueTableSerializer

#endif
