#include "BackendAuditTrail.h"

#include "TimeNowPure.h"

#include "ConfigManager.h"
#include "FileIo.h"
#include "Json/BoundedJsonParse.h"
#include "Logger.h"
#include "Persistence/AuditLineQueuePure.h"
#include "Persistence/FieldEditAuditSource.h"
#include "Privacy/TextRedaction.h"
#include "StringUtil.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cctype>
#include <condition_variable>
#include <ctime>
#include <deque>
#include <fstream>
#include <mutex>
#include <sstream>
#include <thread>

namespace BackendAuditTrail {
namespace {

// Kept for ReadRecentEvents which still needs a mutex to synchronise with file reads.
std::mutex& AuditMutex() {
    static std::mutex m;
    return m;
}

struct AuditReadCache {
    std::string Path;
    std::streampos Offset = std::streampos(0);
    std::deque<nlohmann::json> Events;
};

AuditReadCache& ReaderCache() {
    static AuditReadCache cache;
    return cache;
}

std::string NowLocalIso() {
    const std::time_t now = std::time(nullptr);
    std::tm tmLocal{};
#if defined(_WIN32)
    localtime_s(&tmLocal, &now);
#else
    localtime_r(&now, &tmLocal);
#endif
    char buf[32]{};
    std::strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S", &tmLocal);
    return buf;
}

// BACKLOG_CODE_REVIEW.md §C6 resolution: the audit trail is a plaintext on-disk file that
// outlives the session and travels in bug reports, so the blocklist deliberately trades diff
// utility for not persisting user data. Three classes, each kept on purpose: credentials
// (token/secret/password/apikey/authorization/security/github_pat) are never storable, no
// exceptions. Identity/PII (accountid/email/assignee/reporter/creator/watchers/p4_user)
// identifies humans — a diff of WHO changed is still visible via field_id + timestamps.
// Free text (comment/description/summary/title/body/text) is arbitrary user prose that routinely
// quotes the other two classes inline, so it inherits their treatment. Trimming any entry is
// a privacy-stance product decision, not a bug fix — audit consumers that need value diffs
// for non-PII fields (status/priority/labels/etc.) already get them.
bool LooksSensitiveKey(const std::string& key) {
    const std::string k = ToLowerAsciiCopy(key);
    return k.find("token") != std::string::npos || k.find("secret") != std::string::npos ||
           k.find("password") != std::string::npos || k.find("apikey") != std::string::npos ||
           k.find("api_key") != std::string::npos || k.find("authorization") != std::string::npos ||
           k.find("security") != std::string::npos || k.find("comment") != std::string::npos ||
           k.find("description") != std::string::npos || k.find("accountid") != std::string::npos ||
           k.find("account_id") != std::string::npos || k.find("email") != std::string::npos ||
           k.find("p4_user") != std::string::npos || k.find("assignee") != std::string::npos ||
           k.find("reporter") != std::string::npos || k.find("creator") != std::string::npos ||
           // Bundle B SH3 — GitHub PAT field names. Specific substrings to
           // avoid false positives on "path" / "patch" etc.
           k.find("github_pat") != std::string::npos || k.find("githubpat") != std::string::npos ||
           k.find("watchers") != std::string::npos || k == "summary" || k == "title" || k == "body" || k == "text";
}

/** Audit field-edits store the Jira field id in `field_id` and values under generic `before` / `after`. */
bool LooksLikeFieldDiffObject(const nlohmann::json& o) {
    if (!o.is_object()) {
        return false;
    }
    const auto fid = o.find("field_id");
    if (fid == o.end() || !fid->is_string() || fid->get<std::string>().empty()) {
        return false;
    }
    return o.contains("before") || o.contains("after");
}

nlohmann::json RedactJsonWithKey(const std::string& key, const nlohmann::json& value);

nlohmann::json RedactFieldDiffObject(const nlohmann::json& obj) {
    const auto fidIt = obj.find("field_id");
    const std::string auditFieldId =
        (fidIt != obj.end() && fidIt->is_string()) ? fidIt->get<std::string>() : std::string();
    const bool sensitiveField = LooksSensitiveKey(auditFieldId);

    nlohmann::json out = nlohmann::json::object();
    for (auto it = obj.begin(); it != obj.end(); ++it) {
        const std::string& childKey = it.key();
        if (childKey == "before" || childKey == "after") {
            if (sensitiveField) {
                out[childKey] = "[redacted]";
            } else {
                out[childKey] = RedactJsonWithKey(auditFieldId, it.value());
            }
        } else {
            out[childKey] = RedactJsonWithKey(childKey, it.value());
        }
    }
    return out;
}

std::string TruncateAuditString(const std::string& s) {
    constexpr std::size_t kMaxAuditString = 1000;
    if (s.size() <= kMaxAuditString) {
        return s;
    }
    return s.substr(0, Utf8PrefixLength(s, kMaxAuditString)) + "... [truncated]"; // never inside a character
}

/// A string of an audit row whose key is not sensitive. A tracker's own words are in an error, so it is also scrubbed
/// by shape; before the cut, which could split a secret.
std::string AuditStringOf(const std::string& key, const std::string& value) {
    const bool trackerText = key == "error" || key == "attachment_failure_summary";
    return TruncateAuditString(trackerText ? smatchet::privacy::RedactLogLine(value) : value);
}

void TrimCache(AuditReadCache& cache, std::size_t maxEvents) {
    const std::size_t cap = (std::max)(maxEvents, static_cast<std::size_t>(1000));
    while (cache.Events.size() > cap) {
        cache.Events.pop_front();
    }
}

nlohmann::json RedactJsonWithKey(const std::string& key, const nlohmann::json& value) {
    if (LooksSensitiveKey(key)) {
        return "[redacted]";
    }
    if (value.is_object()) {
        if (LooksLikeFieldDiffObject(value)) {
            return RedactFieldDiffObject(value);
        }
        nlohmann::json out = nlohmann::json::object();
        for (auto it = value.begin(); it != value.end(); ++it) {
            out[it.key()] = RedactJsonWithKey(it.key(), it.value());
        }
        return out;
    }
    if (value.is_array()) {
        nlohmann::json out = nlohmann::json::array();
        std::transform(value.begin(), value.end(), std::back_inserter(out),
                       [&key](const auto& item) { return RedactJsonWithKey(key, item); });
        return out;
    }
    if (value.is_string()) {
        return AuditStringOf(key, value.get<std::string>());
    }
    return value;
}

} // namespace

std::string GetAuditFilePath() { return ConfigManager::GetUserDataDirectory() + "smatchet_backend_audit.jsonl"; }

// Async file writer — decouples AppendEvent from disk I/O so tracker mutations
// are not stalled by slow storage (§4.4). Bounded queue drops oldest on overflow.
static constexpr std::size_t kWriterQueueMax = 512;

// Whether the file at `path` ends inside a line: a write was cut short, by a full disk or a process that died.
static bool EndsInsideLine(const std::string& path) {
    std::ifstream file(path, std::ios::binary);
    char last = '\n';
    return file.is_open() && file.seekg(-1, std::ios::end) && file.get(last) && last != '\n';
}

// Appends `line` to `out`, which is open for append on `path`; false when it was not written whole. After a line that
// was cut short this one starts on a line of its own, or a reader would skip both. The caller holds the file's lock.
static bool AppendWholeLine(std::ofstream& out, const std::string& path, const std::string& line) {
    if (EndsInsideLine(path)) {
        out << '\n';
    }
    out << line << '\n';
    out.flush(); // a short line sits in the buffer until then, and a full disk shows only here
    return out.good();
}

// Appends one serialised line to the audit file (or its fallback). Runs on the writer thread only.
// False when the line reached neither file.
static bool WriteAuditLine(const std::string& line) {
    try {
        // Re-resolved per event (a string concat, no syscall) so a SetUserDataDirectory change at runtime
        // routes later lines to the new directory. Both paths come from ONE read of the base: the fallback
        // (used when the primary can't be opened: AV lock, permissions, read-only mount) must sit beside
        // the primary so collectors that rsync the audit dir pick it up, and a directory switch between
        // two reads would put it in the working directory instead.
        const std::string base = ConfigManager::GetUserDataDirectory();
        const std::string path = base + "smatchet_backend_audit.jsonl";
        const std::string fallbackPath = base + "smatchet_backend_audit_fallback.jsonl";
        // The file is also read by ReadRecentEvents under AuditMutex(); take the
        // same mutex around our append so the reader cannot observe a half-flushed
        // line (the reader's JSON parser silently swallows partial JSON, so the
        // race would otherwise lose audit events with zero observability).
        // The file lock comes first: a reader never waits for another instance.
        // Cross-PROCESS guard (BACKLOG_CODE_REVIEW.md C5). AuditMutex() only
        // serialises this process; a second Smatchet instance pointed at the same
        // user-data directory appends to the same file, and ofstream append is not
        // an atomic cross-process operation. On Win32 it is seek-to-end-then-write,
        // so two instances can land on the same offset; on POSIX a line larger than
        // the stream buffer is split across several write() calls another process
        // can interleave between. The `<path>.lock` sidecar serialises the whole
        // open-write-close below against other instances. Deliberately the LOCK and
        // not ConfigManager::AtomicWriteTextFile: this is an append to a growing
        // JSONL log, and whole-file atomic replace would mean re-reading and
        // rewriting the entire audit trail for every single event. An event is never
        // dropped for the lock: when another instance does not release it, the line
        // is appended without it. The first event waits long,
        // the next ones just for a holder that is appending a line itself, and after those none
        // waits: 3 s in all, so a full queue neither overflows nor holds up the exit.
        constexpr int kShortWaits = 30;
        static std::atomic<int> timedOutInARow{0};
        const int before = timedOutInARow.load();
        const std::chrono::milliseconds wait(before == 0 ? 2000 : before <= kShortWaits ? 30 : 0);
        const smatchet::fileio::ScopedFileLock fileLock(path, wait);
        if (fileLock.TimedOut() && before == 0) {
            LOG_WARN("BackendAuditTrail: another instance does not release '%s'; appending without its lock",
                     path.c_str());
        }
        timedOutInARow.store(fileLock.TimedOut() ? (std::min)(before + 1, kShortWaits + 1) : 0);
        std::lock_guard<std::mutex> lock(AuditMutex());
        std::ofstream file(path, std::ios::app | std::ios::binary);
        bool wroteToFallback = false;
        bool wroteOk = true;
        if (!file.is_open()) {
            // First-failure log on the primary goes via the Logger ring (NOT the audit
            // trail, to avoid log-on-log loops). Rate-limited to once-per-process.
            static std::atomic<bool> warnedAuditFileOpen{false};
            if (!warnedAuditFileOpen.exchange(true)) {
                LOG_ERROR("BackendAuditTrail: failed to open audit file '%s' for append; "
                          "attempting fallback path '%s'",
                          path.c_str(), fallbackPath.c_str());
            }
            // Try the fallback file. ReadRecentEvents only reads the primary, so the
            // fallback contents will not appear in the in-app audit viewer — but they
            // are still on disk for post-mortem analysis, which is the whole point.
            // Separate sidecar for the separate file. Always acquired AFTER the
            // primary's, so the two-lock order is fixed and cannot deadlock.
            const smatchet::fileio::ScopedFileLock fallbackLock(fallbackPath, std::chrono::milliseconds(0));
            std::ofstream fb(fallbackPath, std::ios::app | std::ios::binary);
            if (fb.is_open()) {
                wroteToFallback = true;
                wroteOk = AppendWholeLine(fb, fallbackPath, line);
                if (!wroteOk) {
                    static std::atomic<bool> warnedFallbackWrite{false};
                    if (!warnedFallbackWrite.exchange(true)) {
                        LOG_ERROR("BackendAuditTrail: write failed for audit fallback "
                                  "(path '%s')",
                                  fallbackPath.c_str());
                    }
                }
            } else {
                // Both primary and fallback are unwritable: count the loss and surface
                // it at log-spaced multiples so a persistent failure stays visible
                // without spamming.
                static std::atomic<std::uint64_t> droppedSincePrimaryFailed{0};
                const std::uint64_t n = droppedSincePrimaryFailed.fetch_add(1) + 1;
                if (n == 1 || n == 10 || n == 100 || n == 1000 || n == 10000) {
                    LOG_ERROR("BackendAuditTrail: %llu audit line(s) not written — neither "
                              "primary ('%s') nor fallback ('%s') could be opened",
                              static_cast<unsigned long long>(n), path.c_str(), fallbackPath.c_str());
                }
                return false;
            }
        }
        if (!wroteToFallback) {
            wroteOk = AppendWholeLine(file, path, line);
            if (!wroteOk) {
                static std::atomic<bool> warnedAuditFileWrite{false};
                if (!warnedAuditFileWrite.exchange(true)) {
                    LOG_ERROR("BackendAuditTrail: write failed for audit line (path '%s')", path.c_str());
                }
            }
        }
        return wroteOk;
    } catch (...) {
        LOG_DEBUG("BackendAuditTrail: worker iteration failed: unknown exception");
        return false;
    }
}

// Writes the record for `count` events that a full queue pushed out. Events whose own write failed are only in the
// log and are not part of the count. False when the record did not reach a file: the caller then keeps the count for
// a later try, so the gap is not lost with it.
static bool WriteDroppedEventsRecord(std::size_t count) {
    try {
        nlohmann::json j = nlohmann::json::object();
        j["timestamp_ms"] = TimeNowPure::NowUnixMs();
        j["timestamp_local"] = NowLocalIso();
        j["action"] = "audit_events_dropped";
        j["source"] = "app";
        j["caller"] = FieldEditAuditSource::kApp; // whoever started the writer thread did not ask for this
        j["issue_key"] = "";
        j["operation_id"] = MakeOperationId("audit-dropped");
        j["phase"] = "result";
        j["success"] = false;
        j["error"] = "The audit queue was full; older events were not written.";
        j["data"] = nlohmann::json{{"count", count}};
        return WriteAuditLine(smatchet::json_safe::DumpLossy(j));
    } catch (...) {
        // catch-all-ok: the writer thread must keep running; the count stays with the caller.
        LOG_DEBUG("BackendAuditTrail: could not build the dropped-events record");
        return false;
    }
}

// The most lines the writer puts between two dropped-event records while drops keep coming (AuditDropLedger).
static constexpr std::size_t kMaxLinesBetweenDropRecords = 256;

struct AuditWriter {
    std::mutex mutex;
    std::condition_variable cv;
    std::condition_variable idleCv; // signalled when a line has been written
    AuditLineQueue queue{kWriterQueueMax};
    bool busy = false; // a popped line is being written; guarded by `mutex`
    std::atomic<bool> running{true};
    std::thread thread;

