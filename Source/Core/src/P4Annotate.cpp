#include "P4Annotate.h"
#include "TunableLimits.h"
#include "Logger.h"
#include "UiThreadAffinity.h"
#include "P4AnnotateParse.h"
#include "P4ArgumentPure.h"
#include "P4ErrorUtil.h"
#include "StringUtil.h"
#include "SubprocessCapture.h"
#include "Tracker/TrackerInputNormalisePure.h"

#include <ghc/filesystem.hpp>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <sstream>
#include <regex>

namespace {

constexpr size_t kP4LogMaxStderr = 2048;
constexpr size_t kP4LogMaxStdoutTrace = 8192;

} // namespace

using P4AnnotateParse::ParseAnnotateTextLine;
using P4AnnotateParse::ParseLatestChangeFromChangesOutput;
using P4AnnotateParse::SplitAnnotateLines;
using P4AnnotateParse::StripP4UserDomain;

bool P4RunCommand(const AnnotateAnalysisConfig& cfg, const std::vector<std::string>& args, int& outExitCode,
                  std::string& outStdout, std::string& outStderr, int timeoutMs, const P4CancelFlag& cancel) {
    outExitCode = -1;
    outStdout.clear();
    outStderr.clear();
    if (cancel && cancel->load()) {
        LOG_DEBUG("P4: not run, cancelled args=%s", JoinStrings(args, " ").c_str());
        return false;
    }
    // Runner-seam override (slice 3 of autonomous-debugging-no-creds). When a test
    // installs cfg.P4RunOverride, it short-circuits the real spawn path — the lambda
    // returns canned exit code + stdout + stderr from a fixture. Production behaviour
    // preserved when the override is empty (fall through to SubprocessCapture::Run).
    if (cfg.P4RunOverride) {
        const bool ok = cfg.P4RunOverride(args, outExitCode, outStdout, outStderr);
        LOG_DEBUG("P4: ran via P4RunOverride args=%s exit=%d ok=%d", JoinStrings(args, " ").c_str(), outExitCode,
                  static_cast<int>(ok));
        return ok;
    }
    // Pillar-2 gate (close-gate-gaps Slice 1a): the real p4 subprocess spawn is a blocking
    // server round-trip — must not run on the UI render thread (#761). Placed after the
    // P4RunOverride short-circuit so the test seam (non-blocking) never trips it. Warn-only.
    UiThreadAffinity::WarnIfOnUiThread("P4RunCommand (p4 subprocess spawn)");
    const std::string exe = cfg.P4Executable.empty() ? "p4" : cfg.P4Executable;
    LOG_INFO("P4: spawn exe=\"%s\" args: %s", exe.c_str(), JoinStrings(args, " ").c_str());

    SubprocessCapture::CaptureOptions opts;
    opts.argv0 = exe;
    opts.args = args;
    const smatchet::limits::LimitsConfig lim = smatchet::limits::Get();
    opts.timeoutMs = timeoutMs > 0 ? (std::min)(timeoutMs, lim.P4ProcessTimeoutMs) : lim.P4ProcessTimeoutMs;
    opts.cancelToken = cancel;
    // Don't hand p4 the parent's secret-bearing env vars (GH_TOKEN, API keys, tracker PATs, etc.; audit #15).
    // P4PORT / P4USER / P4CLIENT / P4CONFIG, PATH, locale and HOME have harmless names and survive the scrub. The
    // two it would drop are p4's own way to log in: the password or ticket in P4PASSWD, and the key agent of a
    // connection through ssh (P4PORT=rsh:ssh ...). They are kept for this child only (#3155).
    opts.scrubSensitiveEnv = true;
    opts.keepSensitiveEnv = {"P4PASSWD", "SSH_AUTH_SOCK"};
    // Per-stream cap for both stdout and stderr (historical default 4 MB, now P4CaptureMaxMiB).
    const std::size_t captureBytesMax = smatchet::limits::MiB(lim.P4CaptureMaxMiB);
    opts.stdoutByteCap = captureBytesMax;
    opts.stderrByteCap = captureBytesMax;
    Result<SubprocessCapture::CaptureResult> capResult = SubprocessCapture::Run(opts);
    if (!capResult.has_value()) {
        LOG_ERROR("P4: spawn failed: %s", capResult.error().c_str());
        return false;
    }
    SubprocessCapture::CaptureResult cap = std::move(capResult.value());
    if (cap.cancelled) {
        LOG_INFO("P4: cancelled after %lld ms", static_cast<long long>(cap.durationMs));
        return false;
    }
    outExitCode = cap.exitCode;
    outStdout = std::move(cap.stdoutText);
    outStderr = std::move(cap.stderrText);
    if (cap.timedOut && outStderr.empty()) {
        outStderr = "p4 process timed out";
    }
    if (cap.stdoutCapped || cap.stderrCapped) {
        LOG_WARN("P4: output capture capped at %zu bytes per stream", captureBytesMax);
    }
    LOG_INFO("P4: completed exit=%d duration=%lld ms", outExitCode, static_cast<long long>(cap.durationMs));
    if (outExitCode != 0 && !outStderr.empty()) {
        LOG_WARN("P4: stderr: %s", TruncateForLog(outStderr, kP4LogMaxStderr).c_str());
    } else if (outExitCode != 0) {
        LOG_WARN("P4: non-zero exit=%d with empty stderr", outExitCode);
    }
    if (Logger::Instance().GetLogP4Io() && Logger::Instance().ShouldLog(LogLevel::Trace) && !outStdout.empty()) {
        LOG_TRACE("P4: stdout: %s", TruncateForLog(outStdout, kP4LogMaxStdoutTrace).c_str());
    }
    return true;
}

