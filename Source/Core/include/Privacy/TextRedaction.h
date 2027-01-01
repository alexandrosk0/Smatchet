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
///  - the user's name in profile paths            -> `[user]`  (RedactUserFolders)
///  - `Authorization: Bearer/Basic <tok>`        -> `Authorization: <redacted>`
///  - URL params `token|api_key|access_token|password|secret=<v>` -> `=<redacted>`
///  - URL userinfo `scheme://user:pass@host`      -> `scheme://user:<redacted>@host`
///  - emails                                      -> `<redacted-email>`
///  - UUID/GUID shape (8-4-4-4-12 hex)            -> `<redacted>`  (Plane tokens)
///  - long opaque tokens (>=40 base64url/hex)     -> `<redacted>`, on both sides of a `[user]` inside one
/// The control/ANSI strip runs first so a server-controlled string cannot forge a
/// fake log line (CR/LF) or drive terminal escapes (ANSI), and cannot hide a secret
/// byte mid-token to evade the shape matchers. A 40-char lowercase-hex run (git
/// SHA-1) is deliberately preserved so commit hashes survive in the report.
/// Idempotent on already-redacted text. Does not throw: if a pass cannot
/// finish (allocation failure), the whole line comes back as `<redacted>`
/// rather than partly scrubbed.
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
