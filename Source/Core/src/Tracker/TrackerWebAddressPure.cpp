#include "TrackerWebAddressPure.h"

#include "GitHubClientHelpers.h"
#include "HttpsAuthorityPure.h"
#include "StringUtil.h"

#include <algorithm>
#include <cstddef>
#include <string>

namespace smatchet {
namespace web_address {

namespace {

bool IsAlnum(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'); }

/// "/plane/v2" and the like, or empty. Every segment is a plain name, so the text has one reading.
bool IsPlainPath(const std::string& path) {
    std::size_t begin = 0;
    while (begin < path.size()) {
        if (path[begin] != '/') {
            return false;
        }
        const std::size_t end = std::min(path.find('/', begin + 1), path.size());
        const std::string segment = path.substr(begin + 1, end - begin - 1);
        if (segment.empty() || segment == "." || segment == ".." ||
            !std::all_of(segment.begin(), segment.end(),
                         [](char c) { return IsAlnum(c) || c == '-' || c == '_' || c == '.' || c == '~'; })) {
            return false;
        }
        begin = end;
    }
    return true;
}

} // namespace

std::string PlaceBase(const std::string& webBase) {
    const std::string address = TrimCopyAsciiWhitespace(webBase);
    const std::size_t scheme = address.find("://");
    if (scheme == std::string::npos) {
        return std::string();
    }
    const std::string schemeName = ToLowerAsciiCopy(address.substr(0, scheme));
    if (schemeName != "https" && schemeName != "http") {
        return std::string();
    }
    const std::size_t hostBegin = scheme + 3;
    const std::size_t hostEnd = std::min(address.find('/', hostBegin), address.size());
    std::string authority;
    // The strict grammar of a link's host. It ends a host at '?' and '#' too, which no configured address may have.
    if (!ParseHttpsAuthority("https://" + address.substr(hostBegin, hostEnd - hostBegin), authority) ||
        authority.size() != hostEnd - hostBegin) {
        return std::string();
    }
    std::string path = address.substr(hostEnd);
    while (!path.empty() && path.back() == '/') {
        path.pop_back();
    }
    return IsPlainPath(path) ? authority + path : std::string();
}

std::string GitHubResidencyWebHost(const std::string& host) {
    static const std::string kApiLabel = "api.";
    static const std::string kSuffix = ".ghe.com";
    std::string web = ToLowerAsciiCopy(host);
    if (web.compare(0, kApiLabel.size(), kApiLabel) == 0) {
        web.erase(0, kApiLabel.size());
    }
    if (web.size() <= kSuffix.size() || web.compare(web.size() - kSuffix.size(), kSuffix.size(), kSuffix) != 0 ||
        !std::all_of(web.begin(), web.end() - static_cast<std::ptrdiff_t>(kSuffix.size()),
                     [](char c) { return IsAlnum(c) || c == '-'; })) {
        return std::string();
    }
    return web;
}

std::string GitHubWebHost(const std::string& apiBaseUrl) {
    static const std::string kApiSuffix = "/api/v3";
    if (apiBaseUrl == "https://api.github.com") {
        return "https://github.com";
    }
    if (apiBaseUrl.compare(0, kHttpsLen, "https://") == 0) {
        const std::string residency = GitHubResidencyWebHost(apiBaseUrl.substr(kHttpsLen));
        if (!residency.empty()) {
            return "https://" + residency;
        }
    }
    if (apiBaseUrl.size() > kApiSuffix.size() &&
        apiBaseUrl.compare(apiBaseUrl.size() - kApiSuffix.size(), kApiSuffix.size(), kApiSuffix) == 0) {
        return apiBaseUrl.substr(0, apiBaseUrl.size() - kApiSuffix.size());
    }
    return apiBaseUrl;
}

std::string NormalizePlaneWebBase(const std::string& configured) {
    std::string base = TrimCopyIsspace(configured);
    while (!base.empty() && (base.back() == '/' || base.back() == '\\')) {
        base.pop_back();
    }
    const std::size_t scheme = base.find("://");
    if (scheme == std::string::npos) {
        return base;
    }
    const std::size_t hostBegin = scheme + 3;
    const std::string authority = base.substr(hostBegin, std::min(base.find('/', hostBegin), base.size()) - hostBegin);
    const std::size_t colon = authority.find(':');
    const std::string host = ToLowerAsciiCopy(authority.substr(0, colon));
    if (host != "api.plane.so" && host != "app.plane.so") {
        return base;
    }
    // The cloud serves its pages from one host, and any path in the setting is a page of the app.
    return base.substr(0, hostBegin) + "app.plane.so" +
           (colon == std::string::npos ? std::string() : authority.substr(colon));
}

std::string GitHubPlaceId(const std::string& apiBaseUrl, const std::string& owner, const std::string& repo) {
    // The address is typed by hand: another case of the host, or a slash at its end, is the same server.
    std::string api = TrimCopyAsciiWhitespace(apiBaseUrl);
    while (!api.empty() && api.back() == '/') {
        api.pop_back();
    }
    const std::string base = PlaceBase(api);
    const std::string host = base == "api.github.com" ? "github.com" : PlaceBase(GitHubWebHost(api));
    if (base.empty() || host.empty() || !github::IsGitHubNameSegment(owner) || !github::IsGitHubNameSegment(repo)) {
        return std::string();
    }
    return host + "/" + ToLowerAsciiCopy(owner) + "/" + ToLowerAsciiCopy(repo);
}

std::string PlanePlaceId(const std::string& planeUrl, const std::string& workspaceSlug) {
    const std::string base = PlaceBase(NormalizePlaneWebBase(planeUrl));
    const bool plainSlug =
        !workspaceSlug.empty() && std::all_of(workspaceSlug.begin(), workspaceSlug.end(),
                                              [](char c) { return IsAlnum(c) || c == '-' || c == '_'; });
    return base.empty() || !plainSlug ? std::string() : base + "/" + ToLowerAsciiCopy(workspaceSlug);
}

std::string LinearPlaceId(const std::string& workspaceUrl, const std::string& teamKey) {
    static const std::string kHost = "linear.app/";
    const std::string base = ToLowerAsciiCopy(PlaceBase(workspaceUrl));
    const bool oneWorkspace = base.compare(0, kHost.size(), kHost) == 0 && base.size() > kHost.size() &&
                              base.find('/', kHost.size()) == std::string::npos;
    const bool plainTeam =
        !teamKey.empty() && std::all_of(teamKey.begin(), teamKey.end(), [](char c) { return IsAlnum(c) || c == '_'; });
    return oneWorkspace && plainTeam ? base + "/" + ToLowerAsciiCopy(teamKey) : std::string();
}

} // namespace web_address
} // namespace smatchet
