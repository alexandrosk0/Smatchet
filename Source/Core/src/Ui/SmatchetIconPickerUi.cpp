// Searchable Font-Awesome icon picker modal for the customizable toolbar. The catalog
// data + name->glyph lookup live in the ImGui-free SmatchetIconCatalog.cpp; this TU only
// renders the grid (virtualized with ImGuiListClipper) over that shared catalog.

#include "SmatchetIconPickerUi.h"

#include <algorithm>
#include <cstring>
#include <string>
#include <vector>

#include "SmatchetImGuiFonts.h"
#include "TextMatchPure.h"
#include "Ui/SmatchetDialogScope.h"
#include "Ui/SmatchetInput.h"
#include "imgui.h"
#include "imgui_internal.h" // ImGuiInputTextState, ActiveIdUsingNavDirMask, ScrollToItem

#include "SmatchetLocalizedImGui.h"
// The alias routes the modal title, search hint, and Cancel button through the localization
// wrapper. Glyph buttons and icon-name tooltips are data and pass through untranslated.
#define ImGui SmatchetLocalizedImGui

namespace {
constexpr unsigned int ArrowBit(SmatchetIconGridStep step) { return 1u << static_cast<unsigned int>(step); }

// The arrows pressed this frame, as ArrowBit()s. Call before the search box draws. Left / Right count only with
// `sideways` and no modifier held (Shift and Ctrl arrows edit the query).
unsigned int ReadGridArrows(bool sideways) {
    unsigned int pressed = 0u;
    if (sideways && ::ImGui::GetIO().KeyMods == ImGuiMod_None) {
        pressed |= ::ImGui::IsKeyPressed(ImGuiKey_LeftArrow, true) ? ArrowBit(SmatchetIconGridStep::Left) : 0u;
        pressed |= ::ImGui::IsKeyPressed(ImGuiKey_RightArrow, true) ? ArrowBit(SmatchetIconGridStep::Right) : 0u;
    }
    pressed |= ::ImGui::IsKeyPressed(ImGuiKey_UpArrow, true) ? ArrowBit(SmatchetIconGridStep::Up) : 0u;
    pressed |= ::ImGui::IsKeyPressed(ImGuiKey_DownArrow, true) ? ArrowBit(SmatchetIconGridStep::Down) : 0u;
    return pressed;
}

// The active text field's caret and selection, held across one draw. The field claims Left / Right again every
// time it draws, so a key lock cannot keep it off an arrow the grid took: its caret is put back instead.
class CaretHold {
  public:
    CaretHold(ImGuiID field, bool hold) : field_(field) {
        const ImGuiInputTextState* state = hold ? ::ImGui::GetInputTextState(field) : nullptr;
        if (state == nullptr) {
            return;
        }
        held_ = true;
        cursor_ = state->GetCursorPos();
        other_ = cursor_;
        if (state->HasSelection()) {
            other_ = cursor_ == state->GetSelectionStart() ? state->GetSelectionEnd() : state->GetSelectionStart();
        }
    }
    // Call after the field has drawn.
    void Restore() const {
        ImGuiInputTextState* state = held_ ? ::ImGui::GetInputTextState(field_) : nullptr;
        if (state != nullptr) {
            state->SetSelection(other_, cursor_);
        }
    }

  private:
    ImGuiID field_;
    bool held_ = false;
    int cursor_ = 0;
    int other_ = 0;
};

// Keys (smatchet::ui dialog contract): the search box takes the caret on open, the arrows highlight a cell,
// Enter picks the highlighted icon or the only match, Esc cancels. The search text is a filter, not work, so Esc closes
// in one press.
smatchet::ui::DialogScopeState s_iconPickerDialog;
} // namespace

void SmatchetIconPickerUi::Open() { requestOpen_ = true; }

