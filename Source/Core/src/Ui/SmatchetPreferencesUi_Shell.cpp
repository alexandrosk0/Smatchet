// Preferences window shell helpers: the left category nav rail (or the
// narrow-width category combo) with its no-match dimming, and the collapsible
// PrefsSection chrome with per-section save-semantics hints.
// The positional Begin/End frame itself stays in drawPreferencesWindow
// (SmatchetPreferencesUi.cpp); nothing here splits a positional-ImGui pair
// across the call boundary.
// Also the Jira link gesture's entry points into Preferences (open at a site row, the one-shot reveal, the row of a
// site the gesture added).

#include "SmatchetPreferencesUi_detail.h"

#include "SmatchetUI.h"
#include "ConfigManager.h"
#include "Logger.h"
#include "PreferencesSchema.h"
#include "SmatchetLocalization.h"
#include "SmatchetUiSession.h"
#include "Ui/SmatchetSubmitKeys.h"
#include "Tracker/JiraLinkGesturePure.h"
#include "Ui/SmatchetIconButtonLabel.h"
#include "Ui/SmatchetIconButtons.h"
#include "Ui/SmatchetImGuiFonts.h"

#include <algorithm>
#include <cfloat>
#include <cstdio>
#include <string>

#include "IconsFontAwesome6.h"
#include "imgui.h"

#include "SmatchetLocalizedImGui.h"
#define ImGui SmatchetLocalizedImGui

