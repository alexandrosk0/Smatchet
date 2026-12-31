// Ctrl+Shift+P command palette modal.
// See docs/plans/shipped/command-system-plan.md §"Command Palette — Ctrl+Shift+P modal".

#include "Commands/CommandPaletteUi.h"

#include "AppController.h"
#include <nlohmann/json.hpp> // fan-in Phase 2: AppController.h closed the transitive json door (json_fwd); this TU uses nlohmann::json directly.
#include "Commands/CommandRegistry.h"
#include "Config/KeybindingsConfig.h"
#include "DictationInsertionRouter.h"
#include "Logger.h"
#include "SmatchetLocalization.h"
#include "SmatchetLocalizedImGui.h" // HookDictationOnLastItem
#include "SmatchetTheme.h"
#include "TextMatchPure.h"
#include "Ui/SmatchetDialogScope.h"
#include "Ui/SmatchetInput.h"
#include "Ui/SmatchetMatchHighlight.h"
#include "Ui/SmatchetToast.h"
#include "ViewPickerPure.h"

#include "imgui_internal.h" // SetKeyOwner: PageUp/PageDown stay with the list, not ImGui's page navigation

#include <algorithm>
#include <cstring>
#include <limits>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace smatchet {
namespace cmd {

namespace {

// Registering a history callback makes the filter input own Up/Down while it is active.
// Without it, keyboard navigation takes the first Down, moves focus from the input onto
// the list and deactivates the input, so whatever is typed next is dropped. With it the
// caret stays in the query while handleListNavigation moves the highlight.
int KeepArrowKeysInFilterInput(ImGuiInputTextCallbackData*) { return 0; }

// What a plain Enter or click on a destructive row says instead of doing nothing.
const char* DestructiveBlockedMessage() {
    return SmatchetLocalization::T("cmdpalette.destructive_blocked",
                                   "This command is destructive: press Shift+Enter, or Shift+click it, to run it.");
}

// Any popup of any window is up (the row context menu, an argument combo, the quick-bind modal).
bool AnyPopupOpen() { return ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel); }

constexpr const char* kEllipsis = "...";

// The end of the part of [text, textEnd) that fits `maxW` with an ellipsis after it; textEnd when all of it fits.
const char* FitWithEllipsis(const char* text, const char* textEnd, float maxW) {
    if (ImGui::CalcTextSize(text, textEnd).x <= maxW) {
        return textEnd;
    }
    const float room = maxW - ImGui::CalcTextSize(kEllipsis).x;
    const char* fitEnd = text;
    if (room > 0.0f) {
        ImGui::GetFont()->CalcTextSizeA(ImGui::GetFontSize(), room, 0.0f, text, textEnd, &fitEnd);
    }
    return fitEnd;
}

// One part of a row at `pos`, its matched letters marked, shortened with an ellipsis when it is wider than `maxW`.
void DrawFittedText(ImDrawList* dl, const ImVec2& pos, const std::string& text, float maxW,
                    const std::vector<textmatch::ByteRange>* ranges) {
    if (text.empty() || maxW <= 0.0f) {
        return;
    }
    const ImU32 col = ImGui::GetColorU32(ImGuiCol_Text);
    const char* begin = text.c_str();
    const char* end = begin + text.size();
    const char* fitEnd = FitWithEllipsis(begin, end, maxW);
    if (fitEnd != begin) {
        SmatchetMatchHighlight::DrawText(dl, pos, col, begin, fitEnd, ranges != nullptr ? ranges->data() : nullptr,
                                         ranges != nullptr ? ranges->size() : 0);
    }
    if (fitEnd != end) {
        dl->AddText(ImVec2(pos.x + ImGui::CalcTextSize(begin, fitEnd).x, pos.y), col, kEllipsis);
    }
}

} // namespace

// The palette's own window name: reopening it while it is open must not record it as its own opener.
constexpr const char* kPaletteWindowName = "##cmdpalette";

void CommandPaletteUi::Open() {
    const smatchet::ui::FocusOpener opener = smatchet::ui::CaptureFocusOpener(kPaletteWindowName);
    if (!open_ || opener.Window != 0) {
        openerWindow_ = opener.Window;
        openerTextField_ = opener.TextField;
    }
    open_ = true;
    openedFrame_ = ImGui::GetFrameCount();
    popupOpenLastFrame_ = false;
    focusFilterPending_ = true;
    selected_ = 0;
    scrollToSelected_ = true;
    dispatchError_.clear();
    argFormStep_ = -1;
    argFocusPending_ = false;
    clearScope();
    std::memset(filterBuf_, 0, sizeof(filterBuf_));
    // DR27: drop the list built for the previous session so the first Draw after
    // opening rebuilds from the now-empty filter buffer. Without this a reopened
    // palette could show — and dispatch — a stale filtered list (e.g. the
    // `view.toggle.` set from a prior ui.open_view) while its input box reads empty.
    filtered_.clear();
    recentCount_ = 0;
    listStale_ = true;
    // Register the filter buffer with the dictation router for as long as the palette is open.
    // Draw() draws the field with raw ImGui (the palette label is its own translation surface), so
    // no wrapper registers it; Draw() renews the entry with the field's item id, and its caret while it has one.
    g_dictationRouter.RegisterInputText(filterBuf_, sizeof(filterBuf_), nullptr);
}

void CommandPaletteUi::Close() { closePalette(true); }

void CommandPaletteUi::closePalette(bool returnFocus) {
    if (open_ && returnFocus) {
        smatchet::ui::FocusOpener opener;
        opener.Window = openerWindow_;
        opener.TextField = openerTextField_;
        smatchet::ui::ReturnFocusTo(opener, kPaletteWindowName);
    }
    openerWindow_ = 0;
    openerTextField_ = 0;
    open_ = false;
    dispatchError_.clear();
    argFormStep_ = -1;
    argFocusPending_ = false;
    argFormBufs_.clear();
    argFormSeeds_.clear();
    clearScope();
    g_dictationRouter.UnregisterInputText(filterBuf_);
}