P4ExecutableCheck CheckP4Executable(const AnnotateAnalysisConfig& cfg, const std::string& path, bool runVersion,
                                    int probeTimeoutMs) {
    P4ExecutableCheck r;
    const std::string exe = path.empty() && runVersion ? std::string("p4") : path;
    if (exe.empty()) {
        r.Ok = true;
        return r;
    }
    if (TrackerInputNormalise::PathHasDirectoryPart(exe)) {
        std::error_code ec;
        if (!ghc::filesystem::is_regular_file(ghc::filesystem::path(exe), ec)) {
            r.Message = "File not found: " + exe;
            return r;
        }
        r.FileFound = true;
    } else if (!runVersion) {
        r.Ok = true; // a bare name is looked up on PATH when it is used
        return r;
    }
    // Only a file named p4 is run: p4v / p4vc picked or typed by mistake (they sit next to p4.exe) can open a GUI
    // and hold the worker until the p4 timeout.
    const std::string stem = ghc::filesystem::path(exe).stem().string();
    if (!runVersion || (stem != "p4" && stem != "P4")) {
        r.Ok = true;
        if (TrackerInputNormalise::PathHasDirectoryPart(exe)) {
            r.Message = "Found."; // a bare name is not looked up here, so there is nothing to report
        }
        return r;
    }
    AnnotateAnalysisConfig probeCfg = cfg;
    probeCfg.P4Executable = exe;
    int code = -1;
    std::string out;
    std::string err;
    if (!P4RunCommand(probeCfg, {"-V"}, code, out, err, probeTimeoutMs)) {
        r.Message = "p4 did not run: could not start " + exe;
        return r;
    }
    const std::string rev = TrackerInputNormalise::P4VersionLine(out);
    if (code != 0 || rev.empty()) {
        std::string why = err.substr(0, err.find('\n'));
        if (why.empty()) {
            why = rev.empty() && code == 0 ? std::string("it did not print a p4 version")
                                           : "exit code " + std::to_string(code);
        }
        r.Message = "p4 did not run: " + why;
        return r;
    }
    r.Ok = true;
    r.Message = "p4 found: " + rev;
    return r;
}

static const char kUnsafeP4Path[] = "p4 was not run: this is not a file path";

/// `path`, at `changelist` when one is given and the path names no revision itself.
static std::string PathAtChangelist(const std::string& path, const std::string& changelist) {
    return changelist.empty() || path.find_first_of("@#") != std::string::npos ? path : path + "@" + changelist;
}

