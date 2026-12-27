#ifndef P4_ANNOTATE_H
#define P4_ANNOTATE_H

#include "ConfigManager.h"
#include "OfflineFirstPure.h" // kLookupRetryAfterSeconds — the failed-describe backoff
#include "SmatchetResult.h"

#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

/**
 * Perforce annotate: `p4 annotate` / `describe` / `changes` / `users` through the local `p4`
 * executable (there is no client library). Rules for this header and P4Annotate.cpp:
 *
 * - One spawn site. Every Perforce call goes through P4RunCommand, which consults
 *   cfg.P4RunOverride (the zero-credential test seam, ADR-0009) before its single
 *   SubprocessCapture::Run. Never add a second spawn (another Run, system(), popen) or call p4
 *   from anywhere else; the absolute lint rule `p4-single-spawn` checks both counts.
 * - P4RunCommand blocks for a server round trip: call it from a worker thread, never the UI
 *   thread (it warns through UiThreadAffinity when it is).
 * - Failures stay visible. A failed spawn or non-zero exit becomes an Error / Err built with
 *   FormatP4CommandError (P4ErrorUtil.h), which keeps p4's own stderr so the user can fix the
 *   login, workspace or depot path. Never swallow it.
 * - Describe through the cache. Changelist details come from P4ChangelistDescribeCache
 *   (thread-safe, bounded LRU), never from a `p4 describe` per annotated line. A failure other
 *   than "no such changelist" is retried after kLookupRetryAfterSeconds, never cached as final.
 * - P4LineAnnotate::Approximate marks a line answered by the `p4 changes -m 1` fallback, and
 *   LineSnippet is export context (Jira comment, AI). How the views render both:
 *   Source/Core/src/Ui/AGENTS.md § Annotate views and syntax highlight
 * - A new annotate field goes in P4LineAnnotate / P4AnnotatedLine / P4ChangelistDetails and is
 *   filled in the matching parse step (the pure helpers in P4AnnotateParse.h).
 *
 * Tests: the pure parsers in tests/Core/P4AnnotateParse.test.cpp; zero-credential end-to-end
 * runs install tests/support/FakeP4Runner.h on AnnotateAnalysisConfig::P4RunOverride with the
 * fixtures in tests/fixtures/p4/ (tests/Core/P4AnnotateE2E.test.cpp, P4DescribeCacheE2E.test.cpp).
 * Production leaves P4RunOverride empty. Before calling a change done, also run it against a real
 * depot file: login and workspace-mapping problems only show against a live server.
 */

struct P4LineAnnotate {
    std::string Changelist;
    std::string User;
    std::string Date;
    bool Approximate = false;
    std::string Error;
    /** Source line text from annotate when available (for Jira comment / AI export). */
    std::string LineSnippet;
};

struct P4AnnotatedLine {
    int SourceLine = 0;
    std::string Changelist;
    std::string User;
    /** Filled after annotate via `p4 describe` cache (YYYY/MM/DD when parseable). */
    std::string Date;
    std::string Code;
};

struct P4ChangelistDetails {
    std::string Author;
    /** Parsed from describe header (e.g. change date string). */
    std::string Date;
    std::string Description;
    bool Loaded = false;
    std::string Error;
};

/** One submitted changelist from `p4 changes -u <user>` (summary line, not full describe). */
struct P4ChangeSummary {
    std::string Changelist;
    /** As printed by p4: YYYY/MM/DD. */
    std::string Date;
    /** Domain/client stripped (`alice@ws` -> `alice`). */
    std::string User;
    /** Truncated single-quote description from the changes line. */
    std::string Description;
};

/** Set to true (from any thread) to stop a p4 call: one not started yet never starts, a running one is killed. */
using P4CancelFlag = std::shared_ptr<std::atomic<bool>>;

/**
 * Run `p4` with given arguments (executable from config). Uses process environment (P4PORT, etc.).
 * Returns false if spawn fails or `cancel` is set; stderr may contain p4 messages.
 * `timeoutMs` > 0 gives up sooner than the configured P4ProcessTimeoutMs, never later.
 */
bool P4RunCommand(const AnnotateAnalysisConfig& cfg, const std::vector<std::string>& args, int& outExitCode,
                  std::string& outStdout, std::string& outStderr, int timeoutMs = 0,
                  const P4CancelFlag& cancel = P4CancelFlag());

/** What the Preferences p4 / p4vc path row says about the configured executable (INPUT_UX_AUDIT #82). */
struct P4ExecutableCheck {
    bool Ok = false;
    bool FileFound = false; // the path names an existing file, whether or not it runs
    std::string Message;    // "" = nothing to say (an empty p4vc path)
};

/// How long the `p4 -V` of an executable check may run: a file named p4 that hangs must not hold the row (and exit).
constexpr int kP4VersionProbeTimeoutMs = 10000;

