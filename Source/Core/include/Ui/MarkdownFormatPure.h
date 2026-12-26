#pragma once

// Ctrl+B and Ctrl+I in a Markdown text box: which characters to replace so that the selection gains or loses its
// bold or italic marks. Pure: byte offsets in, one replacement out; the text widgets (SmatchetComposerAssist.cpp,
// the long-text editor) apply it.

#include <cstddef>
#include <string>

namespace smatchet {
namespace ui {

enum class InlineFormat { Bold, Italic };

/// Replace [Begin, End) with Text, then select [SelStart, SelEnd) (offsets in the new text). Changed is false when
/// there is nothing to do; a caret move alone is a change with an empty replacement.
struct FormatEdit {
    bool Changed = false;
    std::size_t Begin = 0;
    std::size_t End = 0;
    std::string Text;
    std::size_t SelStart = 0;
    std::size_t SelEnd = 0;
};

/// Toggles `**` (bold) or `*` (italic) on the selection. A selection that already has the marks, inside or just
/// outside it, loses them; the words stay selected either way, so a second press undoes the first. Spaces at the
/// ends stay outside the marks. A selection over several lines is marked line by line, after any list, heading or
/// quote prefix, since emphasis does not cross a paragraph. With no selection it puts a pair of marks around the
/// caret, removes an empty pair, or steps the caret over the closing marks it stands before.
FormatEdit ToggleInlineFormat(const std::string& text, std::size_t selStart, std::size_t selEnd, InlineFormat format);

} // namespace ui
} // namespace smatchet