void CommandPaletteUi::clearScope() {
    categoryPrefix_.clear();
    categoryLabel_.clear();
    viewSwitcher_ = false;
    switchViews_.clear();
    switchActiveId_.clear();
    filteredViewIds_.clear();
}

void CommandPaletteUi::OpenViewSwitcher(std::vector<ViewSwitchEntry> views, const std::string& activeId) {
    Open();
    viewSwitcher_ = true;
    switchViews_ = std::move(views);
    switchActiveId_ = activeId;
    // Open() already dropped the old list; the first Draw lists the views. Start on the first view that is not
    // the active one, so an Enter straight away switches somewhere (the list keeps the store's order).
    selected_ = 0;
    if (switchViews_.size() > 1U && switchViews_[0].Id == activeId) {
        selected_ = 1;
    }
}

void CommandPaletteUi::SetCategoryPrefix(const char* prefix, const char* label) {
    clearScope();
    categoryPrefix_ = prefix != nullptr ? prefix : "";
    categoryLabel_ = label != nullptr ? label : "";
    filtered_.clear(); // force a rebuild under the new scope on the next Draw
    recentCount_ = 0;
    listStale_ = true;
    selected_ = 0;
    scrollToSelected_ = true;
    dispatchError_.clear();
}

void CommandPaletteUi::SetFilterText(const char* query) {
    if (query == nullptr) {
        filterBuf_[0] = '\0';
    } else {
        std::strncpy(filterBuf_, query, sizeof(filterBuf_) - 1U);
        filterBuf_[sizeof(filterBuf_) - 1U] = '\0';
    }
    // The buffer changed behind the input widget, so Draw sees no edit: drop the list
    // built for the old query (Draw rebuilds it) along with what described it.
    filtered_.clear();
    filteredViewIds_.clear();
    recentCount_ = 0;
    listStale_ = true;
    selected_ = 0;
    scrollToSelected_ = true;
    dispatchError_.clear();
}

// The view switcher's rows: the shared views matcher (the sidebar search's) over the views' names, each row a
// view.activate titled by the view's Name. Nothing typed lists every view in the store's order.
void CommandPaletteUi::rebuildViewRows() {
    filtered_.clear();
    filteredRanges_.clear();
    filteredViewIds_.clear();
    recentCount_ = 0;
    const std::vector<views::ListedView> listed = views::ListViewsForSearch(
        switchViews_.size(), [this](std::size_t i) -> const std::string& { return switchViews_[i].Name; }, filterBuf_,
        switchScratch_);
    const bool typed = !textmatch::MakeQuery(filterBuf_).Empty();
    filtered_.reserve(listed.size());
    filteredRanges_.reserve(listed.size());
    filteredViewIds_.reserve(listed.size());
    for (const views::ListedView& row : listed) {
        const ViewSwitchEntry& v = switchViews_[row.Index];
        Command c;
        c.Name = "view.activate";
        c.Title = v.Name;
        if (v.Id == switchActiveId_) {
            c.Summary = SmatchetLocalization::T("cmdpalette.view_row_active", "active view");
        }
        filtered_.push_back(std::move(c));
        RowRanges ranges;
        ranges.Title = row.NameRanges;
        ranges.Exact = typed;
        filteredRanges_.push_back(std::move(ranges));
        filteredViewIds_.push_back(v.Id);
    }
}

void CommandPaletteUi::rebuildFiltered(AppController& app) {
    if (viewSwitcher_) {
        rebuildViewRows();
        if (filtered_.empty() || selected_ < 0) {
            selected_ = 0;
        } else if (selected_ >= static_cast<int>(filtered_.size())) {
            selected_ = static_cast<int>(filtered_.size()) - 1;
        }
        return;
    }
    // Words of the query, trimmed and case-folded: a query of only spaces is the empty query.
    const textmatch::Query query = textmatch::MakeQuery(filterBuf_);
    // Snapshot the command table once. All() takes a lock, deep-copies, and sorts
    // the whole registry, so the empty-query branch below must reuse this snapshot
    // rather than re-fetching it once per recent (was up to 9 All() calls per
    // rebuild — CPP_CODE_AUDIT.md #33 perf sub-item).
    std::vector<Command> all = app.Commands().All();
    std::vector<std::string> recents = app.Commands().Recents((std::numeric_limits<std::size_t>::max)());
    // Developer commands are left out unless the typed text starts their id. They leave the recents before the
    // list is cut to length, so they do not use up its places.
    all.erase(std::remove_if(all.begin(), all.end(),
                             [this, &recents](const Command& c) {
                                 if (!c.DeveloperOnly || PaletteQueryNamesCommandId(filterBuf_, c.Name)) {
                                     return false;
                                 }
                                 recents.erase(std::remove(recents.begin(), recents.end(), c.Name), recents.end());
                                 return true;
                             }),
              all.end());
    if (recents.size() > kRecentCount) {
        recents.resize(kRecentCount);
    }
    if (!categoryPrefix_.empty()) {
        all.erase(std::remove_if(all.begin(), all.end(),
                                 [this](const Command& c) {
                                     return c.Name.compare(0U, categoryPrefix_.size(), categoryPrefix_) != 0;
                                 }),
                  all.end());
    }
    filtered_.clear();
    filteredRanges_.clear();
    recentCount_ = 0;
    if (query.Empty()) {
        // Empty query: show recent commands first, then all sorted by name.
        for (const std::string& r : recents) {
            for (const Command& c : all) {
                if (c.Name == r) {
                    filtered_.push_back(c);
                    break;
                }
            }
        }
        recentCount_ = static_cast<int>(filtered_.size());
        for (const Command& c : all) {
            bool alreadyIn = false;
            for (const Command& f : filtered_) {
                if (f.Name == c.Name) {
                    alreadyIn = true;
                    break;
                }
            }
            if (!alreadyIn)
                filtered_.push_back(c);
        }
        filteredRanges_.resize(filtered_.size());
    } else {
        rankByQuery(query, all, recents);
    }
    // Clamp selection.
    if (selected_ < 0)
        selected_ = 0;
    if (filtered_.empty()) {
        selected_ = 0;
    } else if (selected_ >= static_cast<int>(filtered_.size())) {
        selected_ = static_cast<int>(filtered_.size()) - 1;
    }
}

