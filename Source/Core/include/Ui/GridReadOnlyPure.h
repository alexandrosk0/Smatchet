#pragma once

/// Why a grid cell or column cannot be edited, for the cell's cursor and tooltip and the lock on the column header. No
/// ImGui here; Ui/SmatchetGridReadOnlyCue.cpp draws and words it.

#include "TicketGridModel.h"

namespace smatchet {
namespace grid {

enum class ReadOnlyReason {
    None,         ///< editable, or a column whose cells do something else on a click (attachments, worklog, votes...)
    Preference,   ///< Preferences > Read-only mode
    TrackerError, ///< the tracker's error banner is up
    NoFieldInfo,  ///< the field catalog does not know the field (not loaded yet, or another tracker's)
    Field,        ///< the tracker reports the field as read-only
    NoGridEditor, ///< editable on the tracker, but the grid has no editor for this kind of field
    Issue         ///< the tracker does not let this user change it on this issue
};

/// The reason that holds for every cell of the column, whatever the issue. `opensViewer`: a click on its cells opens a
/// window (History, Comments), so they are not dead ends.
inline ReadOnlyReason ColumnReadOnlyReason(const TicketGridColumn& column, bool opensViewer) {
    if (column.ColumnKind != TicketGridColumn::Kind::FieldValue || opensViewer) {
        return ReadOnlyReason::None;
    }
    const bool plain = column.Plan == TicketGridColumn::RenderPlan::PlainText;
    if (!plain && !column.NeedsAllowEditsCheck) {
        return ReadOnlyReason::None;
    }
    if (!column.CatalogResolved) {
        return ReadOnlyReason::NoFieldInfo;
    }
    if (column.CatalogReadOnly) {
        return ReadOnlyReason::Field;
    }
    return plain ? ReadOnlyReason::NoGridEditor : ReadOnlyReason::None;
}

/// The reason for one cell. A lasting one (the column's own) is named before a passing one, so nobody turns read-only
/// mode off to find the field still locked. `gridReadOnly`: the whole grid is, by preference or behind the error
/// banner. `allowed`: the tracker lets this user change the field on this issue.
inline ReadOnlyReason CellReadOnlyReason(const TicketGridColumn& column, bool opensViewer, bool gridReadOnly,
                                         bool readOnlyPreference, bool allowed) {
    const ReadOnlyReason ofColumn = ColumnReadOnlyReason(column, opensViewer);
    if (ofColumn != ReadOnlyReason::None || !column.NeedsAllowEditsCheck || opensViewer) {
        return ofColumn;
    }
    if (gridReadOnly) {
        return readOnlyPreference ? ReadOnlyReason::Preference : ReadOnlyReason::TrackerError;
    }
    return allowed ? ReadOnlyReason::None : ReadOnlyReason::Issue;
}

/// The lock on a column header: the tracker's own answer about the field. Not while the catalog is still on its way.
inline bool ColumnHeaderLocked(const TicketGridColumn& column, bool opensViewer) {
    const ReadOnlyReason reason = ColumnReadOnlyReason(column, opensViewer);
    return reason == ReadOnlyReason::Field || reason == ReadOnlyReason::NoGridEditor;
}

} // namespace grid
} // namespace smatchet
