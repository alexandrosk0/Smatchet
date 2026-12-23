// Draws a McpServerStatus snapshot; server logic stays in McpPlugin (Source/Plugins/Mcp/AGENTS.md).
#include "SmatchetMcpServerUi.h"

#if defined(SMATCHET_WITH_MCP)

#include "AppController.h"
#include "ConfigManager.h"
#include "McpServerStatus.h"
#include "PluginHost.h"
#include "McpServerInfoTextPure.h"
#include "SmatchetUiSession.h"
#include "SmatchetWindowExpand.h"
#include "Ui/GestureKeys.h"
#include "Ui/SmatchetToolWindowLayout.h"

#include "imgui.h"
#include "SmatchetLocalizedImGui.h"
// Routes all ImGui::* calls in this TU through the localization/wrapper namespace.
#define ImGui SmatchetLocalizedImGui

#include <algorithm>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <cmath>
#include <limits>
#include <string>
#include <vector>

namespace {

ImVec4 BlendRgba(const ImVec4& a, const ImVec4& b, float t) {
    const float u = (std::max)(0.f, (std::min)(1.f, t));
    return ImVec4(a.x + (b.x - a.x) * u, a.y + (b.y - a.y) * u, a.z + (b.z - a.z) * u, a.w + (b.w - a.w) * u);
}

/** Read-only multiline so the user can drag-select and Ctrl+C (plain Text/BulletText is not selectable). */
void DrawCopyableMultiline(const char* id, const std::string& text, float heightPx, std::vector<char>& scratch) {
    const size_t need = text.size() + 1u;
    if (scratch.size() < need) {
        scratch.resize(need + 1024u);
    }
    if (!text.empty()) {
        std::memcpy(scratch.data(), text.data(), text.size());
    }
    scratch[text.size()] = '\0';
    const ImGuiInputTextFlags flags = ImGuiInputTextFlags_ReadOnly;
    ImGui::InputTextMultiline(id, scratch.data(), static_cast<int>(scratch.size()), ImVec2(-1.0f, heightPx), flags);
}

void SaveMcpWindowLayoutDebounced(UiDrawSession& d) {
    static std::chrono::steady_clock::time_point s_lastWrite{};
    static float s_infoH = std::numeric_limits<float>::quiet_NaN();
    static float s_actH = 0.f;

    const auto differs = [](float a, float b) { return std::fabs(a - b) > 0.75f; };

    const bool haveSnap = !std::isnan(s_infoH);
    const bool diff = !haveSnap || differs(d.cfg.McpServerInfoPanelHeightPx, s_infoH) ||
                      differs(d.cfg.McpServerActivityPanelHeightPx, s_actH);
    if (!diff) {
        return;
    }

    const auto now = std::chrono::steady_clock::now();
    if (haveSnap && now - s_lastWrite < std::chrono::milliseconds(350)) {
        return;
    }
    s_lastWrite = now;
    s_infoH = d.cfg.McpServerInfoPanelHeightPx;
    s_actH = d.cfg.McpServerActivityPanelHeightPx;
    ConfigManager::Save(d.cfg);
}

const SmatchetToolWindowLayout::Spec kMcpWindow = {
    "mcp",                  // LayoutKey
    ImVec2(0.34f, 0.70f),   // ViewportShare
    ImVec2(420.0f, 420.0f), // MinSize
    ImVec2(520.0f, 640.0f), // MaxSize
    ImVec2(480.0f, 520.0f), // NoViewportSize
    ImVec2(360.0f, 320.0f), // RepairBelow
    true,                   // FollowsLayoutReset
};

} // namespace