// The shared matcher over each command's Title (weight 3), Name (2) and Summary (1), scored separately so
// common letters in a long Summary cannot outrank a title match. Every word must match one of them, in any
// order. When any command holds every word as written, letters-in-order matches are left out. A recently
// run command gets a small boost within its tier. Best first, ties by name.
void CommandPaletteUi::rankByQuery(const textmatch::Query& query, std::vector<Command>& all,
                                   const std::vector<std::string>& recents) {
    constexpr int kTitleWeight = 3;
    constexpr int kNameWeight = 2;
    constexpr int kSummaryWeight = 1;
    constexpr long long kRecentBoost = 48; // about three matched letters: breaks near-ties, never a tier
    struct Scored {
        long long key;
        std::size_t index;
        RowRanges ranges;
    };
    std::vector<Scored> scored;
    scored.reserve(all.size());
    textmatch::Scratch scratch;
    std::vector<textmatch::ByteRange> ranges[3];
    bool anyExact = false;
    for (std::size_t i = 0; i < all.size(); ++i) {
        const Command& c = all[i];
        const std::string primary = c.Title.empty() ? TitleCasedSlugFromCommandId(c.Name) : c.Title;
        textmatch::Field fields[3];
        fields[0].Text = primary.data();
        fields[0].Len = primary.size();
        fields[0].Weight = kTitleWeight;
        fields[1].Text = c.Name.data();
        fields[1].Len = c.Name.size();
        fields[1].Weight = kNameWeight;
        fields[2].Text = c.Summary.data();
        fields[2].Len = c.Summary.size();
        fields[2].Weight = kSummaryWeight;
        const textmatch::Result r = textmatch::MatchFields(query, fields, 3, textmatch::Mode::Fuzzy, scratch, ranges);
        if (!r.Matched()) {
            continue;
        }
        anyExact = anyExact || r.Substring;
        const bool recent = std::find(recents.begin(), recents.end(), c.Name) != recents.end();
        Scored row;
        row.key = textmatch::RankKey(r) + (recent ? kRecentBoost : 0);
        row.index = i;
        row.ranges.Title = ranges[0];
        row.ranges.Summary = ranges[2];
        row.ranges.Exact = r.Substring;
        scored.push_back(std::move(row));
    }
    if (anyExact) {
        scored.erase(std::remove_if(scored.begin(), scored.end(), [](const Scored& s) { return !s.ranges.Exact; }),
                     scored.end());
    }
    std::sort(scored.begin(), scored.end(), [&all](const Scored& a, const Scored& b) {
        if (a.key != b.key)
            return a.key > b.key;
        return all[a.index].Name < all[b.index].Name;
    });
    filtered_.reserve(scored.size());
    filteredRanges_.reserve(scored.size());
    for (Scored& row : scored) {
        filtered_.push_back(std::move(all[row.index]));
        filteredRanges_.push_back(std::move(row.ranges));
    }
}

void CommandPaletteUi::dispatchSelected() {
    if (filtered_.empty() || selected_ < 0 || selected_ >= static_cast<int>(filtered_.size())) {
        return;
    }
    const Command& cmd = filtered_[selected_];

    // A view switcher row carries its view id: run view.activate with it, no argument form. Latched like
    // every other run (#1703).
    if (viewSwitcher_ && static_cast<std::size_t>(selected_) < filteredViewIds_.size()) {
        nlohmann::json args = nlohmann::json::object();
        args["id"] = filteredViewIds_[static_cast<std::size_t>(selected_)];
        pendingDispatchName_ = cmd.Name;
        pendingDispatchArgs_ = std::make_shared<nlohmann::json>(std::move(args));
        pendingDispatchDestructive_ = false;
        pendingDispatchViewRow_ = true;
        hasPendingDispatch_ = true;
        dispatchError_.clear();
        return;
    }

    // Check for required params without values.
    for (const ParamSpec& p : cmd.Params) {
        if (p.Required) {
            // Open arg-form mode.
            argFormCmd_ = cmd;
            argFormStep_ = 0;
            argFocusPending_ = true;
            dispatchError_.clear();
            argFormBufs_.clear();
            argFormSeeds_.clear();
            for (size_t i = 0; i < cmd.Params.size(); ++i) {
                std::string def; // the field starts with the parameter's default, if it has one
                if (cmd.Params[i].Default && !cmd.Params[i].Default->is_null()) {
                    const nlohmann::json& d = *cmd.Params[i].Default;
                    def = d.is_string() ? d.get<std::string>() : d.dump();
                }
                argFormBufs_.push_back(def);
                argFormSeeds_.push_back(def);
            }
            return;
        }
    }

    // No required params. LATCH for deferred dispatch — do NOT dispatch inline:
    // this runs inside the palette's Begin("##cmdpalette")/End() scope, and a
    // command that touches the ImGui window stack would corrupt it here (#1703).
    // Draw() drains the latch at top-of-frame, outside the Begin/End.
    pendingDispatchName_ = cmd.Name;
    pendingDispatchViewRow_ = false;
    pendingDispatchArgs_.reset(); // null = empty-object args
    // Destructive commands require Shift+Enter (already checked by caller).
    pendingDispatchDestructive_ = cmd.Destructive;
    hasPendingDispatch_ = true;
    dispatchError_.clear();
}

