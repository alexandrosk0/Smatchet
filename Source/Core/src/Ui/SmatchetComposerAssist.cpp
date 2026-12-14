// The composer helper — see Ui/SmatchetComposerAssist.h. Bar (Template picker, Preview toggle, hint) and the cached
// Markdown preview. Dual-target: ImGui only, no GLFW / Win32.

#include "Ui/SmatchetComposerAssist.h"

#include "ConfigManager.h"
#include "FilterDropdown.h"
#include "SmatchetLocalization.h"
#include "SmatchetToast.h"
#include "Ui/DescriptionTemplatePure.h"
#include "Ui/SmatchetSubmitKeys.h"

#include "imgui_internal.h" // ClearActiveID, InputTextDeactivatedState

#include <cstring>

namespace smatchet {
namespace ui {
namespace composer {

namespace {

namespace dt = smatchet::ui::description_template;

void TogglePreview(ComposerAssistState& state) {
    state.previewOn = !state.previewOn;
    if (state.previewOn) {
        state.focusPreviewPending = true;
        state.planValid = false;
        if (state.inputId != 0 && ImGui::GetActiveID() == state.inputId) {
            ImGui::ClearActiveID();
        }
    } else {
        state.focusInputPending = true;
        state.previewFocused = false;
    }
}

// Write `text` into the host's fixed buffer (the caller checked it fits) and make sure ImGui does not write the old
// text back: a box deactivated this frame keeps a copy it would restore.
void WriteBuffer(const ComposerAssistState& state, char* buf, std::size_t bufSize, const std::string& text) {
    const std::size_t n = (text.size() < bufSize) ? text.size() : bufSize - 1;
    std::memcpy(buf, text.data(), n);
    buf[n] = '\0';
    ImGuiContext& g = *ImGui::GetCurrentContext();
    if (state.inputId != 0) {
        if (g.ActiveId == state.inputId) {
            ImGui::ClearActiveID();
        }
        if (g.InputTextDeactivatedState.ID == state.inputId) {
            g.InputTextDeactivatedState.ClearFreeMemory();
        }
    }
}

// Apply one template by the replace-or-append rule. True when the buffer changed.
bool ApplyPicked(ComposerAssistState& state, const CommentTemplate& t, char* buf, std::size_t bufSize) {
    std::string next;
    const dt::ApplyOutcome outcome = dt::ApplyTemplate(buf, state.lastAppliedTemplate, t.Text, bufSize, next);
    if (outcome == dt::ApplyOutcome::TooLong) {
        SmatchetToastManager::Instance().Push(
            SmatchetLocalization::T("composer.template_not_applied", "Template not applied"),
            SmatchetLocalization::T("composer.template_too_long",
                                    "The template does not fit: the description is too long. Nothing was changed."),
            ToastType::Warning);
        return false;
    }
    WriteBuffer(state, buf, bufSize, next);
    state.lastAppliedTemplate = t.Text;
    state.planValid = false;
    return true;
}

// The Template picker: a filterable, arrow-navigable combo over the templates this project is offered.
bool DrawTemplatePicker(ComposerAssistState& state, const std::vector<CommentTemplate>& templates, char* buf,
                        std::size_t bufSize, const std::string& projectKey) {
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 10.0f);
    // The bar's controls are not Tab stops: Tab keeps moving field to field in the host form (the New Issue row's
    // Summary -> Description -> next field). The flag covers only this item, not the open dropdown's filter.
    ImGui::PushItemFlag(ImGuiItemFlags_NoTabStop, true);
    const bool open = ImGui::BeginCombo("##composer_template", SmatchetLocalization::T("composer.template", "Template"),
                                        ImGuiComboFlags_HeightLargest);
    ImGui::PopItemFlag();
    if (!open) {
        return false;
    }
    const std::vector<std::size_t> offered = dt::TemplatesForProject(templates, projectKey);
    std::vector<smatchet::dropdown::Item> items;
    items.reserve(offered.size());
    for (std::size_t idx : offered) {
        const CommentTemplate& t = templates[idx];
        smatchet::dropdown::Item item;
        item.Id = t.Id.c_str();
        item.Label = t.Title.c_str();
        item.Secondary = t.ProjectKey.empty() ? nullptr : t.ProjectKey.c_str();
        item.Tooltip = t.Text.c_str();
        items.push_back(item);
    }
    smatchet::dropdown::Options opts;
    opts.Hint = SmatchetLocalization::T("composer.template_filter", "Filter templates");
    opts.EmptyText = SmatchetLocalization::T("composer.no_templates", "No templates");
    opts.EmptyHint =
        SmatchetLocalization::T("composer.no_templates_hint", "Add description templates in Preferences > Editing.");
    const smatchet::dropdown::Event ev = smatchet::dropdown::DrawBody(items, opts);
    bool changed = false;
    if (ev.Kind == smatchet::dropdown::EventKind::Picked && ev.ItemIndex >= 0 &&
        static_cast<std::size_t>(ev.ItemIndex) < offered.size()) {
        changed = ApplyPicked(state, templates[offered[static_cast<std::size_t>(ev.ItemIndex)]], buf, bufSize);
    }
    ImGui::EndCombo();
    return changed;
}

} // namespace

void BeginFrame(ComposerAssistState& state) {
    // Focus seen on a frame the preview was not drawn (its cell clipped, the host closed) no longer holds.
    if (state.previewDrawnFrame < ImGui::GetFrameCount() - 1) {
        state.previewFocused = false;
    }
    const bool inputHasCaret = state.inputId != 0 && ImGui::GetActiveID() == state.inputId;
    const bool previewHasFocus = state.previewOn && state.previewFocused;
    if ((inputHasCaret || previewHasFocus) && ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_P)) {
        TogglePreview(state);
    }
}

bool DrawBar(ComposerAssistState& state, const ComposerOptions& opts, const std::vector<CommentTemplate>& templates,
             char* buf, std::size_t bufSize, const std::string& projectKey) {
    if (buf == nullptr || bufSize == 0) {
        return false;
    }
    // No ID scope of its own: each host draws one composer inside its own window or table cell, which scopes these ids.
    bool changed = false;
    if (opts.templates) {
        changed = DrawTemplatePicker(state, templates, buf, bufSize, projectKey);
        ImGui::SameLine();
    }
    if (opts.preview) {
        const char* label = state.previewOn ? SmatchetLocalization::T("composer.edit", "Edit")
                                            : SmatchetLocalization::T("composer.preview", "Preview");
        ImGui::PushItemFlag(ImGuiItemFlags_NoTabStop, true); // not a Tab stop, like the Template picker
        const bool clicked = KeyHintButton(label, "Ctrl+P");
        ImGui::PopItemFlag();
        if (clicked) {
            TogglePreview(state);
        }
        ImGui::SameLine();
    }
    ImGui::AlignTextToFramePadding();
    ImGui::TextDisabled("%s", SmatchetLocalization::T("composer.markdown_hint",
                                                      "Markdown: **bold**, *em*, # heading, - list, ```code```"));
    return changed;
}

bool PreviewActive(const ComposerAssistState& state) { return state.previewOn; }

void DrawPreview(ComposerAssistState& state, const char* buf, const ImVec2& size) {
    const char* text = buf != nullptr ? buf : "";
    const std::size_t len = std::strlen(text);
    // The plan is parsed only when the text changes (a template applied while the preview shows); frames in between
    // draw the cached plan.
    const std::uint64_t hash = MarkdownPreviewRender::HashContent(text, len);
    if (!state.plan) {
        state.plan = MarkdownPreviewRender::MakePlan();
    }
    if (!state.planValid || hash != state.planHash) {
        MarkdownPreviewRender::BuildPlan(std::string(text, len), *state.plan);
        state.planHash = hash;
        state.planValid = true;
    }
    ImGui::PushID(&state);
    ImGui::BeginChild("##composer_preview", size, ImGuiChildFlags_Borders | ImGuiChildFlags_NavFlattened);
    if (state.focusPreviewPending) {
        ImGui::SetWindowFocus();
        state.focusPreviewPending = false;
    }
    if (len == 0) {
        ImGui::TextDisabled("%s", SmatchetLocalization::T("composer.preview_empty", "Nothing to preview yet."));
    } else {
        MarkdownPreviewRender::Options ro;
        ro.mode = MarkdownPreviewRender::Mode::Full;
        ro.clickableLinks = false; // a draft's own links are shown, not followed, while it is being written
        MarkdownPreviewRender::RenderPlan(*state.plan, ro);
    }
    // The preview child itself (and windows nested in it), never the host window or its popups.
    state.previewFocused = ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows | ImGuiFocusedFlags_NoPopupHierarchy);
    state.previewDrawnFrame = ImGui::GetFrameCount();
    ImGui::EndChild();
    ImGui::PopID();
}

bool ConsumeFocusInput(ComposerAssistState& state) {
    const bool pending = state.focusInputPending;
    state.focusInputPending = false;
    return pending;
}

void NoteInput(ComposerAssistState& state) {
    state.inputId = ImGui::GetItemID();
    state.inputActive = ImGui::IsItemActive();
}

void Reset(ComposerAssistState& state) {
    state.lastAppliedTemplate.clear();
    state.previewOn = false;
    state.previewFocused = false;
    state.focusPreviewPending = false;
    state.focusInputPending = false;
    state.planValid = false;
}

} // namespace composer
} // namespace ui
} // namespace smatchet
