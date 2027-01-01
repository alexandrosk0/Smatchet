#include "Diagnostics/ReportDocument.h"

#include "Diagnostics/BugReportService.h"
#include "Diagnostics/ReportRedactor.h"
#include "Diagnostics/ReportTextSafety.h"
#include "JsonParseUtil.h"
#include "Utf8RepairPure.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <iterator>
#include <utility>

namespace smatchet {
namespace diagnostics {

namespace {

const std::size_t kLogCap = 24000;
const std::size_t kHistoryCap = 12000;
const std::size_t kCrashCap = 12000;
const std::size_t kCrashLineCap = 2000;   // the reason and the last activity, each
const std::size_t kPartFrameBytes = 200;  // heading, <details> and the two fences of one part
const std::size_t kLeftOutLineBytes = 64; // "… (123 older entries left out)"
const std::size_t kSmallestUsefulPart = 200;
const std::size_t kVersionRoom = 1000; // kept free for the version while the parts are not made

std::string LeftOutLine(std::size_t count) {
    return count == 0 ? std::string() : u8"… (" + std::to_string(count) + " older entries left out)\n";
}

// The newest `entries` that fit into `cap` bytes, one after the other, each on its own line. One very long entry is
// shortened, so that it does not take the place of all the others.
std::string NewestThatFit(std::vector<std::string> entries, std::size_t cap) {
    const std::size_t room = cap > kLeftOutLineBytes ? cap - kLeftOutLineBytes : 0;
    for (std::string& entry : entries) {
        if (entry.size() > room / 4) {
            TruncateUtf8(entry, room / 4);
            entry += u8"… (shortened)";
        }
    }
    std::size_t first = entries.size();
    std::size_t used = 0;
    while (first > 0 && used + entries[first - 1].size() + 1 <= room) {
        used += entries[first - 1].size() + 1;
        --first;
    }
    std::string out = entries.empty() ? std::string() : LeftOutLine(first);
    out.reserve(out.size() + used);
    for (std::size_t i = first; i < entries.size(); ++i) {
        out += entries[i];
        out += '\n';
    }
    return out;
}

std::vector<std::string> SplitLines(const std::string& text) {
    std::vector<std::string> lines;
    std::size_t pos = 0;
    while (pos < text.size()) {
        const std::size_t end = (std::min)(text.find('\n', pos), text.size());
        lines.push_back(text.substr(pos, end - pos));
        pos = end + 1;
    }
    return lines;
}

bool EnvFlag(const nlohmann::json& env, const char* key) {
    const auto it = env.find(key);
    return it != env.end() && it->is_boolean() && it->get<bool>();
}

// One row of the version table. A line break or a bar in the value would break the table.
std::string TableRow(const char* name, std::string value) {
    std::replace_if(value.begin(), value.end(), [](char c) { return c == '\n' || c == '\r' || c == '|'; }, ' ');
    return std::string("| ") + name + " | " + utf8::ReplaceInvalid(std::move(value)) + " |\n";
}

// The build's architecture, and the computer's when they differ: an x86_64 build on an arm64 computer runs emulated.
std::string ArchitectureText(const nlohmann::json& env) {
    const std::string build = JsonStringFieldOr(env, "arch");
    const std::string host = JsonStringFieldOr(env, "host_arch");
    if (host.empty() || (host == build && !EnvFlag(env, "emulated"))) {
        return build;
    }
    return build + (EnvFlag(env, "emulated") ? " (emulated on " : " (native host ") + host + ")";
}

std::string VersionText(const nlohmann::json& env) {
    return "| Field | Value |\n|---|---|\n" + TableRow("Version", JsonStringFieldOr(env, "version")) +
           TableRow("Build", JsonStringFieldOr(env, "build_tag")) +
           TableRow("OS / Arch", JsonStringFieldOr(env, "os") + " / " + ArchitectureText(env)) +
           TableRow("Active tracker", JsonStringFieldOr(env, "tracker")) +
           TableRow("Tracker reached", EnvFlag(env, "backend_reachable") ? "yes" : "no") +
           TableRow("Read-only mode", EnvFlag(env, "read_only_mode") ? "on" : "off") +
           TableRow("Captured (UTC)", JsonStringFieldOr(env, "utc"));
}

std::string CrashText(const ReportCrash& crash, const ReportRedactor& redactor, std::size_t cap) {
    if (crash.Reason.empty()) {
        return std::string();
    }
    std::string reason = WithoutFences(redactor.Redact(crash.Reason));
    std::string activity = WithoutFences(redactor.Redact(crash.LastActivity));
    TruncateUtf8(reason, kCrashLineCap);
    TruncateUtf8(activity, kCrashLineCap);
    std::string out = "Crash: " + reason + "\n";
    if (!activity.empty()) {
        out += "Last activity: " + activity + "\n";
    }
    if (!crash.LogTail.empty() && cap > out.size()) {
        out += "\nEnd of the log before the crash:\n";
        out +=
            NewestThatFit(SplitLines(WithoutFences(redactor.Redact(crash.LogTail))), cap - (std::min)(cap, out.size()));
    }
    return out;
}

std::string HistoryText(const nlohmann::json& events, const ReportRedactor& redactor, std::size_t cap) {
    std::vector<std::string> entries;
    if (events.is_array()) {
        entries.reserve(events.size());
        for (const nlohmann::json& event : events) {
            entries.push_back(WithoutFences(
                redactor.RedactJsonText(event).dump(2, ' ', false, nlohmann::json::error_handler_t::replace)));
        }
    }
    return NewestThatFit(std::move(entries), cap);
}

std::string LogText(const std::vector<std::string>& lines, const ReportRedactor& redactor, std::size_t cap) {
    std::vector<std::string> entries;
    entries.reserve(lines.size());
    std::transform(lines.begin(), lines.end(), std::back_inserter(entries),
                   [&redactor](const std::string& line) { return WithoutFences(redactor.Redact(line)); });
    return NewestThatFit(std::move(entries), cap);
}

std::string DetailsBlock(const char* heading, const std::string& text) {
    return std::string("<details><summary>") + heading + "</summary>\n\n" + FencedBlock(text) + "\n</details>\n\n";
}

// Text that is sent as Markdown, followed by what it takes to end it.
std::string OpenTextBlock(const std::string& text) {
    std::string out = text;
    if (!out.empty() && out.back() != '\n') {
        out += '\n';
    }
    const std::string closing = ClosingLine(text);
    return closing.empty() ? out + "\n" : out + closing + "\n\n";
}

} // namespace

const char* ReportPartHeading(ReportPartId id) {
    switch (id) {
    case ReportPartId::CrashSummary:
        return "Crash summary";
    case ReportPartId::Log:
        return "Recent log";
    case ReportPartId::ChangeHistory:
        return "Recent change history";
    case ReportPartId::Version:
        break;
    }
    return "Version and system";
}

ComposedReport ComposeReport(const ReportDocument& doc) {
    ComposedReport out;
    const std::string own = utf8::ReplaceInvalid(doc.OwnText);
    out.Title = BuildIssueTitle(own);
    out.Body = "### Description\n\n" + OpenTextBlock(own);
    for (const ReportPart& part : doc.Parts) {
        if (part.Text.empty()) {
            continue;
        }
        const std::string text = utf8::ReplaceInvalid(part.Text);
        if (part.Id == ReportPartId::Version) { // a table, so not in a code block
            out.Body += std::string("### ") + ReportPartHeading(part.Id) + "\n\n" + OpenTextBlock(text);
        } else {
            out.Body += DetailsBlock(ReportPartHeading(part.Id), text);
        }
    }
    return out;
}

std::size_t ReportExcessBytes(const ReportDocument& doc) {
    const std::size_t size =
        ComposeReport(doc).Body.size() + (doc.PartsState == ReportPartsState::Ready ? 0 : kVersionRoom);
    return size > kMaxReportBytes ? size - kMaxReportBytes : 0;
}

std::vector<ReportPart> MakeReportParts(const ContextBundle& context, const ReportCrash& crash,
                                        const ReportRedactor& redactor, std::size_t room) {
    std::vector<ReportPart> parts;
    const auto add = [&parts, &room](ReportPartId id, std::string text) {
        // The version always goes along. Another part has to fit beside the person's own text.
        if (text.empty() || (id != ReportPartId::Version && text.size() + kPartFrameBytes > room)) {
            return;
        }
        ReportPart part;
        part.Id = id;
        part.Text = std::move(text);
        const std::size_t used = part.Text.size() + kPartFrameBytes;
        room = room > used ? room - used : 0;
        parts.push_back(std::move(part));
    };
    const auto capped = [&room](std::size_t cap) {
        const std::size_t left = room > kPartFrameBytes ? room - kPartFrameBytes : 0;
        return left < kSmallestUsefulPart ? 0 : (std::min)(cap, left);
    };
    const nlohmann::json env = context.Env.is_object() ? context.Env : nlohmann::json::object();
    add(ReportPartId::Version, VersionText(env));
    add(ReportPartId::CrashSummary, CrashText(crash, redactor, capped(kCrashCap)));
    // The history is made before the log, which then takes what is left, but follows it in the report.
    const std::size_t logAt = parts.size();
    add(ReportPartId::ChangeHistory, HistoryText(context.AuditEvents, redactor, capped(kHistoryCap)));
    const std::size_t historyCount = parts.size() - logAt;
    add(ReportPartId::Log, LogText(context.LogLines, redactor, capped(kLogCap)));
    if (historyCount == 1 && parts.size() == logAt + 2) {
        std::swap(parts[logAt], parts[logAt + 1]);
    }
    return parts;
}

bool HasEditedPart(const ReportDocument& doc) {
    return std::any_of(doc.Parts.begin(), doc.Parts.end(), [](const ReportPart& part) { return part.Edited; });
}

} // namespace diagnostics
} // namespace smatchet