void CommandPaletteUi::drainPendingDispatch(AppController& app) {
    if (!hasPendingDispatch_) {
        return;
    }
    hasPendingDispatch_ = false;
    CommandContext ctx;
    ctx.ScenarioHost = &app;
    ctx.Threading = &app;
    ctx.Source = CommandSource::Palette;
    ctx.ConfirmedDestructive = pendingDispatchDestructive_;
    ctx.RecordRecent = !pendingDispatchViewRow_;
    const nlohmann::json args = pendingDispatchArgs_ ? *pendingDispatchArgs_ : nlohmann::json::object();
    CommandResult r = app.Commands().Dispatch(pendingDispatchName_, args, ctx);
    pendingDispatchArgs_.reset();
    // Some commands answer Success and say in the result that the work failed (#3109).
    std::string resultError;
    if (ReportsFailure(r, resultError)) {
        r.Ok = false;
        r.Error.Message = std::move(resultError);
    }
    if (!r.Ok) {
        LOG_WARN("Palette: dispatch '%s' failed: %s", pendingDispatchName_.c_str(), r.Error.Message.c_str());
        // Stay open with whatever was typed: closing here would discard the argument
        // buffers and leave the log as the only trace of why nothing happened.
        std::string why = r.Error.Message.empty()
                              ? std::string(SmatchetLocalization::T("cmdpalette.run_failed_unknown",
                                                                    "The command failed without an error message."))
                              : r.Error.Message;
        if (!r.Error.Hint.empty()) {
            why += " ";
            why += r.Error.Hint;
        }
        dispatchError_ = SmatchetLocalization::Format("cmdpalette.run_failed", "Could not run: %s", why.c_str());
        // Enter deactivated the input it was pressed in; put the caret back.
        if (argFormStep_ >= 0) {
            argFocusPending_ = true;
        } else {
            focusFilterPending_ = true;
        }
        return;
    }
    // A view picked in the switcher is listed as the switcher, which reopens it, not as a view.activate
    // that would ask for a raw id.
    if (pendingDispatchViewRow_) {
        app.Commands().RecordRecent("view.switcher");
    }
    const Command* const answered = app.Commands().FindLocked(pendingDispatchName_);
    if (answered != nullptr && answered->ResultIsAnswer && r.Data) {
        SmatchetToastManager::Instance().Push(answered->Title.empty() ? TitleCasedSlugFromCommandId(answered->Name)
                                                                      : answered->Title,
                                              AnswerAsText(*r.Data, 240), ToastType::Info, 8000);
    }
    // Persist recents so they survive restarts.
    app.Commands().SaveRecents();
    closePalette(false);
}

void CommandPaletteUi::drawDispatchError() const {
    if (dispatchError_.empty()) {
        return;
    }
    ImGui::PushStyleColor(ImGuiCol_Text, SmatchetTheme::GetActiveSemanticColors().ErrorText);
    ImGui::TextWrapped("%s", dispatchError_.c_str());
    ImGui::PopStyleColor();
}

// A parameter with a fixed set of values (Enum, or true/false for a Bool) is a combo; the rest are
// text fields whose hint is the parameter's description.
bool CommandPaletteUi::drawArgInput(std::size_t i) {
    const ParamSpec& p = argFormCmd_.Params[i];
    std::string& buf = argFormBufs_[i];
    const std::string label = "##arg" + std::to_string(i);
    std::vector<std::string> choices = p.Enum;
    if (choices.empty() && p.Type == ParamType::Bool) {
        choices.emplace_back("true");
        choices.emplace_back("false");
    }
    if (choices.empty()) {
        return SmatchetInput::GrowingText(label.c_str(), buf, 0, nullptr, nullptr, p.Description.c_str());
    }
    const char* preview = !buf.empty()             ? buf.c_str()
                          : !p.Description.empty() ? p.Description.c_str()
                                                   : SmatchetLocalization::T("cmdpalette.arg_pick", "Pick a value");
    bool changed = false;
    if (ImGui::BeginCombo(label.c_str(), preview)) {
        // An optional argument can be left out again after a value was picked.
        if (!p.Required && ImGui::Selectable(SmatchetLocalization::T("cmdpalette.arg_none", "(none)"), buf.empty())) {
            buf.clear();
            changed = true;
        }
        for (const std::string& choice : choices) {
            const bool current = buf == choice;
            if (ImGui::Selectable(choice.c_str(), current)) {
                buf = choice;
                changed = true;
            }
            if (current) {
                ImGui::SetItemDefaultFocus();
            }
        }
        ImGui::EndCombo();
    }
    return changed;
}

void CommandPaletteUi::drawArgForm() {
    // The command being filled in replaces the search box, so the form says what it is for.
    const std::string title =
        argFormCmd_.Title.empty() ? TitleCasedSlugFromCommandId(argFormCmd_.Name) : argFormCmd_.Title;
    ImGui::TextUnformatted(title.c_str());
    if (!argFormCmd_.Summary.empty()) {
        ImGui::TextDisabled("%s", argFormCmd_.Summary.c_str());
    }
    ImGui::Separator();
    ImGui::TextUnformatted(SmatchetLocalization::T("cmdpalette.parameters", "Parameters:"));
    argKeyboardOnField_ = false;
    for (std::size_t i = 0; i < argFormCmd_.Params.size(); ++i) {
        const ParamSpec& p = argFormCmd_.Params[i];
        ImGui::Text("%s%s:", p.Name.c_str(), p.Required ? " *" : "");
        ImGui::SameLine();
        ImGui::SetNextItemWidth(-1.f);
        if (i == 0 && argFocusPending_) {
            argFocusPending_ = false;
            ImGui::SetKeyboardFocusHere();
        }
        if (drawArgInput(i)) {
            dispatchError_.clear(); // the message described the previous values
        }
        // Enter runs the form only from an argument field: on Back or Cancel it presses that button.
        argKeyboardOnField_ =
            argKeyboardOnField_ || ImGui::IsItemFocused() || ImGui::IsItemActive() || ImGui::IsItemDeactivated();
    }
    drawArgFormButtons();
    drawDispatchError();
}