P4LineAnnotate P4AnnotateLine(const AnnotateAnalysisConfig& cfg, const std::string& depotOrPath, int oneBasedLine,
                              const std::string& atChangelist, const P4CancelFlag& cancel) {
    P4LineAnnotate result;
    if (depotOrPath.empty() || oneBasedLine <= 0) {
        result.Error = "invalid path or line";
        LOG_WARN("P4AnnotateLine: invalid input (empty path or line<=0) line=%d", oneBasedLine);
        return result;
    }

    const std::string pathArg = PathAtChangelist(depotOrPath, atChangelist);
    if (!smatchet::p4arg::IsSafeP4Argument(pathArg)) {
        result.Error = kUnsafeP4Path;
        LOG_WARN("P4AnnotateLine: refused a path that p4 would read as an option or that holds control characters");
        return result;
    }
    LOG_DEBUG("P4AnnotateLine: pathArg=%s line=%d atCl=%s", pathArg.c_str(), oneBasedLine, atChangelist.c_str());
    const std::vector<std::string> args = {"annotate", "-u", "-c", "-q", pathArg};

    int code = 0;
    std::string out;
    std::string err;
    if (!P4RunCommand(cfg, args, code, out, err, 0, cancel)) {
        result.Error = "failed to run p4";
        LOG_WARN("P4AnnotateLine: failed to spawn p4 pathArg=%s line=%d", pathArg.c_str(), oneBasedLine);
        return result;
    }
    if (code != 0) {
        result.Error = FormatP4CommandError("p4 annotate failed", code, err);
        LOG_DEBUG("P4AnnotateLine: annotate non-zero exit=%d, trying changes fallback pathArg=%s err=%s", code,
                  pathArg.c_str(), TruncateForLog(result.Error, 512).c_str());
        // Fallback: latest change on file
        std::vector<std::string> chArgs = {"changes", "-m", "1", pathArg};
        int c2 = 0;
        std::string o2;
        std::string e2;
        if (P4RunCommand(cfg, chArgs, c2, o2, e2, 0, cancel) && c2 == 0) {
            LOG_DEBUG("P4AnnotateLine: changes fallback success pathArg=%s", pathArg.c_str());
            return ParseLatestChangeFromChangesOutput(o2, e2);
        }
        LOG_WARN("P4AnnotateLine: annotate failed and changes fallback failed pathArg=%s line=%d", pathArg.c_str(),
                 oneBasedLine);
        return result;
    }

    const std::vector<std::string> lines = SplitAnnotateLines(out);
    if (oneBasedLine <= 0 || static_cast<size_t>(oneBasedLine) > lines.size()) {
        result.Approximate = true;
        LOG_DEBUG("P4AnnotateLine: line out of annotate range (line=%zu annotateLines=%zu) pathArg=%s",
                  static_cast<size_t>(oneBasedLine), lines.size(), pathArg.c_str());
        std::vector<std::string> chArgs = {"changes", "-m", "1", pathArg};
        int c2 = 0;
        std::string o2;
        std::string e2;
        if (P4RunCommand(cfg, chArgs, c2, o2, e2, 0, cancel) && c2 == 0) {
            return ParseLatestChangeFromChangesOutput(o2, e2);
        }
        result.Error = "line out of range";
        LOG_WARN("P4AnnotateLine: %s pathArg=%s", result.Error.c_str(), pathArg.c_str());
        return result;
    }

    const std::string& L = lines[static_cast<size_t>(oneBasedLine - 1)];
    std::string cl;
    std::string user;
    std::string annDate;
    std::string codeLine;
    if (!ParseAnnotateTextLine(L, cl, user, annDate, codeLine)) {
        result.Approximate = true;
        LOG_DEBUG("P4AnnotateLine: unrecognized annotate line, trying changes pathArg=%s raw=%s", pathArg.c_str(),
                  TruncateForLog(L, 200).c_str());
        std::vector<std::string> chArgs = {"changes", "-m", "1", pathArg};
        int c2 = 0;
        std::string o2;
        std::string e2;
        if (P4RunCommand(cfg, chArgs, c2, o2, e2, 0, cancel) && c2 == 0) {
            P4LineAnnotate fb = ParseLatestChangeFromChangesOutput(o2, e2);
            return fb;
        }
        result.Error = "unrecognized annotate line";
        LOG_WARN("P4AnnotateLine: %s pathArg=%s", result.Error.c_str(), pathArg.c_str());
        return result;
    }

    result.Changelist = cl;
    result.User = user;
    if (!annDate.empty()) {
        result.Date = annDate;
    }
    constexpr size_t kMaxSnippet = 400;
    codeLine = TrimCopy(codeLine); // one line on its own: its indentation says nothing
    if (codeLine.size() > kMaxSnippet) {
        result.LineSnippet = codeLine.substr(0, kMaxSnippet);
    } else {
        result.LineSnippet = codeLine;
    }
    LOG_DEBUG("P4AnnotateLine: success cl=%s user=%s pathArg=%s", cl.c_str(), user.c_str(), pathArg.c_str());
    return result;
}

