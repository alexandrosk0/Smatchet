#pragma once

// The duration input the grid's estimate cells, the bulk edit and the worklog dialog use: a text box with a suggestions
// list, read the tolerant way ("1.5h", "90 m", "1:30"). Shared so every editor that asks for a duration offers this
// one.
//
// The caret stays in the box while the list is up. Typing narrows the list; Down opens it and moves in it, Up goes back
// up to the box; Enter puts the highlighted row in the box (a second Enter commits); Esc closes the list first.

#include "imgui.h" // ImGuiInputTextFlags / ImGuiInputTextCallback

#include <cstddef>

// Defined in TicketFieldEditor_Duration.cpp. Returns true when the edit ended: on Enter (`outExplicitSubmit`) or
// because the caret left. `outManuallyEdited` is set on Enter and when a suggestion is picked. `forceOpenPopup` marks
// the frame an edit starts: the list opens with it and the caret goes to the box; Esc then still belongs to the caller
// until an arrow key enters the list or the text changes. `typeToEditFocus`: characters typed while nothing has the
// caret go to this box.
bool DrawDurationFieldWithSuggestions(const char* label, char* buf, size_t bufSize, ImGuiInputTextFlags flags = 0,
                                      ImGuiInputTextCallback callback = nullptr, void* callbackUserData = nullptr,
                                      bool* outManuallyEdited = nullptr, bool forceOpenPopup = false,
                                      bool* outExplicitSubmit = nullptr, bool typeToEditFocus = false);

// Puts the caret back in the duration field drawn under `label` on its next frame (Enter on text that does not read).
// Call it in the same ID scope the field was drawn in.
void RequestDurationFieldRefocus(const char* label);

// Call before the field on the frame an edit starts (`forceOpenPopup`) when the text in it is already what the user
// typed: the list opens narrowed to it, and Esc closes the list first. Same ID scope as the field.
void PrimeDurationFieldTypedText(const char* label);

// Whether the field just drawn has its list up, so its caller does not draw anything else under it. Same ID scope.
bool DurationSuggestionsShown(const char* label);

// Call before the field on every frame its caller is putting the caret in it: the list, which opens when an empty field
// gets the caret, then stays closed. Same ID scope as the field.
void PrimeDurationFieldQuietFocus(const char* label);