// Every icon for an empty query, in catalog order. Otherwise the shared matcher over the slugs, best first and
// ties in catalog order: the words "arrow up" find both arrow-up and up-arrow slugs, and the letters mgnf find
// magnifying-glass. When any slug holds every word as written, letters-in-order matches are left out.
void SmatchetIconPickerUi::refreshMatches(const std::vector<SmatchetToolbarIconEntry>& catalog) {
    if (matchesValid_ && matchesQuery_ == search_ && matchesCatalogSize_ == catalog.size()) {
        return;
    }
    matchesValid_ = true;
    matchesQuery_ = search_;
    matchesCatalogSize_ = catalog.size();
    selected_ = -1;
    matches_.clear();
    matches_.reserve(catalog.size());
    const smatchet::textmatch::Query query = smatchet::textmatch::MakeQuery(search_);
    if (query.Empty()) {
        for (std::size_t i = 0; i < catalog.size(); ++i) {
            matches_.push_back(static_cast<int>(i));
        }
        return;
    }
    struct Scored {
        long long Rank;
        int Index;
    };
    std::vector<Scored> scored;
    smatchet::textmatch::Scratch scratch;
    bool anyExact = false;
    for (std::size_t i = 0; i < catalog.size(); ++i) {
        const char* name = catalog[i].Name != nullptr ? catalog[i].Name : "";
        const smatchet::textmatch::Result r =
            smatchet::textmatch::Match(query, name, std::strlen(name), smatchet::textmatch::Mode::Fuzzy, scratch);
        if (r.Matched()) {
            anyExact = anyExact || r.Substring;
            scored.push_back(Scored{smatchet::textmatch::RankKey(r), static_cast<int>(i)});
        }
    }
    std::sort(scored.begin(), scored.end(),
              [](const Scored& a, const Scored& b) { return a.Rank != b.Rank ? a.Rank > b.Rank : a.Index < b.Index; });
    for (const Scored& row : scored) {
        if (!anyExact || smatchet::textmatch::IsExactRank(row.Rank)) {
            matches_.push_back(row.Index);
        }
    }
}

bool SmatchetIconPickerUi::moveSelection(int perRow, unsigned int pressed) {
    const int count = static_cast<int>(matches_.size());
    bool moved = false;
    for (const SmatchetIconGridStep step : {SmatchetIconGridStep::Left, SmatchetIconGridStep::Right,
                                            SmatchetIconGridStep::Up, SmatchetIconGridStep::Down}) {
        if ((pressed & (1u << static_cast<unsigned int>(step))) != 0u) {
            selected_ = SmatchetStepIconGrid(selected_, count, perRow, step);
            moved = true;
        }
    }
    return moved;
}

