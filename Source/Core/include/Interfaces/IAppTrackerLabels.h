#ifndef SMATCHET_INTERFACES_IAPP_TRACKER_LABELS_H
#define SMATCHET_INTERFACES_IAPP_TRACKER_LABELS_H

// Narrow facet for the tracker's own label lists. AppController implements it; the labels editor depends on this, not
// on the full AppController.h.

#include <string>

struct LabelListLookup; // LabelListCacheService.h

class IAppTrackerLabels {
  public:
    virtual ~IAppTrackerLabels() = default;

    /// The focused pane's tracker's labels for one project, with their freshness; a missing list is fetched on a
    /// worker.
    virtual LabelListLookup TrackerLabelsForProject(const std::string& projectKey) const = 0;
    /// The cache key of the focused pane's tracker: the one the lists above belong to.
    virtual std::string FocusedCacheBackendKey() const = 0;
};

#endif // SMATCHET_INTERFACES_IAPP_TRACKER_LABELS_H
