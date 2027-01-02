#ifndef SMATCHET_DIAGNOSTICS_REPORT_SENDER_H
#define SMATCHET_DIAGNOSTICS_REPORT_SENDER_H

#include "Diagnostics/ReportDocument.h"

#include <string>

struct IssueCreateResult;

namespace smatchet {
namespace diagnostics {

struct ResolvedBugTarget;

/// Files attached to a report, as local paths. Empty: not attached. No path ever gets into the report.
struct ReportFiles {
    std::string ScreenshotPath;
    bool ScreenshotRedacted = false; // it was redacted when it was drawn; a report with any other one is not sent
    std::string DumpPath;
};

struct SubmitResult {
    bool Ok = false;
    std::string IssueKey; // owner/repo#N
    std::string Url;      // browse URL
    std::string Error;
    /// The send failed, but the issue may exist: the answer was lost or not understood.
    bool MayHaveArrived = false;
};

/// The time now as "2026-05-30T12:00:00Z".
std::string UtcNowIso8601();

/// Sends `report` exactly as it is. Only the links to the attachments are added. Blocks on HTTP: worker thread only.
/// When GitHub refuses the issue in direct mode, files already uploaded for it are removed again.
SubmitResult SendReport(const ResolvedBugTarget& target, const ComposedReport& report, const ReportFiles& files);

/// Create the report's issue in `target`'s repository, with `target`'s own server and token, never the tracker's
/// (#3451). `target` is taken as resolved: its address is not checked here. Blocks on HTTP.
IssueCreateResult CreateBugReportIssue(const ResolvedBugTarget& target, const std::string& title,
                                       const std::string& body);

} // namespace diagnostics
} // namespace smatchet

#endif // SMATCHET_DIAGNOSTICS_REPORT_SENDER_H