void CommandPaletteUi::drawArgFormButtons() {
    std::string missing;
    for (std::size_t i = 0; i < argFormCmd_.Params.size(); ++i) {
        if (argFormCmd_.Params[i].Required && argFormBufs_[i].empty()) {
            if (!missing.empty()) {
                missing += ", ";
            }
            missing += argFormCmd_.Params[i].Name;
        }
    }
    const bool canRun = missing.empty();
    // Enter or Esc pressed in an open combo closes the combo; it does not also run or leave the form.
    const bool popupUp = popupOpenLastFrame_ || AnyPopupOpen();
    if (!canRun)
        ImGui::BeginDisabled();
    const bool run = ImGui::Button(SmatchetLocalization::T("cmdpalette.run", "Run")) ||
                     (canRun && !popupUp && argKeyboardOnField_ && ImGui::IsKeyPressed(ImGuiKey_Enter, false));
    if (!canRun) {
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
            ImGui::SetTooltip("%s", SmatchetLocalization::Format("cmdpalette.fill_in", "Fill in: %s", missing.c_str()));
        }
    }
    if (run) {
        nlohmann::json args = nlohmann::json::object();
        for (std::size_t i = 0; i < argFormCmd_.Params.size(); ++i) {
            const std::string& val = argFormBufs_[i];
            if (!val.empty()) {
                args[argFormCmd_.Params[i].Name] = val;
            }
        }
        // LATCH for deferred dispatch (#1703) — the "Run" button fires inside the
        // palette's Begin/End scope, same window-stack-corruption hazard as the
        // no-arg path. Draw() drains it at top-of-frame.
        pendingDispatchName_ = argFormCmd_.Name;
        pendingDispatchArgs_ = std::make_shared<nlohmann::json>(std::move(args));
        pendingDispatchDestructive_ = argFormCmd_.Destructive;
        pendingDispatchViewRow_ = false;
        hasPendingDispatch_ = true;
        dispatchError_.clear();
    }
    ImGui::SameLine();
    // Back, not Close: the query and the list are still there to pick another command.
    if (ImGui::Button(SmatchetLocalization::T("cmdpalette.back", "Back")) ||
        (!popupUp && ImGui::IsKeyPressed(ImGuiKey_Escape, false))) {
        backToList();
        return;
    }
    ImGui::SameLine();
    if (ImGui::Button(SmatchetLocalization::T("common.cancel", "Cancel"))) {
        Close();
    }
}

void CommandPaletteUi::backToList() {
    argFormStep_ = -1;
    argFocusPending_ = false;
    argFormBufs_.clear();
    argFormSeeds_.clear();
    dispatchError_.clear();
    focusFilterPending_ = true;
    scrollToSelected_ = true;
}

// A left click that lands outside the palette dismisses it, as Esc does, except while a popup is up
// (that click closes the popup) or the argument form holds values the click would throw away.
void CommandPaletteUi::closeOnOutsideClick() {
    // The click that opened the palette is not a click outside it.
    // Nor is a click on another control that drives the palette (the menu-bar command box).
    if (!ImGui::IsMouseClicked(ImGuiMouseButton_Left) || ImGui::GetFrameCount() <= openedFrame_ ||
        ImGui::GetFrameCount() <= keepOpenOnClickUntilFrame_) {
        return;
    }
    if (ImGui::IsWindowHovered(ImGuiHoveredFlags_RootAndChildWindows | ImGuiHoveredFlags_AllowWhenBlockedByPopup |
                               ImGuiHoveredFlags_AllowWhenBlockedByActiveItem)) {
        return;
    }
    if (popupOpenLastFrame_ || AnyPopupOpen()) {
        return;
    }
    for (std::size_t i = 0; argFormStep_ >= 0 && i < argFormBufs_.size(); ++i) {
        const bool seeded = i < argFormSeeds_.size() && argFormSeeds_[i] == argFormBufs_[i];
        if (!argFormBufs_[i].empty() && !seeded) {
            return; // a value the user typed or picked
        }
    }
    // Focus stays where the user clicked rather than going back to where the palette was opened from.
    closePalette(false);
}

