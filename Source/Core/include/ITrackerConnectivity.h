#pragma once
#include <string>
#include <utility>
#include <vector>

#include "SmatchetResult.h"
#include "TrackerError.h"
#include "TrackerFieldSchema.h"

struct TrackerConfig;

enum class TrackerReachabilityProbeKind {
    AuthenticatedReachable,
    ReachableAuthOrConfigError,
    TransportDown,
    ServiceUnavailable,
};

/// True for the answers that mean the tracker cannot be used now. A refused sign-in is an answer.
inline bool IsTrackerDown(TrackerReachabilityProbeKind kind) {
    return kind == TrackerReachabilityProbeKind::TransportDown ||
           kind == TrackerReachabilityProbeKind::ServiceUnavailable;
}

/// Whose API key a tracker answered to. Only Linear fills it in: its issue keys and team keys do not say which
/// workspace they belong to. The ids are private: never log them, and store them only as hashes.
struct TrackerAccountIdentity {
    std::string WorkspaceId;
    std::string WorkspaceName;
    std::string WorkspaceUrlName; ///< the workspace's part of an issue's web address
    std::string UserId;

    bool IsKnown() const noexcept { return !WorkspaceId.empty() && !UserId.empty(); }
};

struct TrackerReachabilityProbeResult {
    TrackerReachabilityProbeKind Kind = TrackerReachabilityProbeKind::TransportDown;
    std::string Diagnostic; ///< shown and logged: the state, or the tracker's error text without credentials
    TrackerAccountIdentity Account{};
};

/// ListProjectsTyped's result: the visible projects, or why listing them failed.
using ProjectListResult = Result<std::vector<RemoteProject>, TrackerError>;

class ITrackerConnectivity {
  public:
    virtual ~ITrackerConnectivity() = default;

    virtual std::string GetTrackerType() const = 0;

    virtual TrackerReachabilityProbeResult ProbeReachability(const TrackerConfig& cfg) = 0;

    // Best-effort extract of a single project from a backend-specific query.
    // Returns "" when no project clause is present OR when multiple projects are referenced
    // (sentinel for the "ambiguous" case — callers must surface a picker).
    virtual std::string ExtractProjectFromQuery(const std::string& /*query*/) const { return ""; }

    // List projects visible to the current credentials; backends that support project enumeration
    // (Jira / Plane / GitHub / Linear) override this to drive the project picker. A failure keeps
    // its kind (Transport when the tracker is unreachable), so a caller can tell "offline" from
    // "no projects" and fall back to a saved list. Default: Ok and empty.
    virtual ProjectListResult ListProjectsTyped() { return ProjectListResult::Ok(std::vector<RemoteProject>()); }

    // Best-effort ListProjectsTyped: empty on any failure (for callers that only match against it).
    std::vector<RemoteProject> ListProjects() {
        ProjectListResult listed = ListProjectsTyped();
        return listed.has_value() ? std::move(listed.value()) : std::vector<RemoteProject>();
    }
};
