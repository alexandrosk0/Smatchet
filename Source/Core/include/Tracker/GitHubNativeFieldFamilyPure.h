#ifndef SMATCHET_GITHUB_NATIVE_FIELD_FAMILY_PURE_H
#define SMATCHET_GITHUB_NATIVE_FIELD_FAMILY_PURE_H

#include "Tracker/TrackerFieldSchema.h"

#include <string>

namespace smatchet {
namespace github {

/// Family of a built-in GitHub field the user can edit; Unknown for every other id (the read-only columns and
/// the "pv2." project fields, which carry their own). An editable field left at Unknown is refused by the
/// offline queue (#3299). `status` takes only open / closed, so it is not a free text field: Status keeps
/// paste and clear away from it; without options it still draws a text box. `assignee` starts as Text; the catalog
/// makes it UserMulti once it has the list of people to pick from. The query box then also offers membersOf(), which
/// GitHub does not have. `milestone` becomes SelectSingle the same way.
inline TrackerFieldFamily NativeFieldFamily(const std::string& fieldId) {
    if (fieldId == "summary" || fieldId == "description" || fieldId == "milestone" || fieldId == "assignee") {
        return TrackerFieldFamily::Text;
    }
    if (fieldId == "labels") {
        return TrackerFieldFamily::Labels;
    }
    if (fieldId == "status") {
        return TrackerFieldFamily::Status;
    }
    return TrackerFieldFamily::Unknown;
}

} // namespace github
} // namespace smatchet

#endif // SMATCHET_GITHUB_NATIVE_FIELD_FAMILY_PURE_H
