#pragma once

// The duration input the grid's estimate cells and the worklog dialog use: a text box with a suggestions list, read
// the tolerant way ("1.5h", "90 m", "1:30"). Shared so every editor that asks for a duration offers this one.

#include "imgui.h" // ImGuiInputTextFlags / ImGuiInputTextCallback

#include <cstddef>

// Defined in TicketFieldEditor.cpp.
bool DrawDurationFieldWithSuggestions(const char* label, char* buf, size_t bufSize, ImGuiInputTextFlags flags = 0,
                                      ImGuiInputTextCallback callback = nullptr, void* callbackUserData = nullptr,
                                      bool* outManuallyEdited = nullptr, bool forceOpenPopup = false,
                                      bool* outExplicitSubmit = nullptr, bool typeToEditFocus = false);

// Puts the caret back in the duration field drawn under `label` on its next frame (Enter on text that does not read).
// Call it in the same ID scope the field was drawn in.
void RequestDurationFieldRefocus(const char* label);