Result<std::vector<P4AnnotatedLine>> P4AnnotateFile(const AnnotateAnalysisConfig& cfg, const std::string& depotOrPath,
                                                    const std::string& atChangelist, const P4CancelFlag& cancel) {
    std::vector<P4AnnotatedLine> rows;
    if (depotOrPath.empty()) {
        LOG_WARN("P4AnnotateFile: empty depot path");
        return Result<std::vector<P4AnnotatedLine>>::Err("empty path");
    }
    const std::string pathArg = PathAtChangelist(depotOrPath, atChangelist);
    if (!smatchet::p4arg::IsSafeP4Argument(pathArg)) {
        LOG_WARN("P4AnnotateFile: refused a path that p4 would read as an option or that holds control characters");
        return Result<std::vector<P4AnnotatedLine>>::Err(kUnsafeP4Path);
    }
    LOG_DEBUG("P4AnnotateFile: pathArg=%s atCl=%s", pathArg.c_str(), atChangelist.c_str());
    const std::vector<std::string> args = {"annotate", "-u", "-c", "-q", pathArg};

    int code = 0;
    std::string out;
    std::string err;
    if (!P4RunCommand(cfg, args, code, out, err, 0, cancel)) {
        LOG_WARN("P4AnnotateFile: failed to spawn p4 pathArg=%s", pathArg.c_str());
        return Result<std::vector<P4AnnotatedLine>>::Err("failed to run p4");
    }
    if (code != 0) {
        std::string annotateError = FormatP4CommandError("p4 annotate failed", code, err);
        LOG_WARN("P4AnnotateFile: annotate failed exit=%d pathArg=%s err=%s", code, pathArg.c_str(),
                 TruncateForLog(annotateError, kP4LogMaxStderr).c_str());
        return Result<std::vector<P4AnnotatedLine>>::Err(std::move(annotateError));
    }

    const std::vector<std::string> lines = SplitAnnotateLines(out);
    LOG_DEBUG("P4AnnotateFile: parsed %zu lines pathArg=%s", lines.size(), pathArg.c_str());
    for (size_t i = 0; i < lines.size(); ++i) {
        P4AnnotatedLine row;
        row.SourceLine = static_cast<int>(i + 1);
        std::string cl;
        std::string user;
        std::string annDate;
        std::string codeLine;
        if (ParseAnnotateTextLine(lines[i], cl, user, annDate, codeLine)) {
            row.Changelist = cl;
            row.User = user;
            row.Date = annDate;
            row.Code = codeLine;
        } else {
            row.Code = lines[i];
        }
        rows.push_back(std::move(row));
    }
    return Result<std::vector<P4AnnotatedLine>>::Ok(std::move(rows));
}

/** Advance (y,m,d) by one day in UTC (exclusive end date for Perforce `//...@start,end` ranges). */
static bool SmatchetAddOneUtcCalendarDay(int y, int m, int d, int& oy, int& om, int& od) {
    std::tm t{};
    t.tm_year = y - 1900;
    t.tm_mon = m - 1;
    t.tm_mday = d;
    t.tm_hour = 0;
    t.tm_min = 0;
    t.tm_sec = 0;
    t.tm_isdst = 0;
#if defined(_WIN32)
    const time_t sec0 = _mkgmtime(&t);
#else
    const time_t sec0 = timegm(&t);
#endif
    if (sec0 == static_cast<time_t>(-1)) {
        return false;
    }
    const time_t sec1 = sec0 + 86400;
    std::tm out{};
#if defined(_WIN32)
    if (gmtime_s(&out, &sec1) != 0) {
        return false;
    }
#else
    if (gmtime_r(&sec1, &out) == nullptr) {
        return false;
    }
#endif
    oy = out.tm_year + 1900;
    om = out.tm_mon + 1;
    od = out.tm_mday;
    return true;
}