    AuditWriter() {
        thread = std::thread([this] {
            AuditDropLedger drops(kMaxLinesBetweenDropRecords);
            while (true) {
                std::string line;
                std::size_t dropped = 0;
                bool queueEmptied = false;
                {
                    std::unique_lock<std::mutex> lk(mutex);
                    cv.wait(lk, [this] { return !queue.Empty() || !running.load(); });
                    if (queue.Empty() && !running.load())
                        break;
                    if (queue.Empty())
                        continue;
                    line = queue.Pop(dropped);
                    queueEmptied = queue.Empty();
                    busy = true;
                }
                WriteAuditLine(line);
                const std::size_t toRecord = drops.AfterLine(dropped, queueEmptied);
                if (toRecord > 0 && WriteDroppedEventsRecord(toRecord)) {
                    drops.Recorded(toRecord); // a failed write keeps the count for the next try
                }
                {
                    std::lock_guard<std::mutex> lk(mutex);
                    busy = false;
                }
                idleCv.notify_all();
            }
        });
    }

    ~AuditWriter() {
        {
            std::lock_guard<std::mutex> lk(mutex);
            running = false;
        }
        cv.notify_one();
        if (thread.joinable())
            thread.join();
    }

    void Post(std::string line) {
        std::lock_guard<std::mutex> lk(mutex);
        queue.Push(std::move(line)); // at capacity the oldest goes, counted; audit must never block callers
        cv.notify_one();
    }

