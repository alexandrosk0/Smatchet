#pragma once

// Where the web pages of a tracker live, and the place a saved view with fixed issues belongs to (NamedIssueView.h).
// Pure: no I/O, no logging, no configuration type.

#include <string>

namespace smatchet {
namespace web_address {

/// "host[:port][/path]" of an http or https address, the host in lower case; empty when it has another form.
std::string PlaceBase(const std::string& webBase);

/// The web address for a GitHub API address: api.github.com -> github.com, api.octo.ghe.com -> octo.ghe.com, or an
/// Enterprise address without `/api/v3`.
std::string GitHubWebHost(const std::string& apiBaseUrl);

/// The web address for a Plane address: on Plane's cloud app.plane.so without a path, else the address as it is
/// without trailing slashes.
std::string NormalizePlaneWebBase(const std::string& base);

/// The repository as a place, "github.com/acme/app". `apiBaseUrl` is the address the requests go to. Empty when an
/// address or a name is missing or cannot be one.
/// A place names the web host with its port and path, then the names. All of it is in lower case but the path. The
/// scheme is not part of it: only a loopback address can keep http, every other one is sent with https.
std::string GitHubPlaceId(const std::string& apiBaseUrl, const std::string& owner, const std::string& repo);

/// "octo.ghe.com" for the web host ("octo.ghe.com") or the API host ("api.octo.ghe.com") of a GitHub Enterprise Cloud
/// server with data residency, in any case. Empty for every other host, also one with a port or another label.
std::string GitHubResidencyWebHost(const std::string& host);

/// The workspace as a place, "app.plane.so/acme". Empty as for GitHubPlaceId.
std::string PlanePlaceId(const std::string& planeUrl, const std::string& workspaceSlug);

/// The team as a place, "linear.app/acme/eng": two workspaces can have the same team key. `workspaceUrl` is the
/// address the issues of the workspace start with, "https://linear.app/acme/". Empty as for GitHubPlaceId.
std::string LinearPlaceId(const std::string& workspaceUrl, const std::string& teamKey);

} // namespace web_address
} // namespace smatchet
