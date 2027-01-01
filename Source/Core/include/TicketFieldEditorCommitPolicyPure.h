#pragma once

#include <cstddef>
#include <cstring>

// Pure commit-vs-cancel policy for the inline cell text editor (RenderTextInlineEdit in
// TicketFieldEditor_InlineText.cpp), split out so both platform branches are unit-testable on the desktop
// test build (no ImGui, no platform macro - caller passes the compile-time isMobile value).
// WS4 item 16: desktop commits an inline edit on focus-loss (click-away), but imgui_impl_android
// maps neither Back nor any touch gesture to ImGuiKey_Escape, so the desktop Escape-cancel guard
// is unreachable on-device and every focus-loss (Back, tap-away, IME dismiss) PUT a stray edit to
// the real tracker. Mobile therefore commits ONLY on explicit submit; focus-loss cancels with no
// PUT. Soft-keyboard Enter still arrives as a real ImGuiKey_Enter (SmatchetActivity.java), so
// EnterReturnsTrue fires and on-device editing is preserved.
// estimate-edit-ux follow-up: two more rules, both gated here so they are unit-tested rather than
// re-derived in the ImGui glue. (1) A no-op edit must NEVER PUT — exiting an empty cell that was
// already empty, or clicking an existing value and releasing it unchanged, used to fire a spurious
// (often empty-valued) PUT that the tracker rejected with a toast. (2) Any focus-loss / submit /
// Escape ENDS the edit session whether or not a PUT fires — previously, refocusing an unchanged
// value and then clicking a *different* cell left the editor stuck open because nothing ended it.
namespace TicketFieldEditorCommitPolicyPure {

// True if the active inline edit should COMMIT (QueueEdit / PUT) this frame.
//   explicitSubmit - Enter / IME "Done" (InputText EnterReturnsTrue), or the phone's Back key (it keeps the text).
//   deactivated    - the input lost focus this frame (click-away / tap-away), edited or not.
//   isMobile       - touch build, where focus-loss must NOT commit (only explicit submit does).
//   valueChanged   - the edit buffer differs from the field's original value. Gates ALL commits:
//                    a no-op edit never PUTs, regardless of submit / focus-loss / platform.
inline bool ShouldCommitInlineFieldEdit(bool explicitSubmit, bool deactivated, bool isMobile, bool valueChanged) {
    if (!valueChanged) {
        return false; // no-op edit — never PUT (fixes the spurious empty / unchanged-value commit)
    }
    if (explicitSubmit) {
        return true; // Enter / IME Done always commits a real change
    }
    if (isMobile) {
        return false; // mobile: focus-loss must not commit (WS4 item 16)
    }
    return deactivated; // desktop: commit a real change on focus-loss (click-away)
}

// DR23 — true when the value loaded into the inline duration editor's fixed buffer was truncated on seed
// (the stored value is at least the buffer's capacity, so its tail was dropped). That editor
// rounds the stored value through a fixed char[N] (a plain text cell uses a std::string); committing that truncated
// copy would silently overwrite the tracker field, destroying the untruncated tail. The caller ANDs this into the
// commit gate to refuse a truncated commit (the value is preserved intact) and surface a warning, keeping the
// single-line hard cap. `bufferCapacity` is sizeof(buffer): one byte is the NUL terminator, so a value as long as the
// capacity is already cut. Pure — unit-testable without ImGui.
inline bool InlineEditLoadedTruncated(std::size_t originalValueSize, std::size_t bufferCapacity) {
    return bufferCapacity > 0 && originalValueSize >= bufferCapacity;
}

// #2600 — a rejected value the user typed is reseeded into the inline duration editor's fixed buffer only when
// it fits whole (size < capacity, one byte is the NUL). A longer one is never seeded cut short: a
// truncated seed differs from the edit's start value, so Enter / click-away would commit it and
// silently drop the tail of what the user entered (possibly mid-UTF-8 sequence). Returns true and
// copies the value (NUL-terminated) when it fits; returns false and leaves `buffer` untouched
// otherwise, so the editor keeps the live value. Pure — unit-testable without ImGui.
inline bool SeedRejectedValueIfFits(const char* value, std::size_t valueSize, char* buffer,
                                    std::size_t bufferCapacity) {
    if (value == nullptr || buffer == nullptr || valueSize >= bufferCapacity) {
        return false;
    }
    std::memcpy(buffer, value, valueSize);
    buffer[valueSize] = '\0';
    return true;
}

// True if the inline edit SESSION should end this frame (the caller commits via
// ShouldCommitInlineFieldEdit when applicable, otherwise just clears the edit state). Escape
// cancels; Enter / IME submit and focus-loss end the session whether or not a PUT fires — so
// clicking another cell after merely refocusing an unchanged value still closes the editor.
inline bool ShouldEndInlineEdit(bool escapePressed, bool explicitSubmit, bool deactivated) {
    return escapePressed || explicitSubmit || deactivated;
}

// P1.3 mobile interaction model (#1018 item 23): the TOUCH-build open-gate for a grid cell editor.
// Touch has no double-click and no hover, so tap-to-select, scroll-fling and edit-open would all
// collapse onto the single tap. Long-press is the standard Android disambiguator: a quick tap
// selects the cell / scrolls; a stationary hold past longPressThresholdSeconds over the cell opens
// the editor; a hold that drifts past the drag threshold is a scroll, not an edit-open. Split out
// here so the gesture rule is unit-tested rather than re-derived in the ImGui glue — the caller
// (TicketFieldEditor.cpp, only when SmatchetTouchEdit::TouchBuild()) feeds ImGui state in:
//   cellHovered  - ImGui::IsItemHovered() for the cell Selectable drawn immediately before.
//   primaryDown  - io.MouseDown[0] (the touch contact, mapped to the primary button on Android).
//   heldSeconds  - io.MouseDownDuration[0], ImGui's own per-frame hold timer (no custom clock).
//   dragging     - ImGui::IsMouseDragging(0): held + moved past the drag threshold = scroll.
// Desktop never calls this — it keeps its own click/double-click expression inline so its codegen
// stays byte-identical; this models ONLY the new touch branch.
inline bool ShouldOpenCellEditorByLongPress(bool cellHovered, bool primaryDown, float heldSeconds, bool dragging,
                                            float longPressThresholdSeconds) {
    return cellHovered && primaryDown && heldSeconds >= longPressThresholdSeconds && !dragging;
}

// Which gesture opens a cell editor on a touch build. Where the host routes finger input through the touch router
// (Ui/TouchInputRouter.h) a hold opens the context menu and two quick taps arrive as a double click, so the editor
// opens as on desktop. The hold opens the editor only where no router handles the finger: none installed, or touch
// gestures switched Off in Preferences.
inline bool CellEditorOpensByLongPress(bool touchBuild, bool gesturesRouted) { return touchBuild && !gesturesRouted; }

// P1.3 touch-popup commit policy (#1018 item 23 build-out (b)): the choice / labels / cascading /
// date-time editors on the touch build present an explicit Save / Cancel in their popup instead of
// committing on focus-loss. On-device a focus-loss is a Back press, a tap-away, or an IME dismiss —
// none of which can mean "commit" for a popup (in the inline text editor Back does save, through its
// explicit-submit input; a tap-away there does not). So only an explicit Save of a real change PUTs; Cancel, Back, and
// tap-away every one discard with no PUT. Split out so the popup contract is unit-tested once rather
// than re-derived in each editor's ImGui glue (TrackerLabelsEditor, TrackerDateTimeFieldEditor, the
// MultiSelect / Cascading combos).
//   savePressed  - the explicit Save / Done control in the touch popup was tapped this frame.
//   valueChanged - the edited selection / value differs from the field's original. Gates the PUT so
//                  that Saving an unchanged value never PUTs (mirrors the inline no-op-edit rule).
inline bool ShouldCommitTouchPopupEdit(bool savePressed, bool valueChanged) {
    return savePressed && valueChanged; // only an explicit Save of a real change PUTs
}

// True if the touch-popup edit SESSION should close this frame. Save, Cancel, Back, and tap-away
// all dismiss the popup; the caller PUTs via ShouldCommitTouchPopupEdit only when Save fired on a
// real change, otherwise it closes with no mutation. Mirrors ShouldEndInlineEdit for popups: the
// session always ends on any of these so the editor never sticks open after a Back / tap-away.
inline bool ShouldCloseTouchPopupEdit(bool savePressed, bool cancelPressed, bool dismissedByTapAway, bool backPressed) {
    return savePressed || cancelPressed || dismissedByTapAway || backPressed;
}

} // namespace TicketFieldEditorCommitPolicyPure
