#ifndef SMATCHET_DIAGNOSTICS_REPORT_DOCUMENT_H
#define SMATCHET_DIAGNOSTICS_REPORT_DOCUMENT_H

#include <cstddef>
#include <string>
#include <vector>

// A problem report as the person sees it, and the text that is sent. Pure: no file, network, thread or ImGui.

namespace smatchet {
namespace diagnostics {

struct ContextBundle;
class ReportRedactor;

enum class ReportPartId : unsigned char { Version, CrashSummary, Log, ChangeHistory };

/// Something Smatchet adds to the person's own text.
struct ReportPart {
    ReportPartId Id = ReportPartId::Version;
    std::string Text;    // exactly what is sent, without its heading and fence; empty: the part is left out
    bool Edited = false; // the person changed it, so it is never made again
};

/// What the previous run left behind when it crashed. It holds no path.
struct ReportCrash {
    std::string Reason; // empty: this is not a crash report
    std::string LastActivity;
    std::string LogTail;
};

enum class ReportPartsState : unsigned char {
    NotMade, // made when the person looks at them, or else while sending
    Making,
    Ready // shown to the person: what is in Parts is what is sent
};

struct ReportDocument {
    std::string OwnText;
    ReportCrash Crash;
    std::vector<ReportPart> Parts;
    ReportPartsState PartsState = ReportPartsState::NotMade;
};

struct ComposedReport {
    std::string Title;
    std::string Body;
};

/// GitHub takes 65,536 characters. The rest is room for the links to attachments.
constexpr std::size_t kMaxReportBytes = 60000;

/// The only function that builds the text of a report. It never cuts: see ReportExcessBytes.
ComposedReport ComposeReport(const ReportDocument& doc);

/// How far the report is over kMaxReportBytes; 0 when it can be sent.
std::size_t ReportExcessBytes(const ReportDocument& doc);

/// The heading a part has in the report.
const char* ReportPartHeading(ReportPartId id);

/// Makes the parts of a report, redacted and as valid UTF-8. A log, history or crash summary that is too long keeps its
/// newest entries and says how many were left out. `room` is what the whole report may still grow by: parts that no
/// longer fit are made shorter, the log first.
std::vector<ReportPart> MakeReportParts(const ContextBundle& context, const ReportCrash& crash,
                                        const ReportRedactor& redactor, std::size_t room);

/// True when the person changed a part or emptied it.
bool HasEditedPart(const ReportDocument& doc);

} // namespace diagnostics
} // namespace smatchet

#endif // SMATCHET_DIAGNOSTICS_REPORT_DOCUMENT_H
