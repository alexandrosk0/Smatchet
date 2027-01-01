#include "Ui/SmatchetActivityLogViewerUi.h"

#include "MarkdownPreviewRender.h"
#include "SmatchetLocalization.h"
#include "Tracker/CommentBlobFormatPure.h"
#include "Ui/SmatchetHeightCulledList.h"

#include "imgui.h"
#include "SmatchetLocalizedImGui.h"
// Routes all ImGui::* calls in this TU through the localization/wrapper namespace.
#define ImGui SmatchetLocalizedImGui

#include <cstring>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace {

/// The History field in the generic field-viewer shell: the whole plain `[Author] date` activity blob
/// as Markdown (the grid tooltip shows the same blob, capped at half the screen).
class ActivityLogViewerContent final : public IFieldViewerContent {
  public:
    ActivityLogViewerContent(std::string blob, bool loaded) : m_Loaded(loaded), m_Blob(std::move(blob)) {}

    std::string Title() const override { return SmatchetLocalization::T("history.title", "History"); }

    void DrawBody(AppController& /*app*/, bool /*readOnlyMode*/) override {
        if (!m_Loaded) {
            // Pillar 6: "none" only describes a live answer.
            ImGui::PushTextWrapPos(0.0f);
            ImGui::TextDisabled("%s", SmatchetLocalization::T("history.not_loaded",
                                                              "The history of this issue is not loaded, so it is "
                                                              "not known whether anything changed."));
            ImGui::PopTextWrapPos();
            return;
        }
        if (m_Blob.empty()) {
            ImGui::TextDisabled("%s", SmatchetLocalization::T("history.none", "No history recorded."));
            return;
        }
        ImGui::BeginChild("##ActivityLogScroll", ImVec2(-FLT_MIN, 0.0f), true);
        const float width = ImGui::GetContentRegionAvail().x;
        EnsureEntryPlans(ImGui::GetFontSize(), width);
        MarkdownPreviewRender::Options opts;
        opts.mode = MarkdownPreviewRender::Mode::Full;
        // The blob carries other people's text: links are shown, not followed.
        opts.clickableLinks = false;
        // Off-screen entries draw as spacers instead of re-emitting every word each frame (Pillar 1: the
        // blob is up to ~16 KB) — same culling as the comments thread.
        smatchet::ui::DrawHeightCulledItems(m_EntryHeights, width, [&](size_t i) {
            MarkdownPreviewRender::RenderPlan(*m_EntryPlans[i], opts);
            if (i + 1 < m_EntryPlans.size()) {
                ImGui::Separator();
            }
        });
        ImGui::EndChild();
    }

  private:
    /// One plan per activity entry, split on the converter's entry separator so off-screen entries can
    /// be culled. Heights are measured again when the font, its size or the width changes.
    void EnsureEntryPlans(float fontSize, float width) {
        if (m_EntryPlans.empty() || m_PlansFontSize != fontSize) {
            m_EntryPlans.clear();
            const std::string markdown = smatchet::tracker::PlainActivityBlobToMarkdown(m_Blob);
            const char* sep = smatchet::tracker::kActivityEntrySeparator;
            const size_t sepLen = std::strlen(sep);
            size_t start = 0;
            while (start <= markdown.size()) {
                size_t end = markdown.find(sep, start);
                if (end == std::string::npos) {
                    end = markdown.size();
                }
                MarkdownPreviewRender::PreviewPlanPtr plan = MarkdownPreviewRender::MakePlan();
                MarkdownPreviewRender::BuildPlan(markdown.substr(start, end - start), *plan);
                m_EntryPlans.push_back(std::move(plan));
                if (end == markdown.size()) {
                    break;
                }
                start = end + sepLen;
            }
            m_PlansFontSize = fontSize;
            m_HeightsWidth = -1.0f;
        }
        const ImGuiID fontId = ImGui::GetFont()->FontId; // another font of the same size wraps the text differently
        if (m_HeightsWidth != width || m_HeightsFontId != fontId || m_EntryHeights.size() != m_EntryPlans.size()) {
            m_HeightsFontId = fontId;
            m_EntryHeights.assign(m_EntryPlans.size(), 0.0f);
            m_HeightsWidth = width;
        }
    }

    bool m_Loaded;      ///< false: the ticket was cached without its history
    std::string m_Blob; ///< copied at open: the ticket snapshot may be rebuilt while the window is open
    std::vector<MarkdownPreviewRender::PreviewPlanPtr> m_EntryPlans;
    /// Last drawn height of each entry (incl. separator + trailing spacing), <= 0 until measured.
    std::vector<float> m_EntryHeights;
    float m_PlansFontSize = 0.0f;
    float m_HeightsWidth = 0.0f;
    ImGuiID m_HeightsFontId = 0;
};

} // namespace

std::unique_ptr<IFieldViewerContent> MakeActivityLogViewerContent(std::string blob, bool loaded) {
    return std::make_unique<ActivityLogViewerContent>(std::move(blob), loaded);
}