namespace SmatchetPreferencesUiDetail {

namespace {

/// One-line footer-replacement hint drawn at the top of an open section.
const char* SaveHintForSemantics(SmatchetPrefsSchema::SaveSemantics save) {
    switch (save) {
    case SmatchetPrefsSchema::SaveSemantics::SaveAndSync:
        return SmatchetLocalization::T("prefs.save_hint.save_and_sync", "Changes here apply after Save & Sync.");
    case SmatchetPrefsSchema::SaveSemantics::Autosave:
        return SmatchetLocalization::T("prefs.save_hint.autosave", "Changes save automatically.");
    case SmatchetPrefsSchema::SaveSemantics::Immediate:
        return SmatchetLocalization::T("prefs.save_hint.immediate", "Changes apply immediately.");
    case SmatchetPrefsSchema::SaveSemantics::Restart:
        return SmatchetLocalization::T("prefs.save_hint.restart", "Changes take effect after restart.");
    case SmatchetPrefsSchema::SaveSemantics::ExplicitSave:
        return SmatchetLocalization::T("prefs.save_hint.explicit_save", "Use this section's Save button to apply.");
    case SmatchetPrefsSchema::SaveSemantics::AnnotateDetached:
        return SmatchetLocalization::T("prefs.save_hint.annotate_detached",
                                       "Changes save when you finish editing a field.");
    }
    return "";
}

/// Parse the comma-joined cfg string into the session set once per app run.
/// cfg is loaded after session construction, so this must run lazily on the
/// first Preferences draw rather than in the UiDrawSession constructor.
void EnsureCollapsedSectionsLoaded(UiDrawSession& d) {
    if (d.prefsCollapsedLoaded) {
        return;
    }
    d.prefsCollapsedSections.clear();
    const std::string& joined = d.cfg.PreferencesCollapsedSections;
    std::size_t start = 0;
    while (start <= joined.size()) {
        std::size_t comma = joined.find(',', start);
        if (comma == std::string::npos) {
            comma = joined.size();
        }
        if (comma > start) {
            d.prefsCollapsedSections.insert(joined.substr(start, comma - start));
        }
        start = comma + 1;
    }
    d.prefsCollapsedLoaded = true;
}

/// Re-join the session set into the persisted cfg string and schedule the
/// debounced save.
void PersistCollapsedSections(UiDrawSession& d) {
    std::string joined;
    for (const std::string& id : d.prefsCollapsedSections) {
        if (!joined.empty()) {
            joined += ',';
        }
        joined += id;
    }
    d.cfg.PreferencesCollapsedSections = joined;
    MarkPrefsDirty(d);
}

/// One nav entry. navId is the stable "###"-suffixed ImGui id so tests and
/// translations never shift the item id; dirty appends a " *" marker to the
/// visible part only. SchemaId keys the descriptor-table category so the rail
/// can dim entries holding no search match.
struct PrefsNavEntry {
    PreferencesCategory Category;
    const char* SchemaId;
    const char* TitleEn;
    const char* NavId;
    bool Dirty;
};

/// Compose "Title###navId" / "Title *###navId" into buf and return it.
const char* ComposeNavLabel(char* buf, std::size_t bufSize, const PrefsNavEntry& e) {
    std::snprintf(buf, bufSize, "%s%s###%s", e.TitleEn, e.Dirty ? " *" : "", e.NavId);
    return buf;
}

/// Hover text for both Save & Sync buttons (rail and narrow-width combo row). English source
/// text: SmatchetIconLeadingButton translates it, and the "prefs.save_sync.tooltip" table row
/// carries the same sentence. Names the Ctrl+S shortcut drawPreferencesWindow handles.
const char* const kSaveAndSyncTooltip = "Save settings and sync issues (Ctrl+S).";

/// Both Save & Sync buttons. Greyed out, with an "All changes are saved" hover note, while no page holds
/// a staged edit: a click would only re-write the same config. A disabled button gets no hover
/// tooltip from SmatchetIconLeadingButton, hence the AllowWhenDisabled check here.
bool DrawSaveAndSyncButton(const UiDrawSession& d, const ImVec2& size) {
    const bool hasWork = PrefsSaveAndSyncHasWork(d);
    ::ImGui::BeginDisabled(!hasWork);
    const bool clicked = SmatchetIconLeadingButton(
        ICON_FA_ARROWS_ROTATE, "Save & Sync",
        smatchet::ui::KeyNamedText(SmatchetLocalization::TranslateSource(kSaveAndSyncTooltip)).c_str(), size);
    ::ImGui::EndDisabled();
    if (!hasWork && ::ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_ForTooltip)) {
        // Say the edit already landed: "Nothing to save" alone read as "your change was not saved"
        // to a user who had just ticked an autosaved setting (vsync) and expected this button.
        // Wrapped like SmatchetHelpMarker's tooltip: the sentence is too long for one line.
        if (::ImGui::BeginTooltip()) {
            ::ImGui::PushTextWrapPos(SmatchetLocalizedImGui::TooltipWrapWidth(::ImGui::GetFontSize() * 35.0f));
            ::ImGui::TextUnformatted(SmatchetLocalization::T("prefs.save_sync.nothing_to_save",
                                                             "All changes are saved. Most settings save as soon as you "
                                                             "change them; Save & Sync is only for Tracker connection, "
                                                             "MCP server and Assistant edits."));
            ::ImGui::PopTextWrapPos();
            ::ImGui::EndTooltip();
        }
    }
    return clicked && hasWork;
}

/// True when the filter is active and this category holds nothing that matches.
/// Such an entry draws disabled rather than merely dimmed: selecting it lands on
/// an empty pane, which reads as "the category is broken" instead of "your query
/// does not reach here".
bool CategoryIsEmptyUnderFilter(UiDrawSession& d, bool filtering, const char* schemaId) {
    return filtering && d.prefsFilter.CategoryMatchCount(schemaId) == 0;
}

} // namespace

void ExpandPrefsSection(UiDrawSession& d, const char* sectionId) {
    EnsureCollapsedSectionsLoaded(d);
    if (d.prefsCollapsedSections.erase(sectionId) > 0) {
        PersistCollapsedSections(d);
    }
}

bool PrefsSectionBegin(UiDrawSession& d, const char* sectionId) {
    ImGui::PushID(sectionId);
    if (d.prefsFilter.Active() && !d.prefsFilter.SectionHasMatch(sectionId)) {
        ImGui::PopID();
        return false;
    }
    EnsureCollapsedSectionsLoaded(d);
    const SmatchetPrefsSchema::PrefsSectionDesc* desc = SmatchetPrefsSchema::FindSection(sectionId);
    const char* title = desc != nullptr ? desc->TitleEn : sectionId;
    bool open = false;
    if (d.prefsFilter.Active()) {
        // While filtering, matched sections force-open; never persist that.
        ImGui::SetNextItemOpen(true, ImGuiCond_Always);
        open = ImGui::CollapsingHeader(title);
    } else {
        const bool wasOpen = d.prefsCollapsedSections.count(sectionId) == 0;
        ImGui::SetNextItemOpen(wasOpen, ImGuiCond_Always);
        open = ImGui::CollapsingHeader(title);
        if (open != wasOpen) {
            if (open) {
                d.prefsCollapsedSections.erase(sectionId);
            } else {
                d.prefsCollapsedSections.insert(sectionId);
            }
            PersistCollapsedSections(d);
        }
    }
    if (!open) {
        ImGui::PopID();
        return false;
    }
    if (desc != nullptr) {
        // "%s" indirection is mandatory: ImGui here is SmatchetLocalizedImGui, whose
        // TextDisabled translates the format string first — a translator's stray '%'
        // would then read an empty va_list.
        ImGui::TextDisabled("%s", SaveHintForSemantics(desc->Save));
    }
    return true;
}