void CommandPaletteUi::Draw(AppController& app) {
    // #1703 — drain any command latched by the PREVIOUS frame's dispatchSelected()
    // / arg-form "Run" here, at the TOP of Draw, BEFORE the palette's own
    // Begin("##cmdpalette"). A latched command that opens/closes a window or is
    // otherwise re-entrant then runs at a clean ImGui nesting level instead of
    // mid-Begin/End (the window-stack corruption that aborted the process). Runs
    // even when open_ is false — the dispatch itself is what closes the palette.
    drainPendingDispatch(app);

    // Open/close is driven by the rebindable ui.command_palette binding (default
    // Ctrl+Shift+P), dispatched in SmatchetUI::dispatchKeybindings; this method only
    // renders the palette window when open_ is set.
    if (!open_)
        return;

    // Center the modal in the work area (the viewport minus the main menu bar and other insets),
    // clamped to it so a small window cannot push its edges (and the Cancel button on the top row)
    // off screen or under the menu bar. Each axis is floored at 1 px: a 0 size means auto-fit to
    // ImGui, which a minimised window would otherwise request.
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(viewport->GetWorkCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2((std::max)(1.0f, (std::min)(600.f, viewport->WorkSize.x)),
                                    (std::max)(1.0f, (std::min)(420.f, viewport->WorkSize.y))),
                             ImGuiCond_Always);
    ImGui::SetNextWindowBgAlpha(0.97f);

    ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoScrollbar |
                             ImGuiWindowFlags_NoMove;
    if (!ImGui::Begin(kPaletteWindowName, &open_, flags)) {
        ImGui::End();
        return;
    }
    closeOnOutsideClick();
    if (!open_) {
        ImGui::End();
        return;
    }
    const bool argForm = argFormStep_ >= 0;

    // Auto-focus the filter input on first appearance, or whenever a caller
    // re-armed focus via FocusFilterInput(). SetWindowFocus() comes first: the
    // re-arm path exists precisely for the case where ANOTHER window holds focus
    // (the first-run Preferences surface opening after the palette did), and
    // focusing the item without focusing its window leaves the input inactive.
    if (!argForm && (ImGui::IsWindowAppearing() || focusFilterPending_)) {
        focusFilterPending_ = false;
        ImGui::SetWindowFocus();
        ImGui::SetKeyboardFocusHere();
    }

    // Active category scope (e.g. "Open View..."): say so instead of leaking the id
    // prefix into the search box (P2-M7).
    if (viewSwitcher_) {
        ImGui::TextDisabled("%s", SmatchetLocalization::T("cmdpalette.scope_switch_view", "Switch to view"));
    } else if (!categoryLabel_.empty()) {
        ImGui::TextDisabled(
            "%s", SmatchetLocalization::Format("cmdpalette.scope", "Showing %s commands only", categoryLabel_.c_str()));
    }

    // The argument form replaces the search box and the list until Run or Back.
    if (argForm) {
        drawArgForm();
        popupOpenLastFrame_ = AnyPopupOpen();
        ImGui::End();
        return;
    }

    // Filter text input, narrowed so the Cancel button beside it fits.
    const char* cancelLabel = SmatchetLocalization::T("common.cancel", "Cancel");
    const ImGuiStyle& style = ImGui::GetStyle();
    const float rowStartX = ImGui::GetCursorPosX();
    const float rowWidth = ImGui::GetContentRegionAvail().x;
    const float cancelWidth = ImGui::CalcTextSize(cancelLabel).x + style.FramePadding.x * 2.0f;
    ImGui::SetNextItemWidth(
        (std::max)(1.0f, (std::min)(ImGui::CalcItemWidth(), rowWidth - cancelWidth - style.ItemSpacing.x)));
    const char* filterHint = viewSwitcher_ ? SmatchetLocalization::T("cmdpalette.hint_view", "Type a view name...")
                                           : SmatchetLocalization::T("cmdpalette.hint", "Type a command or search...");
    bool filterChanged = ImGui::InputTextWithHint("##cmdq", filterHint, filterBuf_, sizeof(filterBuf_),
                                                  ImGuiInputTextFlags_CallbackHistory, KeepArrowKeysInFilterInput);
    if (ImGui::IsItemActive()) {
        // A one-line input leaves PageUp/PageDown unowned, and ImGui's page navigation would then move
        // the keyboard off the query. Claimed here, they only page the highlight (moveSelectionByKeys).
        ImGui::SetKeyOwner(ImGuiKey_PageUp, ImGui::GetItemID());
        ImGui::SetKeyOwner(ImGuiKey_PageDown, ImGui::GetItemID());
        filterChanged |= SmatchetLocalizedImGui::HookDictationOnLastItem(filterBuf_, sizeof(filterBuf_));
    } else {
        // Not the whole hook: it would unregister a field without the caret, and the palette takes dictated text while
        // it is open. Enter in the draw that is the first to show such text takes the caret out, and the list has to
        // re-rank before Enter picks from it.
        g_dictationRouter.RegisterInputTextWithItemId(filterBuf_, sizeof(filterBuf_), nullptr, ImGui::GetItemID(),
                                                      ImGui::GetFrameCount());
        filterChanged |= SmatchetLocalizedImGui::TakeDictatedEditOfLastItem();
    }
    if (filterChanged) {
        // A new query re-ranks the list, so the old index now names an unrelated row:
        // go back to the best match, which is what Enter should run.
        selected_ = 0;
        scrollToSelected_ = true;
        dispatchError_.clear();
    }
    if (filterChanged || listStale_) {
        listStale_ = false;
        rebuildFiltered(app);
    }

    // Cancel sits above the list, so neither a long result list nor a short window can push it out
    // of reach. Same exit as Escape; returning here also stops Enter on the keyboard-focused button
    // from running the selected command in handleListNavigation below.
    ImGui::SameLine(rowStartX + rowWidth - cancelWidth);
    if (ImGui::Button(cancelLabel)) {
        Close();
        ImGui::End();
        return;
    }

    ImGui::Separator();

    const ImGuiIO& io = ImGui::GetIO();
    handleListNavigation(io);

    drawCommandList(io);

    // Hint line.
    ImGui::Separator();
    drawDispatchError();
    if (filtered_.empty()) {
        ImGui::TextDisabled("%s", SmatchetLocalization::T("cmdpalette.footer_hint_empty",
                                                          "Esc to close · change the search to see commands"));
    } else if (filtered_[selected_].Destructive) {
        ImGui::TextColored(SmatchetTheme::Colors::PriorityHigh, "%s",
                           SmatchetLocalization::T("cmdpalette.destructive_hint",
                                                   "Destructive — hold Shift and click, or press Shift+Enter"));
    } else if (viewSwitcher_) {
        ImGui::TextDisabled("%s", SmatchetLocalization::T("cmdpalette.footer_hint_view",
                                                          "Enter to switch · Esc to close · Up/Down to navigate"));
    } else {
        ImGui::TextDisabled("%s", SmatchetLocalization::T("cmdpalette.footer_hint",
                                                          "Enter to run · Esc to close · Up/Down to navigate"));
    }

    popupOpenLastFrame_ = AnyPopupOpen();
    ImGui::End();
}

// List keys + Enter/Escape dispatch. Destructive commands require Shift+Enter.
// Split out of Draw for function-size compliance; runs inside the active palette Begin scope.
void CommandPaletteUi::handleListNavigation(const ImGuiIO& io) {
    moveSelectionByKeys(io);

    // Enter dispatch. Destructive requires Shift; without it, say so rather than do nothing.
    // Enter that picks an item of the row context menu (or a modal over the palette) is that popup's.
    const bool popupUp = popupOpenLastFrame_ || AnyPopupOpen();
    if (ImGui::IsKeyPressed(ImGuiKey_Enter, false) && !filtered_.empty() && !popupUp) {
        const Command& sel = filtered_[selected_];
        if (!sel.Destructive || io.KeyShift) {
            dispatchSelected();
        } else {
            dispatchError_ = DestructiveBlockedMessage();
        }
    }
    // Esc pressed in the row context menu closes that menu only.
    if (ImGui::IsKeyPressed(ImGuiKey_Escape, false) && !popupUp) {
        Close();
    }
}

