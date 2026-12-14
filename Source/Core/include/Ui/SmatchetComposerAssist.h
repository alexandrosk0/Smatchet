#pragma once

// The composer helper: attached to an existing description or comment box (it does not replace it, and the host keeps
// its fixed buffer), it draws a bar above the box — Template picker, Preview toggle, the Markdown hint — and swaps the
// box for a rendered preview on request. Everything it produces is ordinary text in the host's buffer, so drafts, the
// offline queue, copy and paste carry it with no new storage.
//
// Host contract. Each box has one ComposerAssistState, a file-static in the host TU. Every frame the host calls
// BeginFrame before reading its own keys (Ctrl+P toggles the preview there), then DrawBar above the box (true means a
// template rewrote the buffer). While PreviewActive is true it calls DrawPreview in place of the box. Otherwise it
// gives the box the caret when ConsumeFocusInput says so, draws the box, and calls NoteInput right after it.
// Plan: input-ux-w3-description-templates, Shared UI contract.

#include "MarkdownPreviewRender.h"

#include "imgui.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

struct CommentTemplate;

namespace smatchet {
namespace ui {
namespace composer {

/// Which helpers a host turns on.
struct ComposerOptions {
    bool templates = false;
    bool preview = false;
    bool mentions = false;
};

/// Per-box, session-only state.
struct ComposerAssistState {
    /// Text of the template this box last applied: an unedited template is replaced by the next one, not appended to.
    std::string lastAppliedTemplate;
    /// The host's input item, as NoteInput saw it last frame (0 before the first draw).
    ImGuiID inputId = 0;
    bool inputActive = false;
    bool previewOn = false;
    bool previewFocused = false;
    int previewDrawnFrame = -1; ///< ImGui frame the preview last drew; previewFocused holds only for the next frame
    bool focusPreviewPending = false;
    bool focusInputPending = false;
    /// The parsed preview, rebuilt only when the text it was built from changes.
    MarkdownPreviewRender::PreviewPlanPtr plan;
    std::uint64_t planHash = 0;
    bool planValid = false;
};

/// Called before the host's own key reads: Ctrl+P while the box holds the caret, or while the preview has the focus,
/// toggles the preview.
void BeginFrame(ComposerAssistState& state);

/// Template picker (when `opts.templates`), Preview toggle (when `opts.preview`) and the Markdown hint. A picked
/// template is applied to `buf` (bufSize bytes, NUL included) by the replace-or-append rule; text that would not fit
/// is refused with a toast. Returns true when `buf` changed: the host then stores the new text where it keeps it.
bool DrawBar(ComposerAssistState& state, const ComposerOptions& opts, const std::vector<CommentTemplate>& templates,
             char* buf, std::size_t bufSize, const std::string& projectKey);

/// Whether the box should be replaced by the preview this frame.
bool PreviewActive(const ComposerAssistState& state);

/// The rendered preview of `buf`, in a focusable child the size of the box.
void DrawPreview(ComposerAssistState& state, const char* buf, const ImVec2& size);

/// True once after the preview is turned off: the host calls ImGui::SetKeyboardFocusHere() before drawing its box,
/// so the caret goes back to it.
bool ConsumeFocusInput(ComposerAssistState& state);

/// Called right after the host draws its box: records the item id and whether it holds the caret.
void NoteInput(ComposerAssistState& state);

/// Turn the preview off and forget the applied template (the host's reset / close path).
void Reset(ComposerAssistState& state);

} // namespace composer
} // namespace ui
} // namespace smatchet
