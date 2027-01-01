// Appearance category of the Preferences window: theme & font, layout & density,
// display. The Updates / date-format / storage / local-database blocks that used
// to live here moved to General (SmatchetPreferencesUi_General.cpp). The
// ticket-change-monitor body stays in this TU but is drawn by the Tracker page,
// which owns the section it now belongs to.

#include "SmatchetPreferencesUi_detail.h"
#include "SmatchetUI.h"
#include "ConfigManager.h"
#include "SmatchetHelpMarker.h"
#include "SmatchetImGuiFonts.h"
#include "Ui/SmatchetCjkFonts.h"
#include "SmatchetLocalization.h"
#include "SmatchetUiSession.h"
#include "TouchGesturePure.h"
#include "Ui/SmatchetInput.h"
#include "Ui/TouchInputRouter.h"
#include "VsyncControl.h"

#include "imgui.h"
#include "SmatchetLocalizedImGui.h"
// Routes all ImGui::* calls in this TU through the localization/wrapper namespace.
#define ImGui SmatchetLocalizedImGui

#include <cstring>
#include <string>
#include <utility>
#include <vector>

namespace {

// Theme & font section: the application font combo. The UI-language combo that
// used to sit beside it now lives in General > Language & region.
void DrawAppearanceTypographySection(UiDrawSession& d) {
    const char* fonts[] = {
        "Segoe UI",       "Proggy (Clean/Default)", "Consolas",     "Arial",  "Courier New", "Georgia",
        "Lucida Console", "Microsoft Sans Serif",   "Trebuchet MS", "Verdana"};
    int currentFontIdx = 0;
    for (int i = 0; i < 10; ++i) {
        if (d.cfg.SelectedFontName == fonts[i]) {
            currentFontIdx = i;
            break;
        }
    }
    if (!d.prefsFilter.ShowSetting("appearance.theme_font.font")) {
        return;
    }
    if (ImGui::Combo(SmatchetPreferencesUiDetail::PhoneFieldLabel("Application Font").c_str(), &currentFontIdx, fonts,
                     10)) {
        d.cfg.SelectedFontName = fonts[currentFontIdx];
        MarkPrefsDirty(d);
        SmatchetRequestFontReload(d.cfg.SelectedFontName, static_cast<float>(d.cfg.FontSizePt));
    }
    ImGui::SetItemTooltip("Application-wide font; applies instantly.");
    ImGui::SameLine();
    SmatchetHelpMarker::Render("prefs.appearance.font.help",
                               "Select the typography for the entire application. Rebuilds and reloads the "
                               "font atlas instantly.");
}

// Glyphs for Chinese, Japanese and Korean text, off by default (INPUT_UX_AUDIT.md #11).
void DrawAppearanceCjkRow(UiDrawSession& d) {
    if (!d.prefsFilter.ShowSetting("appearance.theme_font.cjk")) {
        return;
    }
    const bool available = SmatchetCjkFontsAvailable();
    if (!available && !d.cfg.CjkGlyphs && SmatchetPreferencesUiDetail::PhoneFieldLayout()) {
        return; // the fonts are those of Windows: a phone could only show a switch that never works
    }
    ImGui::BeginDisabled(!available && !d.cfg.CjkGlyphs); // a saved "on" can always be switched off
    if (ImGui::Checkbox("Show Chinese, Japanese and Korean text", &d.cfg.CjkGlyphs)) {
        SmatchetSetCjkGlyphs(d.cfg.CjkGlyphs);
        MarkPrefsDirty(d);
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    SmatchetHelpMarker::Render("prefs.appearance.cjk.help",
                               "Draws these characters with the fonts of Windows instead of boxes. Applies at once and "
                               "takes about 50 MB of memory while it is on.");
    if (!available) {
        ImGui::TextDisabled("%s", SmatchetLocalization::T("prefs.appearance.cjk.none",
                                                          "This system has none of the fonts for these characters."));
    }
}

// "Display" block — render/swapchain toggles. The vsync checkbox applies live
// via the smatchet::vsync hub (render loop picks it up next frame) and persists
// with the prefs Save like the sibling Appearance toggles.
void DrawAppearanceDisplaySection(UiDrawSession& d) {
    if (d.prefsFilter.ShowSetting("appearance.display.vsync")) {
        if (ImGui::Checkbox("Enable vsync", &d.cfg.VsyncEnabled)) {
            smatchet::vsync::SetEnabled(d.cfg.VsyncEnabled);
            MarkPrefsDirty(d);
        }
        ImGui::SetItemTooltip("Sync rendering with the monitor refresh rate.");
        ImGui::SameLine();
        SmatchetHelpMarker::Render("prefs.appearance.vsync.help",
                                   "Synchronize rendering with the monitor refresh rate. Disabling uncaps the "
                                   "frame rate (higher CPU/GPU usage).");
    }
}

// Layout-mode block of Display: Desktop / Mobile / Auto selector. Auto resolves by
// viewport width per frame; Desktop/Mobile pin the mode. The combo index maps 1:1
// onto the UiMode enum order (Desktop=0/Mobile=1/Auto=2).
void DrawAppearanceUiModeSection(UiDrawSession& d) {
    if (!d.prefsFilter.ShowSetting("appearance.layout_density.ui_mode")) {
        return;
    }
    ImGui::TextUnformatted("Layout mode");
    ImGui::Separator();
    const char* modes[] = {SmatchetLocalization::T("prefs.uimode.desktop", "Desktop"),
                           SmatchetLocalization::T("prefs.uimode.mobile", "Mobile"),
                           SmatchetLocalization::T("prefs.uimode.auto", "Auto (by width)")};
    int currentMode = static_cast<int>(d.cfg.UiMode);
    if (ImGui::Combo(SmatchetPreferencesUiDetail::PhoneFieldLabel("UI mode").c_str(), &currentMode, modes,
                     IM_ARRAYSIZE(modes))) {
        if (currentMode >= 0 && currentMode <= 2) {
            d.cfg.UiMode = static_cast<UiMode>(currentMode);
            MarkPrefsDirty(d);
        }
    }
    ImGui::SetItemTooltip("Desktop = docking workspace. Mobile = single-column shell with top bar + bottom nav. "
                          "Auto switches by window width.");
}

// Touchscreen block of Layout & density: Auto / On / Off plus the long-press hold time.
// The combo index maps 1:1 onto the TouchInputMode enum order (Auto=0/On=1/Off=2).
void DrawAppearanceTouchSection(UiDrawSession& d) {
    const bool showMode = d.prefsFilter.ShowSetting("appearance.layout_density.touch_input");
    const bool showHold = d.prefsFilter.ShowSetting("appearance.layout_density.touch_long_press");
    // Only where the host installed a touch router (desktop hosts and Android; a CLI context has none).
    if ((!showMode && !showHold) ||
        smatchet::ui::touch::TouchInputRouter::ForContext(ImGui::GetCurrentContext()) == nullptr) {
        return;
    }
    ImGui::Spacing();
    ImGui::TextUnformatted("Touchscreen");
    ImGui::Separator();
    if (showMode) {
        const char* modes[] = {SmatchetLocalization::T("prefs.touch.auto", "Auto (bigger targets once touched)"),
                               SmatchetLocalization::T("prefs.touch.on", "On (always touch-sized)"),
                               SmatchetLocalization::T("prefs.touch.off", "Off (finger acts as a mouse)")};
        int current = static_cast<int>(d.cfg.TouchInput);
        if (ImGui::Combo(SmatchetPreferencesUiDetail::PhoneFieldLabel("Touch input").c_str(), &current, modes,
                         IM_ARRAYSIZE(modes))) {
            if (current >= 0 && current <= 2) {
                d.cfg.TouchInput = static_cast<TouchInputMode>(current);
                MarkPrefsDirty(d);
            }
        }
        ImGui::SetItemTooltip("Finger gestures: drag to scroll, hold to open the context menu, tap to show a "
                              "tooltip, double-tap to edit a cell. Off turns the gestures off.");
    }
    if (showHold) {
        float hold = SmatchetTouchGesturePure::ClampLongPressSeconds(d.cfg.TouchLongPressSeconds);
        ImGui::BeginDisabled(d.cfg.TouchInput == TouchInputMode::Off);
        if (ImGui::SliderFloat(SmatchetPreferencesUiDetail::PhoneFieldLabel("Long-press delay").c_str(), &hold,
                               SmatchetTouchGesturePure::kMinLongPressSeconds,
                               SmatchetTouchGesturePure::kMaxLongPressSeconds, "%.2f s",
                               ImGuiSliderFlags_AlwaysClamp)) {
            d.cfg.TouchLongPressSeconds = hold;
            MarkPrefsDirty(d);
        }
        // A finger drag moves the slider. On the phone it fills the page's width, so only a sideways one does and a
        // swipe up or down scrolls.
        if (d.effectiveUiMode == EffectiveUiMode::Mobile) {
            smatchet::ui::touch::MarkLastItemAsSidewaysDragSurface();
        } else {
            smatchet::ui::touch::MarkLastItemAsTouchDragSurface();
        }
        ImGui::SetItemTooltip("How long to hold a finger still before the context menu opens.");
        ImGui::EndDisabled();
    }
}

void DrawMobileNavPagesEditor(UiDrawSession& d, std::vector<std::string>& nav);
void DrawMobileHomePageCombo(UiDrawSession& d, std::vector<std::string>& nav);

// Mobile-shell customization (Layout & density): touch density, bottom-nav page
// order + show/hide, and the home page. Only meaningful in Mobile/Auto, but shown
// always so the layout is configurable from a desktop session. Every mutation
// re-runs ConfigManager::SanitizeMobileNav (drop-unknown / dedup / >=1-visible /
// home-present guards) then MarkPrefsDirty for the debounced save.
void DrawAppearanceMobileSection(UiDrawSession& d) {
    const bool showDensity = d.prefsFilter.ShowSetting("appearance.layout_density.mobile_density");
    const bool showNavPages = d.prefsFilter.ShowSetting("appearance.layout_density.mobile_nav_pages");
    const bool showHomePage = d.prefsFilter.ShowSetting("appearance.layout_density.mobile_home_page");
    if (!showDensity && !showNavPages && !showHomePage) {
        return;
    }
    ImGui::Spacing();
    ImGui::TextUnformatted("Mobile layout");
    ImGui::Separator();

    // Touch density radio.
    if (showDensity) {
        int density = static_cast<int>(d.cfg.MobileTouchDensity);
        bool densityChanged = false;
        densityChanged |= ImGui::RadioButton("Compact", &density, static_cast<int>(MobileTouchDensity::Compact));
        ImGui::SameLine();
        densityChanged |=
            ImGui::RadioButton("Comfortable", &density, static_cast<int>(MobileTouchDensity::Comfortable));
        if (densityChanged) {
            d.cfg.MobileTouchDensity = static_cast<MobileTouchDensity>(density);
            MarkPrefsDirty(d);
        }
        ImGui::SetItemTooltip("Comfortable enlarges hit targets and fonts; Compact trades reach for density.");
    }

    // Bottom-nav editor: visible pages first (ordered, with up/down + hide), then
    // the remaining hidden pages as unchecked rows to re-add. One descriptor covers
    // the whole editor — its per-row controls are not individually filterable.
    if (!showNavPages && !showHomePage) {
        return;
    }
    std::vector<std::string>& nav = d.cfg.MobileNavPages;
    if (showNavPages) {
        DrawMobileNavPagesEditor(d, nav);
    }
    if (!showHomePage) {
        return;
    }
    DrawMobileHomePageCombo(d, nav);
}

// Ordered visible-page rows (hide / reorder) followed by the hidden pages as
// unchecked rows to re-add. Split out of DrawAppearanceMobileSection so neither
// half crosses the function-length cap once the filter gates are in.
void DrawMobileNavPagesEditor(UiDrawSession& d, std::vector<std::string>& nav) {
    ImGui::Spacing();
    ImGui::TextDisabled("Bottom navigation");
    static const char* const kAllPageIds[] = {"grid", "views", "log", "settings", "ai"};
    const bool phone = d.effectiveUiMode == EffectiveUiMode::Mobile; // full height under a finger

    for (int i = 0; i < static_cast<int>(nav.size()); ++i) {
        ImGui::PushID(i);
        // Explicit hide action — a button, not a checkbox seeded to a constant. A visible
        // page only ever has one meaningful action here: drop it from the ordered nav list.
        // Re-adding a hidden page is handled by the separate unchecked-rows loop below.
        if (phone ? ImGui::Button("Hide") : ImGui::SmallButton("Hide")) {
            nav.erase(nav.begin() + i);
            ConfigManager::SanitizeMobileNav(d.cfg);
            MarkPrefsDirty(d);
            ImGui::PopID();
            break;
        }
        ImGui::SameLine();
        if (ImGui::ArrowButton("##up", ImGuiDir_Up) && i > 0) {
            std::swap(nav[static_cast<std::size_t>(i)], nav[static_cast<std::size_t>(i - 1)]);
            ConfigManager::SanitizeMobileNav(d.cfg);
            MarkPrefsDirty(d);
        }
        ImGui::SameLine();
        if (ImGui::ArrowButton("##down", ImGuiDir_Down) && i + 1 < static_cast<int>(nav.size())) {
            std::swap(nav[static_cast<std::size_t>(i)], nav[static_cast<std::size_t>(i + 1)]);
            ConfigManager::SanitizeMobileNav(d.cfg);
            MarkPrefsDirty(d);
        }
        ImGui::SameLine();
        if (phone) {
            ImGui::AlignTextToFramePadding();
        }
        ImGui::TextUnformatted(mobileNavPageLabel(nav[static_cast<std::size_t>(i)]).c_str());
        ImGui::PopID();
    }

    for (const char* id : kAllPageIds) {
        bool present = false;
        for (const std::string& cur : nav) {
            if (cur == id) {
                present = true;
                break;
            }
        }
        if (present) {
            continue;
        }
        ImGui::PushID(id);
        bool visible = false;
        if (ImGui::Checkbox("##vis", &visible)) {
            nav.push_back(id);
            ConfigManager::SanitizeMobileNav(d.cfg);
            MarkPrefsDirty(d);
        }
        ImGui::SameLine();
        ImGui::TextDisabled("%s (hidden)", mobileNavPageLabel(id).c_str());
        ImGui::PopID();
    }
}

// Home page combo, chosen from the visible pages.
void DrawMobileHomePageCombo(UiDrawSession& d, std::vector<std::string>& nav) {
    ImGui::Spacing();
    int homeIdx = 0;
    std::vector<std::string> homeLabels;
    for (int i = 0; i < static_cast<int>(nav.size()); ++i) {
        homeLabels.push_back(mobileNavPageLabel(nav[static_cast<std::size_t>(i)]));
        if (nav[static_cast<std::size_t>(i)] == d.cfg.MobileHomePage) {
            homeIdx = i;
        }
    }
    // ImGui::Combo wants a const char* array; build it after homeLabels is fully
    // populated so the std::string storage no longer reallocates (the pointers
    // stay valid for the Combo call).
    std::vector<const char*> homeLabelPtrs;
    homeLabelPtrs.reserve(homeLabels.size());
    for (const std::string& label : homeLabels) {
        homeLabelPtrs.push_back(label.c_str());
    }
    if (!homeLabelPtrs.empty() &&
        ImGui::Combo(SmatchetPreferencesUiDetail::PhoneFieldLabel("Home page").c_str(), &homeIdx, homeLabelPtrs.data(),
                     static_cast<int>(homeLabelPtrs.size()))) {
        if (homeIdx >= 0 && homeIdx < static_cast<int>(nav.size())) {
            d.cfg.MobileHomePage = nav[static_cast<std::size_t>(homeIdx)];
            ConfigManager::SanitizeMobileNav(d.cfg);
            MarkPrefsDirty(d);
        }
    }
    ImGui::SetItemTooltip("The page shown first when the mobile shell opens.");
}

} // namespace

// Ticket-change monitor body (docs/plans/ticket-change-monitor.md). Enable toggle +
// poll-interval slider (greyed when the monitor is off). Both persist via MarkPrefsDirty,
// and the interval matches the [30, 3600] s load-clamp band. Lives here for history but the
// Tracker page owns the surrounding PrefsSection.
void DrawTrackerNotificationsSectionBody(UiDrawSession& d) {
    if (d.prefsFilter.ShowSetting("tracker.notifications.enabled")) {
        if (ImGui::Checkbox("Notify me when tracked issues change", &d.cfg.TicketChangeMonitorEnabled)) {
            MarkPrefsDirty(d);
        }
        ImGui::SetItemTooltip("Periodically poll the backend for changes to the open panes' tickets. "
                              "When enabled, this also gates the grid's refresh interval below.");
    }
    if (d.prefsFilter.ShowSetting("tracker.notifications.interval")) {
        ImGui::BeginDisabled(!d.cfg.TicketChangeMonitorEnabled);
        // Typed, not a slider: 30..3600 s is too wide to set precisely by dragging (#84).
        if (SmatchetInput::BoundedInt(
                SmatchetPreferencesUiDetail::PhoneFieldLabel(
                    "Grid refresh & notify interval (seconds)",
                    SmatchetPreferencesUiDetail::RangeTrailingWidth("(30-3600)"))
                    .c_str(),
                d.cfg.TicketChangeMonitorIntervalSec, 30, 3600, 30,
                "How often to check tracked issues for updates. This refreshes the grid's data "
                "and (if enabled above) raises a toast. Lower = faster updates, more requests.")) {
            MarkPrefsDirty(d);
        }
        ImGui::EndDisabled();
    }
}

void DrawAppearancePreferencesTab(UiDrawSession& d) {
    SmatchetPreferencesUiDetail::PrefsSection(d, "appearance.theme_font", [&] {
        DrawAppearanceTypographySection(d);
        DrawAppearanceCjkRow(d);
    });
    SmatchetPreferencesUiDetail::PrefsSection(d, "appearance.layout_density", [&] {
        DrawAppearanceUiModeSection(d);
        DrawAppearanceMobileSection(d);
        DrawAppearanceTouchSection(d);
    });
    SmatchetPreferencesUiDetail::PrefsSection(d, "appearance.display", [&] { DrawAppearanceDisplaySection(d); });
}