// Up/Down step and wrap at the ends (on a fresh press only, so a held key stops at the end instead of
// cycling round), PageUp/PageDown move by the rows the list shows, Ctrl+Home/Ctrl+End jump to the ends.
// Plain Home/End stay with the search box's caret.
void CommandPaletteUi::moveSelectionByKeys(const ImGuiIO& io) {
    const int last = static_cast<int>(filtered_.size()) - 1;
    if (last < 0) {
        return;
    }
    int next = selected_;
    if (ImGui::IsKeyPressed(ImGuiKey_UpArrow, true)) {
        next = next > 0 ? next - 1 : (ImGui::IsKeyPressed(ImGuiKey_UpArrow, false) ? last : next);
    }
    if (ImGui::IsKeyPressed(ImGuiKey_DownArrow, true)) {
        next = next < last ? next + 1 : (ImGui::IsKeyPressed(ImGuiKey_DownArrow, false) ? 0 : next);
    }
    if (ImGui::IsKeyPressed(ImGuiKey_PageUp, true)) {
        next = (std::max)(0, next - pageRows_);
    }
    if (ImGui::IsKeyPressed(ImGuiKey_PageDown, true)) {
        next = (std::min)(last, next + pageRows_);
    }
    if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_Home, false)) {
        next = 0;
    }
    if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_End, false)) {
        next = last;
    }
    if (next != selected_) {
        selected_ = next;
        scrollToSelected_ = true;
        dispatchError_.clear();
    }
}

// Shown in place of the rows when the query matches nothing: an empty list with "Enter to run" under
// it reads as broken. Under a category scope the match may be outside it, so offer to drop the scope.
void CommandPaletteUi::drawNoMatch() {
    ImGui::TextDisabled(
        "%s", viewSwitcher_
                  ? SmatchetLocalization::Format("cmdpalette.no_view_match", "No view matches \"%s\".", filterBuf_)
                  : SmatchetLocalization::Format("cmdpalette.no_match", "No command matches \"%s\".", filterBuf_));
    if ((!categoryPrefix_.empty() || viewSwitcher_) &&
        ImGui::Button(SmatchetLocalization::T("cmdpalette.show_all", "Search all commands"))) {
        SetCategoryPrefix(nullptr, nullptr);
        focusFilterPending_ = true;
    }
}

// Scrollable command-list child. Owns its own BeginChild/EndChild pair. Destructive rows render in
// the warning colour and require Shift to dispatch on click.
void CommandPaletteUi::drawCommandList(const ImGuiIO& io) {
    // Shrink below the default height in a short window so the hint line under the list stays
    // visible: the space it needs is the separator above it plus the item spacing on either side.
    // ImGui draws the separator max(SeparatorSize, 1) px thick, and SeparatorSize scales with DPI.
    // A failure message, drawn under the list, takes its lines from the list too.
    const ImGuiStyle& style = ImGui::GetStyle();
    const float hintH = style.ItemSpacing.y * 2.0f + (std::max)(style.SeparatorSize, 1.0f) + ImGui::GetTextLineHeight();
    float listH = (std::max)(ImGui::GetFrameHeight(), (std::min)(300.f, ImGui::GetContentRegionAvail().y - hintH));
    if (!dispatchError_.empty()) {
        const float errorH =
            ImGui::CalcTextSize(dispatchError_.c_str(), nullptr, false, ImGui::GetContentRegionAvail().x).y;
        listH = (std::max)(ImGui::GetFrameHeight(), listH - errorH - style.ItemSpacing.y);
    }
    // The rows that fit, less one so a page step keeps the last row seen in view.
    pageRows_ = (std::max)(1, static_cast<int>(listH / (ImGui::GetTextLineHeight() + style.ItemSpacing.y)) - 1);
    ImGui::BeginChild("##cmdlist", ImVec2(0, listH), false);
    if (filtered_.empty()) {
        drawNoMatch();
    }
    const bool sections = recentCount_ > 0 && recentCount_ < static_cast<int>(filtered_.size());
    for (int i = 0; i < static_cast<int>(filtered_.size()); ++i) {
        const Command& c = filtered_[i];
        const bool isSelected = (i == selected_);
        // With no query, the recently run commands come first: label both parts.
        if (sections && i == 0) {
            ImGui::SeparatorText(SmatchetLocalization::T("cmdpalette.recent", "Recent"));
        } else if (sections && i == recentCount_) {
            ImGui::SeparatorText(SmatchetLocalization::T("cmdpalette.all_commands", "All commands"));
        }

        // Full row width captured before the selectable (cursor is at the row's left edge) so the
        // bound-combo hint can be right-aligned over the selectable's empty right region.
        const float rowWidth = ImGui::GetContentRegionAvail().x;

        // Destructive rows drawn in warning colour.
        if (c.Destructive) {
            ImGui::PushStyleColor(ImGuiCol_Text, SmatchetTheme::Colors::PriorityHigh);
        }

        // Selectable row. Leads with the human Title (title-cased-slug fallback — the
        // registry's own contract says raw ids never reach a widget, P2-M7); the dotted
        // id is drawn dimmed after the text. The combo (if any) is drawn separately
        // right-aligned, not baked into the label, so the selectable id stays stable as
        // bindings change (##Name keeps it stable across Title edits too).
        const std::string primary = c.Title.empty() ? TitleCasedSlugFromCommandId(c.Name) : c.Title;
        // A view switcher row is keyed by its view id: every one of them runs view.activate.
        const bool viewRow = viewSwitcher_ && static_cast<std::size_t>(i) < filteredViewIds_.size();
        const std::string rowLabel =
            "###row_" + (viewRow ? "view:" + filteredViewIds_[static_cast<std::size_t>(i)] : c.Name);
        const ImVec2 textPos = ImGui::GetCursorScreenPos(); // a Selectable draws its label at the cursor
        const bool activated = ImGui::Selectable(rowLabel.c_str(), isSelected, ImGuiSelectableFlags_None,
                                                 ImVec2(0, ImGui::GetTextLineHeight()));
        // Only a click runs a row here. Enter belongs to the highlighted row (handleListNavigation): ImGui's own
        // keyboard cursor can stand on another one, and one key press must never start two commands (#3111).
        if (activated && ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
            if (selected_ != i) {
                dispatchError_.clear();
            }
            selected_ = i;
            if (!c.Destructive || io.KeyShift) {
                dispatchSelected();
            } else {
                dispatchError_ = DestructiveBlockedMessage();
                focusFilterPending_ = true; // the keys go back to the search box and the highlight it moves
            }
        }
        // A view row has no shortcut of its own to set, and its id is not something to learn here.
        const std::string combo =
            !viewRow && keybindings_ != nullptr ? BoundHotkeyDisplay(*keybindings_, c.Name) : std::string();
        const PaletteRowLayout layout =
            layoutRow(primary, c.Summary, viewRow ? std::string() : c.Name, combo, rowWidth);
        drawRowText(i, primary, c.Summary, layout, textPos);
        if (c.Destructive) {
            ImGui::PopStyleColor();
        }
        if (viewRow) {
            if (isSelected) {
                ImGui::SetItemDefaultFocus();
                if (scrollToSelected_) {
                    ImGui::SetScrollHereY(0.5f);
                }
            }
            continue;
        }
        // Per-row right-click: latch a "Set shortcut…" request for SmatchetUI's quick-bind modal.
        if (ImGui::BeginPopupContextItem()) {
            if (ImGui::MenuItem(SmatchetLocalization::T("cmdpalette.set_shortcut", "Set shortcut..."))) {
                requestQuickBindCommandId_ = c.Name;
            }
            ImGui::EndPopup();
        }
        drawRowIdAndCombo(c.Name, combo, layout);
        if (isSelected) {
            ImGui::SetItemDefaultFocus();
            // Only when the selection just moved: doing this every frame pins the list to
            // the selected row and makes the wheel and the scrollbar snap back.
            if (scrollToSelected_) {
                ImGui::SetScrollHereY(0.5f);
            }
        }
    }
    scrollToSelected_ = false;
    ImGui::EndChild();
}

