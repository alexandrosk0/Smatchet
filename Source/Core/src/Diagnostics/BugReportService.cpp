// BugReportService — gathers what Smatchet adds to a report and hands the composed report to ReportSender.
// It needs the running app, so the main doctest rig does not compile this TU and SmatchetCommandsTests does.

#include "BugReportService.h"

#include "Diagnostics/ReportRedactor.h"
#include "Diagnostics/ReportSender.h"

#include "Interfaces/IAppMeta.h"
#include "BackendAuditTrail.h"
#include "Diagnostics/HostMachineInfo.h"
#include "FileIo.h"
#include "Logger.h"
#if defined(SMATCHET_EMBEDDED_IN_UNREAL)
// SMATCHET_DEVIATION(rule=no-ui-include-in-domain; reason=the Unreal-embedded build reaches the ImGui host C seam from this TU (the include sits under #if defined(SMATCHET_EMBEDDED_IN_UNREAL)); owner=diagnostics; revisit=2027-05-29)
#include "Ui/SmatchetImGuiHostC.h"
#endif

#include <nlohmann/json.hpp>

#include <cstdlib>
#include <sstream>
#include <stdexcept>

namespace smatchet {
namespace diagnostics {

namespace {

// The newest entries of the log and of the change history that a report starts from. ReportDocument limits the bytes.
const std::size_t kMaxLogLines = 200;
const std::size_t kMaxAuditEvents = 50;

std::string HomeDirectory() {
#if defined(_WIN32)
    const char* const home = std::getenv("USERPROFILE");
#else
    const char* const home = std::getenv("HOME");
#endif
    return home != nullptr ? fileio::PathToUtf8(home) : std::string(); // as the log spells it
}

} // namespace

ContextBundle GatherContext(const IAppMeta& app) {
    ContextBundle bundle;
    const TrackerConfig cfg = ConfigManager::Load();

    nlohmann::json env = nlohmann::json::object();
    env["version"] = app.GetAppVersion();
#if defined(SMATCHET_EMBEDDED_IN_UNREAL)
    // The packaged-host build tag only links into SmatchetImGuiHost_DX12 (Unreal).
    const char* buildTag = SmatchetHost_GetBuildTag();
    env["build_tag"] = buildTag ? buildTag : "";
#else
    env["build_tag"] = std::string("standalone | built ") + __DATE__ + " " + __TIME__;
#endif
    env["os"] = HostOsName();
    env["arch"] = HostArchName(); // compile-time build target
    // Native silicon + emulation telemetry (e.g. x86_64 build under Prism on an
    // arm64 host). Omitted entirely when unresolvable (pre-1709 / non-Windows).
    const HostMachineInfo machine = DetectHostMachine();
    if (machine.Resolved) {
        env["emulated"] = machine.Emulated;
        if (machine.NativeArch[0] != '\0') {
            env["host_arch"] = machine.NativeArch;
        }
    }
    env["tracker"] = cfg.TrackerType.empty() ? std::string("(none)") : cfg.TrackerType;
    env["utc"] = UtcNowIso8601();
    env["read_only_mode"] = cfg.ReadOnlyMode;
    env["backend_reachable"] = cfg.BackendHasBeenReachable;
    bundle.Env = env;

    // Recent log tail, newest last.
    const std::vector<LogEntry> entries = Logger::Instance().GetEntriesSnapshot();
    const std::size_t start = entries.size() > kMaxLogLines ? entries.size() - kMaxLogLines : 0;
    for (std::size_t i = start; i < entries.size(); ++i) {
        std::ostringstream line;
        line << "[" << Logger::LogLevelToString(entries[i].level) << "] " << entries[i].message;
        bundle.LogLines.push_back(line.str());
    }

    // Recent audit events — already redacted by ReadRecentEvents' RedactJson pass,
    // but redact again defensively. A read error is non-fatal for a bug bundle: fall
    // back to no audit events (the same empty-vector outcome as before).
    const std::vector<nlohmann::json> events = BackendAuditTrail::ReadRecentEvents(kMaxAuditEvents).value_or({});
    nlohmann::json auditArr = nlohmann::json::array();
    for (const nlohmann::json& ev : events) {
        auditArr.push_back(BackendAuditTrail::RedactJson(ev));
    }
    bundle.AuditEvents = auditArr;

    return bundle;
}

std::vector<ReportPart> GatherReportParts(const IAppMeta& app, const ReportDocument& doc) {
    const TrackerConfig cfg = ConfigManager::Load();
    const TrackerConfig saved = ConfigManager::LoadSaved(); // names a site chosen for the next start
    if (cfg.FromUnreadableFile || saved.FromUnreadableFile) {
        // These are defaults: the log would go out with the user's own addresses and names in it.
        throw std::runtime_error("the settings could not be read");
    }
    ReportRedactor redactor(cfg, fileio::PathToUtf8(ConfigManager::GetUserDataDirectory()), HomeDirectory());
    redactor.AddSettings(saved);
    ReportDocument ownText;
    ownText.OwnText = doc.OwnText;
    const std::size_t used = ComposeReport(ownText).Body.size();
    return MakeReportParts(GatherContext(app), doc.Crash, redactor,
                           used < kMaxReportBytes ? kMaxReportBytes - used : 0);
}

ResolvedBugTarget CurrentBugReportTarget(const TrackerConfig& cfg) {
    const char* const envTok = std::getenv("SMATCHET_BUGREPORT_GITHUB_TOKEN");
    return ResolveBugReportTarget(cfg, envTok != nullptr ? std::string(envTok) : std::string());
}

SubmitResult SubmitBugReport(const IAppMeta& app, ReportDocument doc, const ReportFiles& files) {
    enum class Step : unsigned char { Collecting, Checking, Sending };
    Step step = Step::Collecting;
    SubmitResult result;
    try {
        if (doc.PartsState != ReportPartsState::Ready) {
            doc.Parts = GatherReportParts(app, doc);
            doc.PartsState = ReportPartsState::Ready;
        }
        step = Step::Checking;
        const std::size_t excess = ReportExcessBytes(doc);
        if (excess > 0) {
            result.Error = "The report is " + std::to_string(excess) + " bytes too long. Nothing was sent.";
            return result;
        }
        const ResolvedBugTarget target = CurrentBugReportTarget(ConfigManager::Load());
        const ComposedReport report = ComposeReport(doc);
        step = Step::Sending;
        return SendReport(target, report, files);
    } catch (const std::exception& ex) {
        LOG_ERROR("BugReport: sending failed: %s", ex.what());
    } catch (...) {
        LOG_ERROR("BugReport: sending failed with an unknown exception");
    }
    result.Error =
        step == Step::Collecting
            ? "The version, the log and the change history could not be collected, so nothing was sent. Open "
              "the preview to send only your description."
            : "The report could not be sent because of an unexpected error.";
    result.MayHaveArrived = step == Step::Sending; // it may have been thrown while reading GitHub's answer
    return result;
}

} // namespace diagnostics
} // namespace smatchet
