#include "Ui/SmatchetLayoutUndo.h"

#include "ConfigSaveWorker.h"
#include "Logger.h"
#include "SmatchetUiSession.h"
#include "SmatchetWindowExpand.h"

#include "imgui.h"
#include "imgui_internal.h" // MarkIniSettingsDirty

#include <cstddef>
#include <string>
#include <unordered_set>
#include <vector>

namespace smatchet {
namespace ui {

namespace {

// The windows a reset opens or closes.
const std::vector<bool UiDrawSession::*>& ResetWindowFlags() {
    static const std::vector<bool UiDrawSession::*> flags = {
        &UiDrawSession::showViewsDashboard,      &UiDrawSession::showPerformance, &UiDrawSession::showAnnotateAnalysis,
        &UiDrawSession::showBulkImport,          &UiDrawSession::showBulkExport,  &UiDrawSession::showAuditTrail,
        &UiDrawSession::showLogWindow,
#if defined(SMATCHET_WITH_LUA_AUTOMATION)
        &UiDrawSession::showLuaAutomationWindow,
#endif
#if defined(SMATCHET_WITH_MCP)
        &UiDrawSession::showMcpServerWindow,
#endif
    };
    return flags;
}

// The panel settings a reset, or the menu action that asked for it, changes.
const std::vector<bool TrackerConfig::*>& ResetConfigFlags() {
    static const std::vector<bool TrackerConfig::*> flags = {
        &TrackerConfig::PrimarySideBarOnRight, &TrackerConfig::ShowPanel, &TrackerConfig::ShowPrimarySideBar,
        &TrackerConfig::AssistantPanelOnSecondarySide, &TrackerConfig::ShowSecondarySideBar};
    return flags;
}

const std::vector<EdgePanelDragState UiDrawSession::*>& EdgePanels() {
    static const std::vector<EdgePanelDragState UiDrawSession::*> panels = {
        &UiDrawSession::bottomPanelDrag, &UiDrawSession::viewsColumnDrag, &UiDrawSession::primarySideBarDrag,
        &UiDrawSession::secondarySideBarDrag};
    return panels;
}

} // namespace

struct LayoutSnapshot {
    std::string Ini;
    std::vector<bool> Windows;              ///< by ResetWindowFlags
    std::vector<bool> Config;               ///< by ResetConfigFlags
    std::vector<EdgePanelDragState> Panels; ///< by EdgePanels: which tabs a hidden panel brings back
    std::unordered_set<std::string> PendingReDock;
    TrackerConfig::PanelPosition PanelSide = TrackerConfig::PanelPosition::Bottom;
    EffectiveUiMode Mode = EffectiveUiMode::Desktop; ///< the mobile layout has its own dock tree and file
};

std::shared_ptr<const LayoutSnapshot> CaptureLayout(const UiDrawSession& d) {
    const std::shared_ptr<LayoutSnapshot> snapshot = std::make_shared<LayoutSnapshot>();
    std::size_t size = 0;
    const char* const ini = ImGui::SaveIniSettingsToMemory(&size);
    snapshot->Ini.assign(ini != nullptr ? ini : "");
    // The capture reset ImGui's own save timer: whatever it was about to write still has to reach the file.
    ImGui::MarkIniSettingsDirty();
    for (bool UiDrawSession::* const flag : ResetWindowFlags()) {
        snapshot->Windows.push_back(d.*flag);
    }
    for (bool TrackerConfig::* const flag : ResetConfigFlags()) {
        snapshot->Config.push_back(d.cfg.*flag);
    }
    for (EdgePanelDragState UiDrawSession::* const panel : EdgePanels()) {
        EdgePanelDragState kept; // what a hidden panel shows again, and nothing of a drag in progress
        kept.restoreKeys = (d.*panel).restoreKeys;
        kept.restoreExtent = (d.*panel).restoreExtent;
        kept.collapseSeq = (d.*panel).collapseSeq;
        snapshot->Panels.push_back(kept);
    }
    snapshot->PendingReDock = d.pendingReDockWindows;
    snapshot->PanelSide = d.cfg.PanelDockSide;
    snapshot->Mode = d.effectiveUiMode;
    return snapshot;
}

bool RestoreLayout(UiDrawSession& d, const LayoutSnapshot& snapshot) {
    if (d.effectiveUiMode != snapshot.Mode) {
        LOG_WARN("Layout: the reset was not undone, the app changed between the desktop and the mobile layout");
        return false;
    }
    SmatchetWindowExpand::Reset(d);
    for (std::size_t i = 0; i < snapshot.Windows.size(); ++i) {
        d.*ResetWindowFlags()[i] = snapshot.Windows[i];
    }
    for (std::size_t i = 0; i < snapshot.Config.size(); ++i) {
        d.cfg.*ResetConfigFlags()[i] = snapshot.Config[i];
    }
    for (std::size_t i = 0; i < snapshot.Panels.size(); ++i) {
        d.*EdgePanels()[i] = snapshot.Panels[i];
    }
    d.cfg.PanelDockSide = snapshot.PanelSide;
    // The reset keeps forcing every window into its default slot for a few frames, and a closed one when it next
    // opens. That must stop, or it would undo the undo.
    d.pendingReDockWindows = snapshot.PendingReDock;
    d.layoutForceDefaultsFrames = 0;
#if defined(SMATCHET_WITH_AI)
    d.assistantPendingSideSwap = false;
#endif
    // Rebuilds the dock tree and gives every window the reset moved its old rectangle and dock slot.
    ImGui::LoadIniSettingsFromMemory(snapshot.Ini.c_str(), snapshot.Ini.size());
    ImGui::MarkIniSettingsDirty(); // the reset already wrote the default layout to the file
    smatchet::config_save::EnqueueTrackerConfig(d.cfg);
    return true;
}

} // namespace ui
} // namespace smatchet
