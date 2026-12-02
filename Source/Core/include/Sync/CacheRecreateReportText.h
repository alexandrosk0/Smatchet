#pragma once

// CacheRecreateReportText - the localized wording of the repair and recreate reports (the toasts after Repair and
// Recreate in Preferences > General). The pure builders in CacheRecreateReportPure.h take these strings, so that header
// stays free of the localization table; the `cache.recreate` command keeps their English defaults.
//
// Each fallback here is the English default of the same CacheRebuildReportStrings field: a test pins the two equal.

#include "SmatchetLocalization.h"
#include "Sync/CacheRecreateReportPure.h"

namespace smatchet {
namespace sync {

/// The report strings in the current UI language (any thread; the table lookup is locked).
inline CacheRebuildReportStrings LocalizedCacheRebuildReportStrings() {
    CacheRebuildReportStrings strings;
    strings.RepairSucceeded = SmatchetLocalization::T(
        "toast.local_db_repaired", "Local database repaired: {rows} queued item(s) carried over; refreshing issues.");
    strings.RepairIncomplete =
        SmatchetLocalization::T("toast.local_db_repaired_incomplete", "Could not read part of: {tables}.");
    strings.RepairNotDone =
        SmatchetLocalization::T("toast.local_db_not_repaired", "Local cache was not repaired: {detail}");
    strings.RepairMovedAside = SmatchetLocalization::T(
        "toast.local_db_repair_moved_aside",
        "The damaged local cache was moved aside, but the new database could not be set up: {detail}");
    strings.RecreateNotDone =
        SmatchetLocalization::T("toast.local_db_not_recreated", "Local cache was not recreated: {detail}");
    strings.RecreateWiped =
        SmatchetLocalization::T("toast.local_db_wiped_not_set_up",
                                "Local cache was wiped (cached issues and queued offline edits are gone) but "
                                "the new database could not be set up: {detail} Run sync.full or restart to "
                                "refill it.");
    return strings;
}

/// The failure text of a finished repair or recreate in the current UI language; "" when it succeeded. The error
/// detail (an SQLite or file-system message) stays as the failed step reported it.
inline std::string DescribeCacheRecreateOutcomeLocalized(const CacheRecreateOutcome& outcome) {
    if (outcome.Ok) {
        return std::string();
    }
    const CacheRebuildReportStrings strings = LocalizedCacheRebuildReportStrings();
    return outcome.Repaired ? DescribeCacheRepairFailure(outcome.Wiped, outcome.Error, strings)
                            : DescribeCacheRecreateFailure(outcome.Wiped, outcome.Error, strings);
}

} // namespace sync
} // namespace smatchet