/**
 * Check an executable path from Preferences: a path with a directory part must name an existing file, and
 * with `runVersion` the program is run as `p4 -V` through P4RunCommand (so the P4RunOverride test seam
 * answers in tests) and must print its "Rev." line. An empty path means the default "p4" on PATH when
 * `runVersion`, and nothing to check otherwise. `p4 -V` is stopped after `probeTimeoutMs`. Worker thread only: it stats
 * the file and spawns p4.
 */
P4ExecutableCheck CheckP4Executable(const AnnotateAnalysisConfig& cfg, const std::string& path, bool runVersion,
                                    int probeTimeoutMs = kP4VersionProbeTimeoutMs);

/** Annotate a single 1-based source line; may set Approximate on fallback. */
P4LineAnnotate P4AnnotateLine(const AnnotateAnalysisConfig& cfg, const std::string& depotOrPath, int oneBasedLine,
                              const std::string& atChangelist, const P4CancelFlag& cancel = P4CancelFlag());

/**
 * Full file annotate for detail view (1-based line indices in output).
 * Ok(rows) on success — an empty vector is a valid success (empty file);
 * Err(reason) on an empty path, spawn failure, or non-zero p4 exit.
 */
Result<std::vector<P4AnnotatedLine>> P4AnnotateFile(const AnnotateAnalysisConfig& cfg, const std::string& depotOrPath,
                                                    const std::string& atChangelist,
                                                    const P4CancelFlag& cancel = P4CancelFlag());

/**
 * Oldest submitted changelist whose submit time falls on [year/month/day, next day),
 * via `p4 changes -r -m 1 -s submitted //...@yyyy/mm/dd,yyyy/mm/dd`. Uses the server's
 * calendar interpretation for the date range (same as other Perforce date rev specs).
 * Ok(changelist) on success; Err(reason) on a bad date, spawn/exit failure, or no match.
 */
Result<std::string> P4FirstSubmittedChangelistOnCalendarDay(const AnnotateAnalysisConfig& cfg, int year, int month,
                                                            int day, const P4CancelFlag& cancel = P4CancelFlag());

/**
 * Most recent submitted changelists by a user, newest first, via
 * `p4 changes -u <user> -m <maxN> -s submitted`. Blocking (call off the UI thread).
 * Err(reason) on spawn/exit failure; Ok with an empty vector means the user has no
 * visible submitted changes.
 */
Result<std::vector<P4ChangeSummary>> P4ChangesForUser(const AnnotateAnalysisConfig& cfg, const std::string& p4User,
                                                      int maxN, const P4CancelFlag& cancel = P4CancelFlag());

/**
 * Resolve a Perforce login from an email by matching the `<email>` column of
 * `p4 users` (case-insensitive). The p4 login often differs from the email
 * local-part (e.g. login "alexk" for "alexkonstantonis@gmail.com"), so the naive
 * local-part strip in Vcs::P4UserFromEmail misses real changes. Returns the login
 * on a match, or "" if the email is empty, p4 fails, or no user matches. Blocking
 * (call off the UI thread).
 */
std::string P4UserForEmail(const AnnotateAnalysisConfig& cfg, const std::string& email,
                           const P4CancelFlag& cancel = P4CancelFlag());

/** LRU-ish cache for `p4 describe -s` (bounded by maxEntries). Thread-safe. A describe that failed for any
 *  reason but "no such changelist" is answered from the cache only for `failureRetryAfter`; the next lookup
 *  after that runs p4 again, so a server that was unreachable is asked again once it may be back. */
class P4ChangelistDescribeCache {
  public:
    explicit P4ChangelistDescribeCache(
        int maxEntries = 512,
        std::chrono::seconds failureRetryAfter = std::chrono::seconds(smatchet::offline::kLookupRetryAfterSeconds));

    /** Returns cached or empty with Loaded=false if missing; caller may call Store. */
    P4ChangelistDetails Get(const std::string& changelist) const;

    /** Remember `d` for good (no retry). */
    void Store(const std::string& changelist, P4ChangelistDetails d);

    /** Fetch via p4 describe -s if not cached, or if a remembered failure's backoff has passed (blocking). An
     *  answer that is missing only because `cancel` was set is not remembered. */
    P4ChangelistDetails GetOrFetch(const AnnotateAnalysisConfig& cfg, const std::string& changelist,
                                   const P4CancelFlag& cancel = P4CancelFlag());

  private:
    using Clock = std::chrono::steady_clock;
    struct Entry {
        P4ChangelistDetails Details;
        bool Final = true; ///< false: a failure that may be retried once RetryAfter passes
        Clock::time_point RetryAfter{};
    };
    void StoreEntry(const std::string& changelist, Entry entry);
    void Touch(const std::string& cl);
    void EvictIfNeeded();

    int maxEntries_;
    std::chrono::seconds failureRetryAfter_;
    mutable std::mutex mutex_;
    std::unordered_map<std::string, Entry> map_;
    std::vector<std::string> lru_;
};

#endif
