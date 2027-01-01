#pragma once

// The places a GitHub, Linear or Plane link may name (Tracker/TrackerLinkGesturePure.h), from the settings.

#include <vector>

struct TrackerConfig;

namespace smatchet {
namespace jira_links {
struct SiteTable;
}
namespace tracker_links {
struct Place; // include Tracker/TrackerLinkGesturePure.h to call BuildPlaces
}
namespace sync {

/// One place per tracker other than Jira that has an address and a secret; empty in a Jira-only setup. A server that is
/// set up with http has no place: links are read with https only. No I/O.
std::vector<tracker_links::Place> BuildPlaces(const TrackerConfig& cfg, const jira_links::SiteTable& jiraSites);

} // namespace sync
} // namespace smatchet
