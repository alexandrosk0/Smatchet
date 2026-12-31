#ifndef SMATCHET_P4_ANNOTATE_PARSE_H
#define SMATCHET_P4_ANNOTATE_PARSE_H

#include "P4Annotate.h"

#include <cstddef>
#include <string>
#include <vector>

/**
 * Pure-logic parsers lifted from P4Annotate.cpp's anonymous namespace so they can be unit-tested
 * without spawning `p4`. No process spawn, no I/O, no network, no SQLite. Each parser is a single
 * forward scan: its time is linear in the input and its stack use does not depend on it, however
 * long a line the server sends. In a `changes` or `describe` header, a changelist number, a
 * `user@client` or a date of more than 256 bytes is not taken as one (the header does not match), and
 * free text is cut to a bounded length. The fields of an annotate line come from its first 4096 bytes.
 *
 * Owner: `p4-annotate` subsystem. Test surface: tests/Core/P4AnnotateParse.test.cpp and
 * tests/Core/P4AnnotateParseScan.test.cpp.
 */
namespace P4AnnotateParse {

/**
 * Split a `p4`-tool stdout blob into per-line strings. Trims trailing CR/LF and surrounding
 * ASCII whitespace via `TrimCopy`. Handles both LF and CRLF line endings (the CR is consumed
 * by trim, not the splitter). Preserves empty lines from consecutive newlines as trimmed-empty
 * entries. Trailing-newline-absent input still emits the final partial line.
 */
std::vector<std::string> SplitLines(const std::string& s);

/**
 * Split `p4 annotate` stdout into lines, dropping only the line ending (LF or CRLF): the rest is the user's source
 * text, whose indentation matters. Use SplitLines for output whose edge whitespace means nothing.
 */
std::vector<std::string> SplitAnnotateLines(const std::string& s);

/**
 * Strip a trailing `@domain` suffix from a Perforce user identifier in-place. `alice@corp.io`
 * becomes `alice`. No `@` is a no-op. Empty input is a no-op.
 */
void StripP4UserDomain(std::string& user);

/**
 * Parse `p4 annotate` text lines. Observed formats:
 * - rev user: code
 * - rev: user YYYY/MM/DD code   (common with -c -u on some servers)
 * - rev user YYYY/MM/DD code
 * - rev: code
 *
 * `outCode` is the source line as it is in the file: one separator character is taken off, its indentation stays.
 * Output strings are cleared up-front so a partial / failed match never leaks earlier state.
 * `outCode` defaults to the raw line when no format matches and the function returns false.
 * Returns true when one of the four formats matched.
 */
bool ParseAnnotateTextLine(const std::string& line, std::string& outCl, std::string& outUser, std::string& outAnnotDate,
                           std::string& outCode);

/**
 * Parse the header line of `p4 changes -m 1` output to extract the latest changelist + user.
 * Format: `Change <N> on <date> by <user@client> ...`. Returns a `P4LineAnnotate` with the
 * fields populated and `Approximate = true`. On parse miss the returned annotate carries
 * `Error` set to `stderrText` (if non-empty) or `"p4 changes produced no match"`.
 *
 * Empty input → no match → `Error` populated, no UB.
 */
P4LineAnnotate ParseLatestChangeFromChangesOutput(const std::string& stdoutText, const std::string& stderrText);

/**
 * Parse multi-line `p4 changes -u <user>` stdout into per-change summaries. Expected line shape:
 * `Change <N> on <YYYY/MM/DD> by <user@client> '<truncated desc>'`. Lines that do not match are
 * skipped (p4 may interleave info lines). User has the `@client` suffix stripped; the description
 * is the content between the outermost single quotes (may be empty; trailing quote optional on
 * truncated output), cut to 2000 bytes with "..." when longer. Order preserved (p4 emits newest first).
 */
std::vector<P4ChangeSummary> ParseChangesForUserOutput(const std::string& stdoutText);

/**
 * Read author and date from `p4 describe -s` stdout. Two header shapes, looked for in this order, each
 * anywhere in the text (the first place it occurs wins):
 * - `Change <N> by <user@client> on <rest of line>`: the date is that rest, trimmed, and cut to 256 bytes
 *   with "..." when longer
 * - `Change <N> on <date> by <user@client>`
 * The author has its `@client` suffix stripped. Returns false, leaving both outputs untouched, when
 * neither shape occurs.
 */
bool ParseDescribeHeader(const std::string& describeStdout, std::string& outAuthor, std::string& outDate);

/**
 * Resolve a Perforce login from `p4 users` stdout by matching the `<email>` column
 * (case-insensitive, ASCII). Expected line shape: `login <email> (FullName) accessed
 * YYYY/MM/DD`. Returns the login of the first line whose bracketed email equals
 * `email` (both trimmed); "" if `email` is empty or no line matches. Pure; no I/O.
 */
std::string ParseP4UserLoginForEmail(const std::string& usersStdout, const std::string& email);

/**
 * First Perforce-changelist-looking number in free text: a maximal run of ASCII digits at
 * least 6 long whose preceding char is not [A-Za-z0-9_-] (so the digit tail of an issue key
 * like "PROJ-123456" is not misread as a CL). `Cl` is "" when nothing matched; offsets are
 * byte positions with `End` one past the last digit (Start == End on no match). Pure; no I/O.
 */
struct P4ClScanMatch {
    std::string Cl;
    std::size_t Start = 0;
    std::size_t End = 0;
};
P4ClScanMatch FindFirstChangelistInText(const std::string& text);

/**
 * True when p4 answered that the changelist does not exist ("Change 99999 unknown.", "no such
 * changelist", "Invalid changelist number"), in either stream, ignoring ASCII case. That answer is
 * final; any other failure (server unreachable, timeout, login expired) may succeed later. Pure.
 */
bool IsChangelistUnknownAnswer(const std::string& p4Stderr, const std::string& p4Stdout);

} // namespace P4AnnotateParse

#endif