Result<std::string> P4FirstSubmittedChangelistOnCalendarDay(const AnnotateAnalysisConfig& cfg, int year, int month,
                                                            int day, const P4CancelFlag& cancel) {
    using R = Result<std::string>;
    if (year < 1970 || year > 3000 || month < 1 || month > 12 || day < 1 || day > 31) {
        return R::Err("invalid calendar date");
    }
    int ey = 0;
    int em = 0;
    int ed = 0;
    if (!SmatchetAddOneUtcCalendarDay(year, month, day, ey, em, ed)) {
        return R::Err("date range arithmetic failed");
    }
    char start[32];
    char endEx[32];
    std::snprintf(start, sizeof(start), "%04d/%02d/%02d", year, month, day);
    std::snprintf(endEx, sizeof(endEx), "%04d/%02d/%02d", ey, em, ed);
    const std::string filespec = std::string("//...@") + start + "," + endEx;
    const std::vector<std::string> args = {"changes", "-r", "-m", "1", "-s", "submitted", filespec};

    int code = 0;
    std::string out;
    std::string err;
    if (!P4RunCommand(cfg, args, code, out, err, 0, cancel)) {
        return R::Err("failed to run p4");
    }
    if (code != 0) {
        return R::Err(FormatP4CommandError("p4 changes failed", code, err));
    }
    if (out.find_first_not_of(" \t\r\n") == std::string::npos) {
        return R::Err("no submitted changelists on that calendar day (or no visibility to //...@)");
    }
    const P4LineAnnotate parsed = ParseLatestChangeFromChangesOutput(out, err);
    if (parsed.Changelist.empty()) {
        return R::Err(parsed.Error.empty() ? "could not parse p4 changes output" : parsed.Error);
    }
    return R::Ok(parsed.Changelist);
}

Result<std::vector<P4ChangeSummary>> P4ChangesForUser(const AnnotateAnalysisConfig& cfg, const std::string& p4User,
                                                      int maxN, const P4CancelFlag& cancel) {
    using R = Result<std::vector<P4ChangeSummary>>;
    if (p4User.empty()) {
        return R::Err("empty p4 user");
    }
    if (!smatchet::p4arg::IsSafeP4Argument(p4User)) {
        return R::Err("p4 was not run: this is not a p4 user name");
    }
    const int capped = maxN > 0 ? maxN : 1;
    const std::vector<std::string> args = {"changes", "-u", p4User, "-m", std::to_string(capped), "-s", "submitted"};
    int code = 0;
    std::string out;
    std::string err;
    if (!P4RunCommand(cfg, args, code, out, err, 0, cancel)) {
        return R::Err("failed to run p4");
    }
    if (code != 0) {
        return R::Err(FormatP4CommandError("p4 changes failed", code, err));
    }
    std::vector<P4ChangeSummary> changes = P4AnnotateParse::ParseChangesForUserOutput(out);
    LOG_DEBUG("P4ChangesForUser: user=%s max=%d parsed=%zu", p4User.c_str(), capped, changes.size());
    return R::Ok(std::move(changes));
}

std::string P4UserForEmail(const AnnotateAnalysisConfig& cfg, const std::string& email, const P4CancelFlag& cancel) {
    const std::string wanted = TrimCopy(email);
    if (wanted.empty()) {
        return std::string();
    }
    int code = 0;
    std::string out;
    std::string err;
    // `p4 users` prints "login <email> (FullName) accessed YYYY/MM/DD" per line.
    if (!P4RunCommand(cfg, {"users"}, code, out, err, 0, cancel) || code != 0) {
        LOG_DEBUG("P4UserForEmail: p4 users failed code=%d (%s)", code, err.c_str());
        return std::string();
    }
    const std::string login = P4AnnotateParse::ParseP4UserLoginForEmail(out, wanted);
    if (login.empty()) {
        LOG_DEBUG("P4UserForEmail: no p4 user matched email '%s'", wanted.c_str());
    } else {
        LOG_DEBUG("P4UserForEmail: matched email '%s' -> login '%s'", wanted.c_str(), login.c_str());
    }
    return login;
}

P4ChangelistDescribeCache::P4ChangelistDescribeCache(int maxEntries, std::chrono::seconds failureRetryAfter)
    : maxEntries_(maxEntries > 0 ? maxEntries : 16), failureRetryAfter_(failureRetryAfter) {}

P4ChangelistDetails P4ChangelistDescribeCache::Get(const std::string& changelist) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = map_.find(changelist);
    if (it == map_.end()) {
        return P4ChangelistDetails();
    }
    return it->second.Details;
}

void P4ChangelistDescribeCache::Touch(const std::string& cl) {
    auto it = std::find(lru_.begin(), lru_.end(), cl);
    if (it != lru_.end()) {
        lru_.erase(it);
    }
    lru_.push_back(cl);
}

