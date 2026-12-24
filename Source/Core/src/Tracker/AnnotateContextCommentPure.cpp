#include "Tracker/AnnotateContextCommentPure.h"

#include "MarkdownFencePure.h"
#include "Tracker/CommentBlobFormatPure.h"

#include <string>

namespace smatchet {
namespace tracker {

std::string BuildAnnotateContextCommentMarkdown(const AnnotateContextFields& fields) {
    const std::string line = std::to_string(fields.LineNumber);
    std::string md =
        EscapeMarkdownText("Annotate \xE2\x80\x94 " + fields.P4User + " | " + fields.FunctionName + " | " +
                           fields.FilePath + ":" + line + " | CL " + fields.Changelist + " | " + fields.Date);
    md += "\n\n";
    if (fields.Approximated) {
        md += EscapeMarkdownText("Note: annotate is approximated (exact line not found in annotate).");
        md += "\n\n";
    }
    const std::string code =
        "L" + line + "  CL:" + fields.Changelist + "  " + fields.P4User + "\n" + fields.CodeSnippet;
    const std::string fence = MarkdownFenceFor(code);
    md += fence + "cpp\n" + code;
    if (!code.empty() && code.back() != '\n') {
        md += '\n';
    }
    md += fence + "\n";
    return md;
}

} // namespace tracker
} // namespace smatchet
