#pragma once

// Preferences section chrome — ImGui-free so a plugin's IPluginPreferencesPage can draw its page
// in the same collapsible sections as the core pages. Promoted verbatim from the private
// Source/Core/src/Ui/SmatchetPreferencesUi_detail.h (docs/plans/whisper-prefs-plugin-surface.md S2).

struct UiDrawSession;

namespace SmatchetPreferencesUiDetail {

/// Collapsible section chrome for the Preferences right pane (rail IA — see
/// docs/plans/shipped/preferences-ia-resegmentation-and-search.md). Begin pushes
/// the section's ID scope, draws the CollapsingHeader (title from
/// SmatchetPrefsSchema::FindSection) + per-section save-semantics hint, applies
/// the persisted collapsed state, and — once the filter goes live in slice 3 —
/// hides the section on no-match / force-expands it on match. Returns true when
/// the body should draw; on false it has already popped the ID scope. End pops
/// the ID scope and adds trailing spacing. Both defined in
/// SmatchetPreferencesUi_Shell.cpp so ImGui stays out of this header; the
/// template below is the only sanctioned call shape (a Begin/End pair never
/// spans two functions — SmatchetUI.h contract).
bool PrefsSectionBegin(UiDrawSession& d, const char* sectionId);
/// Opens a collapsed section and persists that, for a command that must land inside it.
void ExpandPrefsSection(UiDrawSession& d, const char* sectionId);
void PrefsSectionEnd(UiDrawSession& d, const char* sectionId);

template <typename BodyFn> inline void PrefsSection(UiDrawSession& d, const char* sectionId, BodyFn&& body) {
    if (PrefsSectionBegin(d, sectionId)) {
        body();
        PrefsSectionEnd(d, sectionId);
    }
}

} // namespace SmatchetPreferencesUiDetail
