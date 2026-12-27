#pragma once

// Parts of the new-issue row that need nothing of its state: the option and labels dropdowns, the project's
// catalog refresh, the required fields, and the "Create another" tick box Quick Create shares with it.

#include "Tracker/TrackerFieldSchema.h"

#include <string>
#include <unordered_set>

class AppController;
struct TrackerConfig;
struct IssueCreateResult;
struct UiDrawSession;

namespace SmatchetNewIssueDraft {

/// When the draft's project changed mid-session, starts a per-project catalog refresh on the joined background pool, so
/// the next submit sees that project's required fields.
void MaybeRefetchCatalogForProjectChange(AppController& app, UiDrawSession& d, const TrackerConfig& cfg);

/// The required-field ids of the draft's issue type (a memory-only create-meta lookup).
std::unordered_set<std::string> BuildDraftRequiredFieldIds(AppController& app, const UiDrawSession& d);

/// Catalog-option dropdown for a draft field (issue type, single-valued select and user fields): the shared dropdown
/// body with its filter, recent picks and keyboard. Recents share the grid editors' scope. True when an option was
/// picked; the draft then holds it.
bool DrawDraftOptionCombo(const AppController& app, UiDrawSession& d, const TrackerField* field,
                          const std::string& fieldId, const std::string& current);

/// The labels field: the grid's tick-box list, with the labels of the draft's project to pick from and an Add row for a
/// new one. `csv` is the comma-separated value. True when it changed.
bool DrawDraftLabelsCombo(const AppController& app, const UiDrawSession& d, const TrackerField* field,
                          const std::string& fieldId, std::string& csv);

/// Raises one message when the issue exists but some files did not reach it: the key, the first failure and how many
/// files wait in the offline queue. It replaces the success banner, so it names the key too.
void ReportCreatedWithAttachmentFailures(UiDrawSession& d, const IssueCreateResult& r);

/// The "Create another" tick box: after a create the form stays open for the next issue. One remembered setting for the
/// new-issue row and Quick Create.
void DrawCreateAnotherCheckbox(UiDrawSession& d);

/// What a form that stays open after a create does about the caret in its summary.
enum class NextIssueCaret {
    Take,  ///< Put it there: the window being drawn has the keyboard and nothing in it is active.
    Leave, ///< The user is typing in another field or works in another window.
    Wait,  ///< A button is still held down, such as the one that sent the form: ask again on the next frame.
};
NextIssueCaret CaretForNextIssue();

} // namespace SmatchetNewIssueDraft
