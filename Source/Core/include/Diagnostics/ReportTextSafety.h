#ifndef SMATCHET_DIAGNOSTICS_REPORT_TEXT_SAFETY_H
#define SMATCHET_DIAGNOSTICS_REPORT_TEXT_SAFETY_H

#include <string>

// Keeps text in a problem report from being read as markup by GitHub. Pure: no file, network, thread or ImGui.

namespace smatchet {
namespace diagnostics {

/// `text` with a space after every second of several backticks or tildes in a row, so that no line of it can open or
/// close a code block, whatever surrounds it. For text Smatchet adds: a log line is no markup.
std::string WithoutFences(const std::string& text);

/// `text` inside a code block. The fence is one backtick longer than the longest run in the text, so nothing in it can
/// end the block: mentions, issue references, links, images and HTML stay plain text. The opening line carries a
/// language name, so it cannot end a block that is still open before it.
std::string FencedBlock(const std::string& text);

/// The line that closes what `text` leaves open at its end (a code fence, an HTML comment, or an HTML block that only
/// its own closing tag ends), or "" when nothing is open. Without it, the parts that follow `text` would be read as
/// its continuation.
std::string ClosingLine(const std::string& text);

} // namespace diagnostics
} // namespace smatchet

#endif // SMATCHET_DIAGNOSTICS_REPORT_TEXT_SAFETY_H
