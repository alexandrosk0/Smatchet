#ifndef LUA_CONSOLE_H
#define LUA_CONSOLE_H

#include "LuaConsoleLines.h"
#include "SmatchetLocalization.h"
#include "imgui.h"

#include <algorithm>
#include <cfloat>

#include <mutex>
#include <string>
#include <utility>

/// Output and errors of Lua scripts, as the Scripting window shows them. The Add functions may be called from any
/// thread; drawing is for the UI thread.
class LuaConsole {
  public:
    void ClearLog() {
        std::lock_guard<std::mutex> lock(mutex_);
        log_.Clear();
    }
    void ClearErrors() {
        std::lock_guard<std::mutex> lock(mutex_);
        errors_.Clear();
    }

    void AddLog(std::string log) {
        std::lock_guard<std::mutex> lock(mutex_);
        log_.Add(std::move(log));
    }

    /// Add a Lua error to the persistent error list (survives ClearLog). The scrolling log entry is handled separately
    /// by the caller: either via LuaLogInfoBind (automation runner) or an explicit AddLog call (console snippet). This
    /// avoids double-logging when both the info-sink and the error-sink path are active.
    void AddError(std::string msg) {
        std::lock_guard<std::mutex> lock(mutex_);
        errors_.Add(std::move(msg));
    }

    /// Everything shown, errors first, for the clipboard.
    std::string AllText() const {
        std::lock_guard<std::mutex> lock(mutex_);
        std::string text;
        for (const LuaConsoleLine& line : errors_.Lines()) {
            text += line.Shown() + "\n";
        }
        if (!text.empty()) {
            text += "----\n";
        }
        for (const LuaConsoleLine& line : log_.Lines()) {
            text += line.Shown() + "\n";
        }
        std::replace(text.begin(), text.end(), '\0', ' '); // the clipboard takes a C string
        return text;
    }

    /// One toolbar row, the error list while there are errors, and the log in the height that is left.
    void DrawPanelContents() {
        if (ImGui::Button(SmatchetLocalization::Label("lua.clear", "Clear", "LuaConsoleClear"))) {
            ClearLog();
        }
        ImGui::SameLine();
        if (ImGui::Button(SmatchetLocalization::Label("lua.copy_clipboard", "Copy to Clipboard", "LuaConsoleCopy"))) {
            ImGui::SetClipboardText(AllText().c_str());
        }
        ImGui::SameLine();
        ImGui::Checkbox(SmatchetLocalization::Label("lua.auto_scroll", "Auto-scroll", "LuaConsoleAutoScroll"),
                        &autoScroll_);

        std::lock_guard<std::mutex> lock(mutex_);
        ForgetSizesOfAnotherFont_();
        if (!errors_.Empty()) {
            DrawErrors_();
            ImGui::Separator();
        }
        if (ImGui::BeginChild("ScrollingRegion", ImVec2(0, ImGui::GetContentRegionAvail().y), ImGuiChildFlags_None,
                              ImGuiWindowFlags_HorizontalScrollbar)) {
            for (LuaConsoleLine& line : log_.Lines()) {
                ImVec4 color = ImVec4(1.0f, 1.0f, 1.0f, 1.0f);
                if (line.Text.find("[ERROR]") != std::string::npos) {
                    color = ImVec4(1.0f, 0.4f, 0.4f, 1.0f);
                } else if (line.Text.find("[LUA]") != std::string::npos) {
                    color = ImVec4(0.4f, 0.8f, 1.0f, 1.0f);
                }
                DrawLine_(line, color);
            }
            if (autoScroll_ && ImGui::GetScrollY() >= ImGui::GetScrollMaxY()) {
                ImGui::SetScrollHereY(1.0f);
            }
        }
        ImGui::EndChild();
    }

  private:
    void DrawErrors_() {
        ImGui::PushStyleColor(ImGuiCol_Header, ImVec4(0.55f, 0.1f, 0.1f, 0.7f));
        ImGui::PushStyleColor(ImGuiCol_HeaderHovered, ImVec4(0.65f, 0.15f, 0.15f, 0.85f));
        const bool open =
            ImGui::CollapsingHeader(SmatchetLocalization::Label("lua.errors_header", "Lua Errors", "LuaConsoleErrors"),
                                    ImGuiTreeNodeFlags_DefaultOpen);
        ImGui::PopStyleColor(2);
        if (!open) {
            return;
        }
        if (ImGui::SmallButton(
                SmatchetLocalization::Label("lua.clear_errors", "Clear Errors", "LuaConsoleClearErrors"))) {
            errors_.Clear();
            return;
        }
        // At most half of the panel, so that the errors never push the log out of sight.
        const float maxHeight = ImGui::GetContentRegionAvail().y * 0.5f;
        ImGui::SetNextWindowSizeConstraints(ImVec2(0.0f, 0.0f),
                                            ImVec2(FLT_MAX, maxHeight > ImGui::GetTextLineHeightWithSpacing()
                                                                ? maxHeight
                                                                : ImGui::GetTextLineHeightWithSpacing()));
        if (ImGui::BeginChild("ErrorRegion", ImVec2(0.0f, 0.0f), ImGuiChildFlags_AutoResizeY,
                              ImGuiWindowFlags_HorizontalScrollbar)) {
            bool first = true;
            for (LuaConsoleLine& line : errors_.Lines()) {
                if (!first) {
                    ImGui::Separator();
                }
                first = false;
                DrawLine_(line, ImVec4(1.0f, 0.4f, 0.4f, 1.0f));
            }
        }
        ImGui::EndChild();
    }

    /// Only a line in view is formatted and laid out; the others just take up their room.
    static void DrawLine_(LuaConsoleLine& line, const ImVec4& color) {
        if (line.Height > 0.0f && !ImGui::IsRectVisible(ImVec2(line.Width, line.Height))) {
            ImGui::Dummy(ImVec2(line.Width, line.Height));
            return;
        }
        const std::string repeated = line.Repeats > 1 ? line.Shown() : std::string();
        const std::string& shown = line.Repeats > 1 ? repeated : line.Text;
        if (line.Height <= 0.0f) {
            const ImVec2 size = ImGui::CalcTextSize(shown.c_str(), shown.c_str() + shown.size());
            line.Width = size.x;
            line.Height = size.y;
        }
        ImGui::PushStyleColor(ImGuiCol_Text, color);
        ImGui::TextUnformatted(shown.c_str(), shown.c_str() + shown.size());
        ImGui::PopStyleColor();
    }

    void ForgetSizesOfAnotherFont_() {
        const float fontSize = ImGui::GetFontSize();
        if (fontSize == measuredFontSize_) {
            return;
        }
        measuredFontSize_ = fontSize;
        for (LuaConsoleLines* lines : {&log_, &errors_}) {
            for (LuaConsoleLine& line : lines->Lines()) {
                line.Height = 0.0f;
            }
        }
    }

    mutable std::mutex mutex_;                        ///< guards the two lists
    LuaConsoleLines log_{2000, 8u * 1024u * 1024u};   ///< emptied by ClearLog
    LuaConsoleLines errors_{300, 2u * 1024u * 1024u}; ///< kept until ClearErrors
    float measuredFontSize_ = 0.0f;
    bool autoScroll_ = true;
};

#endif