    bool WaitIdle(std::chrono::milliseconds timeout) {
        std::unique_lock<std::mutex> lk(mutex);
        return idleCv.wait_for(lk, timeout, [this] { return queue.Empty() && !busy; });
    }
};

AuditWriter& Writer() {
    static AuditWriter w;
    return w;
}

bool WaitForPendingWrites(std::chrono::milliseconds timeout) { return Writer().WaitIdle(timeout); }

std::string MakeOperationId(const std::string& prefix) {
    static std::atomic<unsigned long long> counter{0};
    std::ostringstream os;
    os << (prefix.empty() ? "audit" : prefix) << "-" << TimeNowPure::NowUnixMs() << "-" << counter.fetch_add(1);
    return os.str();
}

nlohmann::json RedactJson(const nlohmann::json& value) { return RedactJsonWithKey(std::string(), value); }

std::string RedactText(const std::string& key, const std::string& value) {
    if (LooksSensitiveKey(key)) {
        return "[redacted]";
    }
    return AuditStringOf(key, value);
}

nlohmann::json MakeFieldDiffUnknownBefore(const nlohmann::json& fields) {
    nlohmann::json diff = nlohmann::json::array();
    if (!fields.is_object()) {
        return diff;
    }
    for (auto it = fields.begin(); it != fields.end(); ++it) {
        diff.push_back(nlohmann::json{{"field_id", it.key()},
                                      {"before", "unknown"},
                                      {"before_reason", "previous value not available at mutation boundary"},
                                      {"after", it.value()}});
    }
    return diff;
}

void AppendBegin(const std::string& action, const std::string& source, const std::string& issueKey,
                 const std::string& operationId, const nlohmann::json& data) {
    AuditEvent event;
    event.Action = action;
    event.Source = source;
    event.IssueKey = issueKey;
    event.OperationId = operationId;
    event.Phase = "begin";
    event.Success = true;
    event.Data = data;
    AppendEvent(event);
}

void AppendResult(const std::string& action, const std::string& source, const std::string& issueKey,
                  const std::string& operationId, bool success, const std::string& error, const nlohmann::json& data) {
    AuditEvent event;
    event.Action = action;
    event.Source = source;
    event.IssueKey = issueKey;
    event.OperationId = operationId;
    event.Phase = "result";
    event.Success = success;
    event.Error = error;
    event.Data = data;
    AppendEvent(event);
}

void AppendEvent(const AuditEvent& event) {
    try {
        nlohmann::json j = nlohmann::json::object();
        j["timestamp_ms"] = TimeNowPure::NowUnixMs();
        j["timestamp_local"] = NowLocalIso();
        j["action"] = event.Action;
        j["source"] = event.Source.empty() ? "app" : event.Source;
        j["caller"] = FieldEditAuditSource::Current();
        j["issue_key"] = event.IssueKey;
        j["operation_id"] = event.OperationId.empty() ? MakeOperationId(event.Action) : event.OperationId;
        j["phase"] = event.Phase.empty() ? "result" : event.Phase;
        j["success"] = event.Success;
        if (!event.Error.empty()) {
            j["error"] = RedactText("error", event.Error);
        }
        j["data"] = RedactJson(event.Data);
        // Post serialised line to the async writer; returns immediately without touching disk.
        // Lossy: text a tracker or a file sent need not be valid UTF-8, and the event must not be lost for it.
        Writer().Post(smatchet::json_safe::DumpLossy(j));
    } catch (...) {
        // catch-all-ok: audit must never block or fail backend mutations.
        LOG_DEBUG("BackendAuditTrail::Record: failed to serialize/post audit event");
    }
}

Result<std::vector<nlohmann::json>> ReadRecentEvents(std::size_t maxEvents) {
    using R = Result<std::vector<nlohmann::json>>;
    std::vector<nlohmann::json> out;
    try {
        std::lock_guard<std::mutex> lock(AuditMutex());
        const std::string path = GetAuditFilePath();
        AuditReadCache& cache = ReaderCache();
        if (cache.Path != path) {
            cache = AuditReadCache{};
            cache.Path = path;
        }
        std::ifstream file(path, std::ios::binary);
        if (!file.is_open()) {
            cache.Offset = std::streampos(0);
            cache.Events.clear();
            return R::Ok(std::move(out)); // no audit file yet = no events, not an error
        }
        file.seekg(0, std::ios::end);
        const std::streampos end = file.tellg();
        if (end < cache.Offset) {
            cache.Offset = std::streampos(0);
            cache.Events.clear();
        }
        file.clear();
        file.seekg(cache.Offset);
        std::string line;
        while (std::getline(file, line)) {
            if (line.empty()) {
                continue;
            }
            std::string parseErr;
            nlohmann::json parsed = smatchet::json_safe::ParseBounded(line, parseErr);
            if (parseErr.empty()) { // skip corrupt partial audit lines
                cache.Events.push_back(std::move(parsed));
            }
        }
        cache.Offset = file.eof() ? end : file.tellg();
        TrimCache(cache, maxEvents);
        out.reserve((std::min)(maxEvents, cache.Events.size()));
        const std::size_t skip = cache.Events.size() > maxEvents ? cache.Events.size() - maxEvents : 0;
        for (std::size_t i = skip; i < cache.Events.size(); ++i) {
            out.push_back(cache.Events[i]);
        }
        return R::Ok(std::move(out));
    } catch (const std::exception& ex) {
        return R::Err(ex.what());
    } catch (...) {
        return R::Err("Unknown audit read error.");
    }
}

} // namespace BackendAuditTrail