bool SmatchetIconPickerUi::Draw(std::string& outName, std::string& outGlyph) {
    if (requestOpen_) {
        requestOpen_ = false;
        search_.clear();
        selected_ = -1;
        // "###" (not "##") so the popup ID survives title translation — OpenPopup is not
        // wrapped, so the raw and translated titles must hash to the same ID.
        ImGui::OpenPopup("Pick Icon###SmatchetIconPicker");
    }

    bool picked = false;
    ImGui::SetNextWindowSize(ImVec2(360.0f, 320.0f), ImGuiCond_Appearing);
    if (smatchet::ui::BeginDialog(s_iconPickerDialog, "Pick Icon###SmatchetIconPicker", nullptr,
                                  ImGuiWindowFlags_NoSavedSettings)) {
        const smatchet::ui::DialogKeys keys = smatchet::ui::DialogReadKeys(s_iconPickerDialog, true);
        ImGui::SetNextItemWidth(-1.0f);
        smatchet::ui::DialogFocusHere(s_iconPickerDialog);
        // The query is a std::string (a long paste is kept whole) and a click selects it so a new one
        // replaces it. The dialog scope above owns the opening caret and Esc; this field only reports Enter.
        SmatchetInput::TextOptions searchOpts;
        searchOpts.hint = "Search icons...";
        searchOpts.selectAllOnFocus = true;
        // While the search box has the caret the arrows drive the grid highlight; Left / Right only once a cell
        // is highlighted or with nothing typed, otherwise they edit the query. With the grid's own buttons
        // focused, ImGui's navigation moves between them.
        const ImGuiID searchId = ::ImGui::GetID("##iconsearch");
        const bool typing = ::ImGui::GetActiveID() == searchId;
        const unsigned int arrows = typing ? ReadGridArrows(selected_ >= 0 || search_.empty()) : 0u;
        const CaretHold caret(
            searchId, (arrows & (ArrowBit(SmatchetIconGridStep::Left) | ArrowBit(SmatchetIconGridStep::Right))) != 0u);
        const bool searchEnter = SmatchetInput::Text("##iconsearch", search_, searchOpts).enterCommitted;
        caret.Restore();
        if (::ImGui::IsItemActive()) {
            // Up / Down stay with the field and the grid highlight instead of moving focus into the grid.
            ::ImGui::GetCurrentContext()->ActiveIdUsingNavDirMask |= (1 << ImGuiDir_Up) | (1 << ImGuiDir_Down);
        }

        const bool fa = SmatchetAreFaIconsLoaded();
        ImGui::BeginChild("##icongrid", ImVec2(0.0f, -ImGui::GetFrameHeightWithSpacing()), true);

        // The matching icons (refreshed only when the query changes), drawn with ImGuiListClipper so
        // only on-screen rows cost time. About 1400 glyphs total — UX Pillar 1, 6.94 ms budget.
        const std::vector<SmatchetToolbarIconEntry>& catalog = SmatchetToolbarIconCatalog();
        refreshMatches(catalog);
        const std::vector<int>& matches = matches_;

        const ImGuiStyle& style = ImGui::GetStyle();
        const float cell = ImGui::GetFrameHeight() + 10.0f;
        const float avail = ImGui::GetContentRegionAvail().x;
        const int perRow =
            (std::max)(1, static_cast<int>((avail + style.ItemSpacing.x) / (cell + style.ItemSpacing.x)));
        const int rowCount = (static_cast<int>(matches.size()) + perRow - 1) / perRow;

        const bool moved = moveSelection(perRow, arrows);

        ImGuiListClipper clipper;
        clipper.Begin(rowCount, cell + style.ItemSpacing.y);
        if (moved && selected_ >= 0) {
            clipper.IncludeItemByIndex(selected_ / perRow);
        }
        while (clipper.Step()) {
            for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row) {
                for (int colN = 0; colN < perRow; ++colN) {
                    const int mi = row * perRow + colN;
                    if (mi >= static_cast<int>(matches.size())) {
                        break;
                    }
                    if (colN != 0) {
                        ImGui::SameLine();
                    }
                    const SmatchetToolbarIconEntry& e = catalog[matches[mi]];
                    ImGui::PushID(e.Name);
                    const char* label = (fa && e.Glyph[0] != '\0') ? e.Glyph : "?";
                    // Raw (::): glyph label is data; skips the wrapper's per-cell string pass
                    // (~80 visible cells per frame under the clipper).
                    if (::ImGui::Button(label, ImVec2(cell, cell))) {
                        outName = e.Name;
                        outGlyph = e.Glyph;
                        picked = true;
                        ImGui::CloseCurrentPopup();
                    }
                    if (mi == selected_) {
                        ::ImGui::GetWindowDrawList()->AddRect(::ImGui::GetItemRectMin(), ::ImGui::GetItemRectMax(),
                                                              ::ImGui::GetColorU32(ImGuiCol_NavCursor),
                                                              style.FrameRounding, 0, 2.0f);
                        if (moved) {
                            ::ImGui::ScrollToItem(ImGuiScrollFlags_KeepVisibleEdgeY);
                        }
                    }
                    if (ImGui::IsItemHovered() || (mi == selected_ && typing)) {
                        ::ImGui::SetTooltip("%s", e.Name);
                    }
                    ImGui::PopID();
                }
            }
        }
        clipper.End();
        ImGui::EndChild();

        if (!picked && searchEnter && (selected_ >= 0 || matches.size() == 1)) {
            const SmatchetToolbarIconEntry& e = catalog[matches[selected_ >= 0 ? selected_ : 0]];
            outName = e.Name;
            outGlyph = e.Glyph;
            picked = true;
            ImGui::CloseCurrentPopup();
        }
        if (ImGui::Button("Cancel", ImVec2(120.0f, 0.0f)) ||
            (!picked && keys.Esc == smatchet::dialogkeys::EscapeAction::Cancel)) {
            ImGui::CloseCurrentPopup();
        }
        smatchet::ui::EndDialog(s_iconPickerDialog);
    }
    return picked;
}