void SmatchetDrawMcpServerPanel(const AppController& app, const TrackerConfig& cfgOnDisk, UiDrawSession& d) {
    static std::vector<char> s_infoScratch;
    static std::vector<char> s_logScratch;

    ImGui::TextUnformatted("Select text below and use Ctrl+C to copy.");
    ImGui::Spacing();

    ImGui::TextUnformatted("Recent actions");
    const std::vector<std::string> log = app.CopyMcpActivityLog();
    std::string logText;
    if (log.empty()) {
        logText = "No MCP activity yet.\n";
    } else {
        logText.reserve(log.size() * 64u);
        for (auto it = log.rbegin(); it != log.rend(); ++it) {
            const std::string& lineEntry = *it;
            logText += lineEntry;
            logText.push_back('\n');
        }
    }
    float actH = d.cfg.McpServerActivityPanelHeightPx;
    actH = (std::max)(80.0f, (std::min)(480.0f, actH));
    d.cfg.McpServerActivityPanelHeightPx = actH;

    const std::uint64_t trafficEp = app.GetMcpHttpTrafficEpoch();
    static std::uint64_t s_lastTrafficEp = 0;
    static std::chrono::steady_clock::time_point s_activityFlashUntil{};
    const auto nowFlash = std::chrono::steady_clock::now();
    if (trafficEp != s_lastTrafficEp) {
        if (trafficEp != 0) {
            s_activityFlashUntil = nowFlash + std::chrono::seconds(1);
        }
        s_lastTrafficEp = trafficEp;
    }
    float flashStrength = 0.f;
    if (nowFlash < s_activityFlashUntil) {
        const auto msLeft =
            std::chrono::duration_cast<std::chrono::milliseconds>(s_activityFlashUntil - nowFlash).count();
        flashStrength = static_cast<float>(msLeft) / 1000.f;
    }
    const int stylePush = (flashStrength > 0.001f) ? 2 : 0;
    if (stylePush != 0) {
        const ImVec4 frameBg = ImGui::GetStyleColorVec4(ImGuiCol_FrameBg);
        const ImVec4 warmFill(0.52f, 0.44f, 0.14f, 1.f);
        ImGui::PushStyleColor(ImGuiCol_FrameBg, BlendRgba(frameBg, warmFill, flashStrength * 0.55f));
        const ImVec4 border = ImGui::GetStyleColorVec4(ImGuiCol_Border);
        const ImVec4 warmBorder(0.95f, 0.78f, 0.22f, 1.f);
        ImGui::PushStyleColor(ImGuiCol_Border, BlendRgba(border, warmBorder, flashStrength * 0.85f));
    }
    DrawCopyableMultiline("##mcp_activity_log", logText, actH, s_logScratch);
    if (stylePush != 0) {
        ImGui::PopStyleColor(stylePush);
    }

    ImGui::Separator();
    ImGui::Spacing();

    // Diagnostics text assembly is pure (no ImGui) — built in McpServerInfoTextPure.h so the
    // config/runtime branch matrix is bucket-A testable. Resolve the runtime status snapshot
    // here; nullptr signals "no runtime plugin host registered".
    const ::PluginHost* ph = app.RuntimePluginHost();
    McpServerStatus runtimeStatus;
    const McpServerStatus* statusPtr = nullptr;
    if (ph != nullptr) {
        runtimeStatus = ph->GetMcpServerStatus();
        statusPtr = &runtimeStatus;
    }
    const std::string info = smatchet::mcp_ui::BuildMcpServerInfoText(cfgOnDisk, statusPtr);

    const float line = ImGui::GetTextLineHeightWithSpacing();
    float infoH = d.cfg.McpServerInfoPanelHeightPx;
    if (infoH < 80.0f) {
        infoH = line * 18.0f;
    }
    DrawCopyableMultiline("##mcp_server_info", info, infoH, s_infoScratch);

    ImGui::Spacing();
    const float splitGrabH = 7.0f;
    ImGui::InvisibleButton("##mcp_panel_split", ImVec2(ImGui::GetContentRegionAvail().x, splitGrabH));
    if (ImGui::IsItemHovered() || ImGui::IsItemActive()) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNS);
    }
    // The divider moves with the mouse, or one step per ui.splitter.grow / ui.splitter.shrink while this
    // window has the keyboard.
    float splitDelta = 0.0f;
    // keyboard-equivalent: ui.splitter.grow, ui.splitter.shrink
    if (ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Left)) {
        splitDelta = ImGui::GetIO().MouseDelta.y;
    }
    if (smatchet::ui::TakeGestureKeyForCurrentWindow(smatchet::ui::GestureKey::SplitterGrow)) {
        splitDelta += line * 2.0f;
    }
    if (smatchet::ui::TakeGestureKeyForCurrentWindow(smatchet::ui::GestureKey::SplitterShrink)) {
        splitDelta -= line * 2.0f;
    }
    if (splitDelta != 0.0f) {
        float next = d.cfg.McpServerInfoPanelHeightPx;
        if (next < 80.0f) {
            next = infoH;
        }
        next += splitDelta;
        next = (std::max)(120.0f, (std::min)(900.0f, next));
        if (std::fabs(next - d.cfg.McpServerInfoPanelHeightPx) > 0.5f) {
            d.cfg.McpServerInfoPanelHeightPx = next;
            SaveMcpWindowLayoutDebounced(d);
        }
    }

    ImGui::TextDisabled("Edit MCP fields in Preferences → Connections → MCP server.");
}

void SmatchetDrawMcpServerWindow(const AppController& app, UiDrawSession& d) {
    if (!d.showMcpServerWindow) {
        return;
    }

    SmatchetToolWindowLayout::Prepare(d, kMcpWindow);

    if (d.requestMcpServerFocus) {
        ImGui::SetNextWindowFocus();
    }
    if (!SmatchetWindowExpand::BeginWindowWithToggle(d, "MCP Server", &d.showMcpServerWindow,
                                                     d.requestMcpServerFocus)) {
        return;
    }
    SmatchetToolWindowLayout::Repair(d, kMcpWindow);

    SmatchetDrawMcpServerPanel(app, d.cfg, d);

    SaveMcpWindowLayoutDebounced(d);

    ImGui::End();
}

#endif // SMATCHET_WITH_MCP