void P4ChangelistDescribeCache::EvictIfNeeded() {
    while (static_cast<int>(map_.size()) > maxEntries_ && !lru_.empty()) {
        const std::string victim = lru_.front();
        lru_.erase(lru_.begin());
        map_.erase(victim);
    }
}

void P4ChangelistDescribeCache::Store(const std::string& changelist, P4ChangelistDetails d) {
    Entry entry;
    entry.Details = std::move(d);
    StoreEntry(changelist, std::move(entry));
}

void P4ChangelistDescribeCache::StoreEntry(const std::string& changelist, Entry entry) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto existing = map_.find(changelist);
    if (!entry.Details.Error.empty() && existing != map_.end() && existing->second.Final &&
        existing->second.Details.Error.empty()) {
        // Two threads described the same CL and this one failed (retryable or final): keep the success
        // the other stored.
        Touch(changelist);
        return;
    }
    map_[changelist] = std::move(entry);
    Touch(changelist);
    EvictIfNeeded();
}

P4ChangelistDetails P4ChangelistDescribeCache::GetOrFetch(const AnnotateAnalysisConfig& cfg,
                                                          const std::string& changelist, const P4CancelFlag& cancel) {
    if (changelist.empty()) {
        return P4ChangelistDetails();
    }
    if (!smatchet::p4arg::IsSafeP4Argument(changelist)) {
        P4ChangelistDetails refused;
        refused.Loaded = true;
        refused.Error = "p4 was not run: this is not a changelist";
        return refused;
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto it = map_.find(changelist);
        if (it != map_.end() && it->second.Details.Loaded &&
            (it->second.Final || Clock::now() < it->second.RetryAfter)) {
            Touch(changelist);
            LOG_DEBUG("P4ChangelistDescribeCache: hit cl=%s", changelist.c_str());
            return it->second.Details;
        }
    }

    LOG_DEBUG("P4ChangelistDescribeCache: miss cl=%s fetching", changelist.c_str());
    std::vector<std::string> args = {"describe", "-s", changelist};
    int code = 0;
    std::string out;
    std::string err;
    P4ChangelistDetails d;
    d.Loaded = true;
    const bool ran = P4RunCommand(cfg, args, code, out, err, 0, cancel);
    if (!ran && cancel && cancel->load()) {
        d.Loaded = false;
        return d;
    }
    if (!ran || code != 0) {
        d.Error = FormatP4CommandError("p4 describe failed", code, err);
        LOG_WARN("P4ChangelistDescribeCache: describe failed cl=%s err=%s", changelist.c_str(),
                 TruncateForLog(d.Error, kP4LogMaxStderr).c_str());
        // "No such changelist" is a final answer. Any other failure (server unreachable, timeout, login
        // expired) is remembered only for the backoff, then retried (Pillar 6: never cached as final).
        Entry failed;
        failed.Details = d;
        failed.Final = ran && P4AnnotateParse::IsChangelistUnknownAnswer(err, out);
        failed.RetryAfter = Clock::now() + failureRetryAfter_;
        StoreEntry(changelist, std::move(failed));
        return d;
    }

    // Common: "Change N by user@client on 2026/04/09 ..."  OR  "Change N on date by user ..."
    std::smatch m;
    static const std::regex headByOn(R"(Change\s+\d+\s+by\s+(\S+)\s+on\s+([^\r\n]+))");
    static const std::regex headOnBy(R"(Change\s+\d+\s+on\s+(\S+)\s+by\s+(\S+))");
    if (std::regex_search(out, m, headByOn)) {
        std::string who = m[1].str();
        StripP4UserDomain(who);
        d.Author = who;
        d.Date = TrimCopy(m[2].str());
    } else if (std::regex_search(out, m, headOnBy)) {
        d.Date = m[1].str();
        std::string who = m[2].str();
        StripP4UserDomain(who);
        d.Author = who;
    }
    size_t descStart = out.find('\t');
    if (descStart == std::string::npos) {
        descStart = out.find('\n');
    }
    if (descStart != std::string::npos) {
        d.Description = TrimCopy(out.substr(descStart));
        if (d.Description.size() > 2000) {
            d.Description.resize(2000);
            d.Description += "...";
        }
    }
    if (d.Author.empty() && d.Date.empty()) {
        LOG_DEBUG("P4ChangelistDescribeCache: header parse miss cl=%s stdout=%s", changelist.c_str(),
                  TruncateForLog(out, 300).c_str());
    }
    Store(changelist, d);
    return d;
}
