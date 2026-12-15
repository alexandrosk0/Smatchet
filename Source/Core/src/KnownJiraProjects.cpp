#include "KnownJiraProjects.h"

#include "ILookupCache.h"
#include "ITrackerConnectivity.h"
#include "Logger.h"
#include "LookupPayloadsPure.h"
#include "Persistence/ISyncCache.h"
#include "ProjectListLookup.h"
#include "StringUtil.h"

#include <algorithm>
#include <exception>
#include <set>

namespace smatchet {
namespace known_projects {

namespace {

using ProjectSet = std::set<std::string>;

/// Adds `project` (upper-cased) to `found` when it was asked for.
void NoteProject(const std::string& project, const ProjectSet& asked, ProjectSet& found) {
    const std::string upper = ToUpperAsciiCopy(project);
    if (asked.count(upper) != 0) {
        found.insert(upper);
    }
}

/// The project part of a cached ticket id ("BLOOP" for "BLOOP-12"); an id with no dash names no project.
void NoteTicketId(const std::string& id, const ProjectSet& asked, ProjectSet& found) {
    const std::size_t dash = id.find('-');
    if (dash != std::string::npos) {
        NoteProject(id.substr(0, dash), asked, found);
    }
}

/// (a) The project list the picker last saved for the site. False when the read failed.
bool ReadSavedList(const std::shared_ptr<ILookupCache>& lookups, const std::string& backendKey, const ProjectSet& asked,
                   ProjectSet& found) {
    if (!lookups || backendKey.empty()) {
        return true;
    }
    try {
        LookupCacheRow row;
        std::vector<RemoteProject> projects;
        if (lookups->TryGetLookup(backendKey, lookup::kProjectsKind, lookup::kProjectsKey, row) &&
            lookup::ParseProjects(row.PayloadJson, projects)) {
            for (const RemoteProject& project : projects) {
                NoteProject(project.key, asked, found);
            }
        }
        return true;
    } catch (const std::exception& ex) {
        LOG_WARN("KnownJiraProjects: reading the saved project list failed: %s", ex.what());
    } catch (...) { // catch-all-ok: logged; the site is reported as unchecked
        LOG_WARN("KnownJiraProjects: reading the saved project list failed (unknown exception)");
    }
    return false;
}

/// (b) The project part of every ticket id cached for the site. False when the read failed.
bool ReadCachedTicketProjects(const std::shared_ptr<ISyncCache>& tickets, const std::string& backendKey,
                              const ProjectSet& asked, ProjectSet& found) {
    if (!tickets || backendKey.empty() || found.size() == asked.size()) {
        return true;
    }
    try {
        const std::vector<std::string> ids = tickets->GetAllTicketIds(backendKey);
        for (const std::string& id : ids) {
            NoteTicketId(id, asked, found);
            if (found.size() == asked.size()) {
                break;
            }
        }
        return true;
    } catch (const std::exception& ex) {
        LOG_WARN("KnownJiraProjects: reading the cached ticket ids failed: %s", ex.what());
    } catch (...) { // catch-all-ok: logged; the site is reported as unchecked
        LOG_WARN("KnownJiraProjects: reading the cached ticket ids failed (unknown exception)");
    }
    return false;
}

/// Clears the single-flight flag on every exit of the live list, a throw included. Only built after the flag was set.
struct FlightRelease {
    std::atomic<bool>* Flag;
    ~FlightRelease() {
        if (Flag != nullptr) {
            Flag->store(false, std::memory_order_release);
        }
    }
};

/// (c) The active site's live project list, through the picker's own call (it saves the list). False on any failure:
/// the saved copy `LoadProjectList` falls back to is the one step (a) already read, so it cannot answer what the live
/// ask was made to learn.
bool AskLiveList(const Request& request, const SiteRef& site, const ProjectSet& asked, ProjectSet& found, Job& job) {
    if (request.LiveSiteCurrent && !request.LiveSiteCurrent()) {
        LOG_DEBUG("KnownJiraProjects: the active site changed since the lookup was built; no live project list");
        return false;
    }
    if (request.LiveInFlight && request.LiveInFlight->exchange(true, std::memory_order_acq_rel)) {
        LOG_DEBUG("KnownJiraProjects: another live project list is still being asked; not asking again");
        return false;
    }
    const FlightRelease release{request.LiveInFlight.get()};
    job.LiveAsked.store(true, std::memory_order_release);
    const projects::ProjectListOutcome outcome = projects::LoadProjectList(
        *request.LiveConnectivity, request.Lookups, site.CacheBackendKey, request.Offline, request.LookupTtlSec);
    for (const RemoteProject& project : outcome.Projects) {
        NoteProject(project.key, asked, found);
    }
    return !outcome.Failed;
}

bool ShouldAskLive(const Request& request, const SiteRef& site, const ProjectSet& asked, const ProjectSet& found) {
    return request.AllowLive && !request.Offline && request.LiveConnectivity != nullptr && site.Active &&
           found.size() < asked.size() && request.LiveConnectivity->GetTrackerType() == "Jira";
}

void ReadSite(const Request& request, const SiteRef& site, const ProjectSet& asked, Job& job) {
    ProjectSet found;
    bool ok = ReadSavedList(request.Lookups, site.CacheBackendKey, asked, found);
    ok = ReadCachedTicketProjects(request.Tickets, site.CacheBackendKey, asked, found) && ok;
    if (ShouldAskLive(request, site, asked, found)) {
        try {
            ok = AskLiveList(request, site, asked, found, job) && ok;
        } catch (const std::exception& ex) {
            LOG_WARN("KnownJiraProjects: the live project list failed: %s", ex.what());
            ok = false;
        } catch (...) { // catch-all-ok: logged; the site is reported as unchecked
            LOG_WARN("KnownJiraProjects: the live project list failed (unknown exception)");
            ok = false;
        }
    }
    if (!ok) {
        job.ReadFailed = true;
    }
    jira_links::SiteProjects entry;
    entry.Authority = site.Authority;
    entry.Projects.assign(found.begin(), found.end());
    job.Sites.push_back(std::move(entry));
}

} // namespace

void Read(const Request& request, Job& job) {
    job.Offline = request.Offline;
    try {
        ProjectSet asked;
        for (const std::string& project : request.Projects) {
            asked.insert(ToUpperAsciiCopy(project));
        }
        if (!asked.empty()) {
            for (const SiteRef& site : request.Sites) {
                if (!site.Authority.empty()) {
                    ReadSite(request, site, asked, job);
                }
            }
        }
    } catch (const std::exception& ex) {
        LOG_WARN("KnownJiraProjects: the lookup failed: %s", ex.what());
        job.ReadFailed = true;
    } catch (...) { // catch-all-ok: logged; the gesture reports the lookup as unchecked
        LOG_WARN("KnownJiraProjects: the lookup failed (unknown exception)");
        job.ReadFailed = true;
    }
    job.Done.store(true, std::memory_order_release);
}

} // namespace known_projects
} // namespace smatchet
