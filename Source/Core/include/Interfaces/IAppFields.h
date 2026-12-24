#ifndef SMATCHET_INTERFACES_IAPP_FIELDS_H
#define SMATCHET_INTERFACES_IAPP_FIELDS_H

// Narrow facet for the tracker field-catalog surface (list / get / refresh / icon-for) —
// AppController fan-in Phase 5. AppController implements it; the fields.* command TU
// (Commands/Builtin/BuiltinCommands_Fields.cpp) depends on this instead of the full
// AppController.h.
//
// Rank-0 leaf. The rank-3 TrackerField and TrackerConfig are forward-declared — the by-reference
// return / const-ref + pointer params don't require completeness at the declaration point; the
// fields.* TU includes the full types.
//
// FindFieldSnapshotById is also declared on IAppTicketMutations, and GetFieldCatalogError on IAppSync.
// Both are mirrored here so the fields.* TU rides a single facet. A single AppController override
// is the final overrider for every base carrying the same signature — no diamond, the facets are
// unrelated bases.
//
// FindFieldSnapshotById returns a handle that shares the lifetime of the catalog generation the field
// was found in: the field stays readable while the handle is held, even after a worker swaps the catalog.
//
// Pillar-1 note: GetAvailableFields is header-inlined and has per-frame callers (SmatchetUI's
// grid-frame catalog index, SmatchetGridHeaderUi's draft build). The accepted cost is one virtual
// call per getter per frame: AppController is non-final, so a call through the concrete
// AppController& / AppController* is also virtual unless the compiler devirtualizes it, and the
// header-inlined body cannot inline into those callers unless it does. Those callers keep binding
// the concrete type only so they do not depend on this facet header. This matches the
// IAppTicketData::GetActiveTicketsSnapshot / IAppSync::GetFieldCatalogError trade-off, not the
// inlined-hot-getter case the Pillar-1 exclusion protects.
//
// GetAvailableFields returns an immutable snapshot (shared_ptr to const), not a reference: worker
// threads replace the catalog (fetch, snapshot restore, backend switch), and a held snapshot is what
// keeps the vector a caller iterates alive across that swap. Per call: one uncontended lock and one
// refcount bump, never a catalog copy.

#include <memory>
#include <string>
#include <vector>

struct TrackerField;  // rank-3 Tracker/TrackerFieldSchema.h — reference return / pointer param
struct TrackerConfig; // rank-3 — const-ref param

class IAppFields {
  public:
    virtual ~IAppFields() = default;

    virtual std::shared_ptr<const std::vector<TrackerField>> GetAvailableFields() const = 0;
    virtual std::shared_ptr<const TrackerField> FindFieldSnapshotById(const std::string& fieldId) const = 0;
    virtual bool RefreshFieldCatalog(const TrackerConfig& cfg) = 0;
    virtual std::string GetFieldCatalogError() const = 0; ///< a copy: a worker may rewrite it
    virtual bool TryGetFieldIconMapTarget(const std::string& fieldId, const TrackerField* field,
                                          const std::string& rawValue, std::string& outPathOrUrl) const = 0;
};

#endif // SMATCHET_INTERFACES_IAPP_FIELDS_H