void PrefsSectionEnd(UiDrawSession& d, const char* sectionId) {
    (void)d;
    (void)sectionId;
    ImGui::Spacing();
    ImGui::PopID();
}

void DrawPrefsNav(SmatchetUI& ui, AppController& app, UiDrawSession& d, bool trackerDirty, bool assistantDirty,
                  float bodyHeight) {
    (void)assistantDirty; // only read when the AI feature is compiled in
    // Order mirrors SmatchetPrefsSchema::Categories(); AI & Voice is compiled
    // out entirely when neither feature is built, matching the schema's guard.
    const PrefsNavEntry entries[] = {
        {PreferencesCategory::General, "general", "General", "prefsNavGeneral", false},
        {PreferencesCategory::Appearance, "appearance", "Appearance", "prefsNavAppearance", false},
        {PreferencesCategory::Tracker, "tracker", "Tracker", "prefsNavTracker", trackerDirty},
        {PreferencesCategory::Connections, "connections", "Connections", "prefsNavConnections", false},
#if defined(SMATCHET_WITH_AI) || defined(SMATCHET_WITH_WHISPER)
        {PreferencesCategory::AiVoice, "ai_voice", "AI & Voice", "prefsNavAiVoice", assistantDirty},
#endif
        {PreferencesCategory::Editing, "editing", "Editing", "prefsNavEditing", false},
        {PreferencesCategory::Shortcuts, "shortcuts", "Shortcuts", "prefsNavShortcuts", false},
        {PreferencesCategory::Annotate, "annotate", "Annotate", "prefsNavAnnotate", false},
    };
    // While filtering, a category with zero matching settings stays in place but
    // draws disabled — hiding it would make the rail jump under the cursor
    // mid-type, and leaving it clickable offers a pane that can only ever be
    // empty.
    const bool filtering = d.prefsFilter.Active();
    // Re-home the selection on every query edit (not every frame): the results
    // the user is typing towards are useless behind a category that no longer
    // matches. Between edits the selection is theirs to move.
    if (filtering && d.prefsFilter.QueryChangedThisUpdate()) {
        for (const PrefsNavEntry& e : entries) {
            if (d.prefsFilter.CategoryMatchCount(e.SchemaId) > 0) {
                d.preferencesCategory = e.Category;
                break;
            }
        }
    }
    char label[96];
    if (d.prefsNavCombo) {
        const PrefsNavEntry* current = &entries[0];
        for (const PrefsNavEntry& e : entries) {
            if (e.Category == d.preferencesCategory) {
                current = &e;
                break;
            }
        }
        // Preview text renders verbatim (no "###" id-splitting), so compose
        // the visible part only.
        char preview[96];
        std::snprintf(preview, sizeof(preview), "%s%s", current->TitleEn, current->Dirty ? " *" : "");
        // Leave room for the Save & Sync button beside the combo in narrow-width mode. The button is
        // sized from its own (translated, icon-led) label, so it never clips at a large font or on a
        // HiDPI phone; the combo takes the rest of the row. When the row cannot hold both with the combo
        // at its minimum width, the button goes on its own row instead of overflowing the panel.
        const ImGuiStyle& style = ImGui::GetStyle();
        const std::string saveLabel = SmatchetIconLeadingLabel(SmatchetAreFaIconsLoaded(), ICON_FA_ARROWS_ROTATE,
                                                               SmatchetLocalization::TranslateSource("Save & Sync"));
        const float saveButtonWidth = ImGui::CalcTextSize(saveLabel.c_str()).x + 2.0f * style.FramePadding.x;
        const float buttonSpaceNeeded = saveButtonWidth + style.ItemSpacing.x;
        const float rowWidth = ImGui::GetContentRegionAvail().x;
        const float minComboWidth = 4.0f * ImGui::GetFontSize();
        const bool buttonOnOwnRow = rowWidth - buttonSpaceNeeded < minComboWidth;
        const float comboWidth = buttonOnOwnRow ? rowWidth : rowWidth - buttonSpaceNeeded;
        ImGui::SetNextItemWidth(comboWidth);
        if (ImGui::BeginCombo("###prefsNavCombo", preview)) {
            for (const PrefsNavEntry& e : entries) {
                const bool selected = e.Category == d.preferencesCategory;
                const bool empty = CategoryIsEmptyUnderFilter(d, filtering, e.SchemaId);
                if (empty) {
                    ImGui::BeginDisabled();
                }
                if (ImGui::Selectable(ComposeNavLabel(label, sizeof(label), e), selected)) {
                    d.preferencesCategory = e.Category;
                }
                if (empty) {
                    ImGui::EndDisabled();
                }
                if (selected) {
                    ImGui::SetItemDefaultFocus();
                }
            }
            ImGui::EndCombo();
        }
        // In narrow-width combo mode, place the Save & Sync button to the right of the combo, or
        // below it when the row is too narrow for both.
        if (!buttonOnOwnRow) {
            ImGui::SameLine();
        }
        const float buttonWidth = buttonOnOwnRow ? std::min(saveButtonWidth, rowWidth) : saveButtonWidth;
        if (DrawSaveAndSyncButton(d, ImVec2(buttonWidth, 0.0f))) {
            SavePrefsStagedEditsForwarded(ui, app, d);
        }
        return;
    }
    const float railWidth = 11.0f * ImGui::GetFontSize();
    if (ImGui::BeginChild("PrefsNavRail", ImVec2(railWidth, bodyHeight))) {
        for (const PrefsNavEntry& e : entries) {
            const bool selected = e.Category == d.preferencesCategory;
            const bool empty = CategoryIsEmptyUnderFilter(d, filtering, e.SchemaId);
            if (empty) {
                ImGui::BeginDisabled();
            }
            if (ImGui::Selectable(ComposeNavLabel(label, sizeof(label), e), selected)) {
                d.preferencesCategory = e.Category;
            }
            if (empty) {
                ImGui::EndDisabled();
            }
        }
        // Save & Sync button at the bottom of the nav rail
        ImGui::Spacing();
        ImGui::Separator();
        if (DrawSaveAndSyncButton(d, ImVec2(ImGui::GetContentRegionAvail().x, 0.0f))) {
            SavePrefsStagedEditsForwarded(ui, app, d);
        }
    }
    ImGui::EndChild();
}

} // namespace SmatchetPreferencesUiDetail