// Title, two spaces, Summary: the text the row's Selectable used to carry as its label, with the letters
// that matched the query marked (SmatchetMatchHighlight, the theme's selected-text colour).
// A shortened summary is shown whole in the tooltip of the row, which is the last item drawn before this call.
void CommandPaletteUi::drawRowText(int row, const std::string& primary, const std::string& summary,
                                   const PaletteRowLayout& layout, const ImVec2& pos) const {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const bool haveRanges = row >= 0 && static_cast<std::size_t>(row) < filteredRanges_.size();
    const RowRanges* ranges = haveRanges ? &filteredRanges_[static_cast<std::size_t>(row)] : nullptr;
    DrawFittedText(dl, pos, primary, layout.TitleW, ranges != nullptr ? &ranges->Title : nullptr);
    DrawFittedText(dl, ImVec2(pos.x + layout.SummaryX, pos.y), summary, layout.SummaryW,
                   ranges != nullptr ? &ranges->Summary : nullptr);
    if (ImGui::CalcTextSize(summary.c_str()).x > layout.SummaryW && ImGui::BeginItemTooltip()) {
        ImGui::PushTextWrapPos(ImGui::GetFontSize() * 35.0f);
        ImGui::TextUnformatted(summary.c_str());
        ImGui::PopTextWrapPos();
        ImGui::EndTooltip();
    }
}

PaletteRowLayout CommandPaletteUi::layoutRow(const std::string& primary, const std::string& summary,
                                             const std::string& id, const std::string& combo, float rowWidth) {
    PaletteRowWidths w;
    w.Row = rowWidth;
    w.Title = ImGui::CalcTextSize(primary.c_str()).x;
    w.Summary = ImGui::CalcTextSize(summary.c_str()).x;
    w.Id = ImGui::CalcTextSize(id.c_str()).x;
    w.Combo = ImGui::CalcTextSize(combo.c_str()).x;
    w.TextGap = ImGui::CalcTextSize("  ").x;
    w.IdGap = w.TextGap + ImGui::GetStyle().ItemSpacing.x * 2.0f;
    return LayoutPaletteRow(w);
}

// The dotted command id, dimmed, after the label text (power users still see / can learn the id; novices read
// the Title), and the bound shortcut, dimmed, at the row's right end.
void CommandPaletteUi::drawRowIdAndCombo(const std::string& id, const std::string& combo,
                                         const PaletteRowLayout& layout) {
    if (layout.IdW > 0.0f) {
        const char* begin = id.c_str();
        const char* end = begin + id.size();
        const char* fitEnd = FitWithEllipsis(begin, end, layout.IdW);
        ImGui::SameLine(layout.IdX);
        ImGui::TextDisabled("%.*s%s", static_cast<int>(fitEnd - begin), begin, fitEnd != end ? kEllipsis : "");
    }
    if (!combo.empty()) {
        ImGui::SameLine(layout.ComboX);
        ImGui::TextDisabled("%s", combo.c_str());
    }
}

int CommandPaletteUi::FilteredCount() const { return static_cast<int>(filtered_.size()); }

const char* CommandPaletteUi::FilteredName(int i) const {
    return (i >= 0 && i < FilteredCount()) ? filtered_[static_cast<std::size_t>(i)].Name.c_str() : "";
}

std::size_t CommandPaletteUi::FilteredTitleRangeCount(int i) const {
    return (i >= 0 && static_cast<std::size_t>(i) < filteredRanges_.size())
               ? filteredRanges_[static_cast<std::size_t>(i)].Title.size()
               : 0;
}

const char* CommandPaletteUi::FilteredViewId(int i) const {
    return (viewSwitcher_ && i >= 0 && static_cast<std::size_t>(i) < filteredViewIds_.size())
               ? filteredViewIds_[static_cast<std::size_t>(i)].c_str()
               : "";
}

std::string CommandPaletteUi::TakeQuickBindRequest() {
    std::string id;
    id.swap(requestQuickBindCommandId_);
    return id;
}

} // namespace cmd
} // namespace smatchet
