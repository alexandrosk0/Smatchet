#ifndef SMATCHET_PRIVACY_TEXT_REDACTION_H
#define SMATCHET_PRIVACY_TEXT_REDACTION_H

#include <string>

// TextRedaction — keyless, best-effort scrubber for free-text log lines bound
// for an outbound bug report. Unlike BackendAuditTrail::RedactText (which needs
// a key to redact), this scrubs by *shape*: auth headers, secret URL params,
// userinfo in URLs, emails, and long opaque tokens. Pure (hand-written scans,
// no live state) so the phase-2 crash path can reuse it against an on-disk log.
// Every pass is linear in the line length and nothing here throws: the logger
// calls it on each LOG_* line, on whatever thread is logging.
//
// This is a safety net, NOT a guarantee — the bug-report modal's egress preview
// + explicit consent gate is the real safeguard (see log-a-bug-github plan).

namespace smatchet {
namespace privacy {

/// Redact secret-shaped substrings from a single log line:
///  - CR / LF / ESC / ANSI CSI+OSC / C0 control bytes -> space (anti-injection)
///  - `Authorization` followed by `:` or `=`      -> its quoted value, else the rest of the line, is hidden
///  - URL userinfo `scheme://user:pass@host`      -> `scheme://user:<redacted>@host`
///  - a name that ends in `token`, `api_key`, `password`, `passwd`, `pwd`, `secret` or `relay_key`, then `:`, `=`,
///    `:=` or `=>`, then a value: a quoted value, an array or an object is hidden whole; any other value up to a
///    space, a quote or `&` (a `Bearer`, `Basic`, `Digest` or `Token` before it counts as part of it)
///  - emails                                      -> `<redacted-email>`
///  - keys with a known prefix (GitHub, Linear, Plane, Atlassian, `sk-`) -> `<redacted>`
///  - UUID/GUID shape (8-4-4-4-12 hex)            -> `<redacted>`  (Plane tokens)
///  - the user's name in profile paths            -> `[user]`  (RedactUserFolders)
///  - long opaque tokens (>=40 base64url/hex)     -> `<redacted>`, on both sides of a `[user]` inside one
/// The control/ANSI strip runs first so a server-controlled string cannot forge a fake log line (CR/LF) or drive
/// terminal escapes (ANSI). A 40-char lowercase-hex run (git SHA-1) is deliberately preserved so commit hashes
/// survive in the report, unless a secret's name stands right before it.
/// Not recognised: a secret under another name, the words after the first of an unquoted value, JSON that is
/// escaped more than once, and the end of an array or object in which an address and a later `@` look like one URL.
/// Redacting an already-redacted text never shows more. Does not throw: if a pass cannot finish (allocation
/// failure), the whole line comes back as `<redacted>` rather than partly scrubbed.
std::string RedactLogLine(const std::string& line);

/// Apply RedactLogLine to every `\n`-separated line of `text` (line endings
/// preserved). Convenience for whole-blob redaction.
std::string RedactLogText(const std::string& text);

/// Replace the user's name in profile paths with `[user]`, so a text that may be published does not carry it: the
/// folder below `Users` or `home` (`C:\Users\<name>`, `/home/<name>`, also below a share or a mounted drive, but
/// not in a web address), and the folder that holds `AppData` or `.config`. Either slash, any case, also with the
/// doubled backslashes of JSON. The rest of the path stays. A name with a space is only recognised whole when more of
/// the path or a closing quote follows it, and below `Users` or `home` only without `=`, `+`, `,` and `;`.
/// RedactLogLine does this too, so a log line is safe without a second call. Pure; linear in the length. A name
/// elsewhere in the text, or a profile folder with another layout, is not recognised.
std::string RedactUserFolders(const std::string& text);

} // namespace privacy
} // namespace smatchet

#endif // SMATCHET_PRIVACY_TEXT_REDACTION_H