void OpenPreferencesAtJiraSite(UiDrawSession& d, const std::string& authority) {
    d.showPreferences = true;
    d.requestPreferencesFocus = true;
    d.preferencesCategory = PreferencesCategory::Tracker;
    d.preferencesRevealJiraHost = authority;
}

bool ConsumePreferencesRevealRow(UiDrawSession& d, const char* rowDomain) {
    if (d.preferencesRevealJiraHost.empty() || rowDomain == nullptr) {
        return false;
    }
    if (smatchet::jira_links::ConfiguredSiteAuthority(rowDomain) != d.preferencesRevealJiraHost) {
        return false;
    }
    d.preferencesRevealJiraHost.clear();
    return true;
}

void PreferencesNoteJiraSiteAdded(UiDrawSession& d, const std::string& authority) {
    if (!d.preferencesBuffersLoaded) {
        return;
    }
    UiDrawSession::JiraBackendEditRow row;
    // A cut domain would be another host, saved with the first site's account on the next Save.
    if (authority.size() >= sizeof(row.domain)) {
        LOG_WARN("preferences: a Jira site of %zu byte(s) was added but does not fit an edit row", authority.size());
        return;
    }
    std::snprintf(row.domain, sizeof(row.domain), "%s", authority.c_str());
    row.originalDomain = authority;
    d.extraJiraRows.push_back(row);
}
