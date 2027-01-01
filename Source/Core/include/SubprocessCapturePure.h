#pragma once

// Pure C++14 helpers used by the platform-specific SubprocessCapture
// implementation: argv quoting, env-block construction, and
// monotonic-clock timeout arithmetic. No platform headers, no I/O —
// every helper is deterministic so the doctest rig can exercise the
// gnarly quoting / env-ordering corner cases without spawning a process.

#include <chrono>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace SubprocessCapturePure {

/// Quote a single argv element so it round-trips through Windows'
/// CommandLineToArgvW parser (the rule set used by CreateProcessW when
/// the caller passes a single command-line buffer rather than an argv
/// vector). Backslashes preceding a literal quote must be doubled per
/// the MSC quoting rules — see MSDN "Parsing C++ command-line arguments"
/// and ParseCmdLineW.
/// Returns the input unchanged when it contains no whitespace, no
/// quote characters (the caller can paste it into a command line
/// verbatim); for a batch file (`forBatch`), only when it is an
/// IsBareBatchArgument (ExecutableSearchPure.h). Otherwise wraps it in double quotes and escapes embedded
/// quotes and the backslash runs that precede them.
std::string QuoteArgvWindows(const std::string& arg, bool forBatch = false);

/// A Windows command line: QuoteArgvWindows(argv0) then each of `args`
/// quoted the same way, space-separated, so argv[0..] round-trip through
/// CommandLineToArgvW in the child. Byte-transparent (UTF-8 or ANSI in,
/// same encoding out).
std::string BuildCommandLineWindows(const std::string& argv0, const std::vector<std::string>& args,
                                    bool forBatch = false);

/// `args` quoted and space-separated, without a program.
std::string BuildArgumentsWindows(const std::vector<std::string>& args, bool forBatch);

/// The parameters that make cmd.exe run the batch file `batchPath` with `arguments`, a line already quoted:
/// `/d /s /v:off /c ""C:\R&D\p4.bat" arguments"`. With /s cmd.exe takes off the outer quotes and nothing else, so the
/// path keeps its own; without them it may split the path at a `&`. /d skips the AutoRun commands of the registry,
/// /v:off keeps `!` plain. `batchPath` comes from BatchPathForCmd, and no value in `arguments` has a character for
/// which HasCmdMetaCharacter is true (ExecutableSearchPure.h).
std::string BuildBatchParametersWindows(const std::string& batchPath, const std::string& arguments);

/// Quote a single argv element per POSIX shell rules using single-quote
/// wrapping. Single quotes are escaped via the `'\''` trick. Used for
/// diagnostic logging on POSIX — the real exec path uses execvp() with
/// a char*[] argv, so quoting there is purely cosmetic for log lines
/// the user pastes back into a shell.
std::string QuoteArgvPosix(const std::string& arg);

/// UTF-8 to UTF-16 for environment entries and argument text: U+FFFD for a byte that is not UTF-8. For the path of a
/// program or a folder use smatchet::win32::Utf8ToWide, which refuses it. Off Windows only tests call it.
std::wstring Utf8ToWide(const std::string& s);

/// Build a Windows CreateProcessW-style env block as a UTF-16 (wide)
/// string of `KEY=VALUE\0KEY=VALUE\0\0` segments, double-null terminated.
/// Caller passes the .data() pointer as the lpEnvironment argument with
/// `CREATE_UNICODE_ENVIRONMENT` set in dwCreationFlags so CreateProcessW
/// interprets the buffer as wide characters. The input KEY / VALUE
/// strings are UTF-8; conversion to UTF-16 happens here so non-ASCII
/// values (Unicode paths, locale-translated user dirs) round-trip
/// without being corrupted as ANSI.
/// Order is preserved (Windows itself does not care, but tests assert
/// it for determinism).
std::wstring BuildEnvBlockWindows(const std::vector<std::pair<std::string, std::string>>& env);

/// Compute milliseconds remaining given a start time and a total
/// timeout budget. Returns 0 when expired, and the caller-supplied
/// totalTimeoutMs when totalTimeoutMs <= 0 (i.e. "no timeout").
int64_t RemainingTimeoutMs(std::chrono::steady_clock::time_point start, int64_t totalTimeoutMs);

/// True if `name` is a parent-environment variable that should NOT be
/// handed to a spawned child (audit synthesis #15 — same-user is in the
/// trust boundary, so this is a proportionate defense-in-depth scrub, not
/// a full allow-list). The match is case-insensitive and substring-based
/// on the well-known secret-bearing tokens (TOKEN, SECRET, PASSWORD, KEY,
/// CREDENTIAL, the `_PAT` Personal-Access-Token suffix, AUTH, SESSION,
/// COOKIE, PRIVATE). PATH / SYSTEMROOT / TEMP / locale / HOME and
/// the P4* / GIT* names without such a word survive. Deliberately a
/// drop-sensitive scrub rather than an allow-list: an allow-list risks
/// silently breaking a tool that relies on an unlisted variable.
/// P4PASSWD (PASSWD) and SSH_AUTH_SOCK (AUTH) do match: a caller whose child
/// logs in with them names them in CaptureOptions::keepSensitiveEnv.
bool IsSensitiveEnvName(const std::string& name);

/// True if the scrub drops `name`: IsSensitiveEnvName, and not one of `keep`
/// (compared without regard to ASCII case, as Windows names are).
bool IsScrubbedEnvName(const std::string& name, const std::vector<std::string>& keep);

/// Filter `parentEnv` (the inherited NAME=VALUE pairs the platform layer
/// enumerated) down to the non-sensitive entries — every name for which
/// IsSensitiveEnvName() is false. Order is preserved. Pure so the doctest
/// rig can pin the policy without enumerating a real process environment.
std::vector<std::pair<std::string, std::string>>
ScrubSensitiveEnv(const std::vector<std::pair<std::string, std::string>>& parentEnv);

} // namespace SubprocessCapturePure
