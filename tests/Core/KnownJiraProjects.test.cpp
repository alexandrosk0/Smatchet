// KnownJiraProjects — which configured Jira site is known to have which project, for bare issue keys
// (work item 02, spec B6.3, design C10.3). Fakes only: the saved project list and the cached ticket ids are the
// two local sources, the live list is asked of one scripted connectivity and only for the active site.

#include "KnownJiraProjects.h"

#include "FakeLookupCache.h"
#include "FakeSyncCache.h"
#include "ITrackerConnectivity.h"
#include "LookupPayloadsPure.h"

#include <doctest/doctest.h>

#include <atomic>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

using smatchet::jira_links::SiteProjects;
using smatchet::known_projects::Job;
using smatchet::known_projects::Read;
using smatchet::known_projects::Request;
using smatchet::known_projects::SiteRef;

namespace {

const char* const kActiveKey = "Jira@acme.atlassian.net#aaaa";
const char* const kOtherKey = "Jira@other.atlassian.net#bbbb";

RemoteProject Project(const std::string& key) {
    RemoteProject p;
    p.id = "id-" + key;
    p.key = key;
    p.displayName = key + " project";
    return p;
}

class ScriptedConnectivity : public ITrackerConnectivity {
  public:
    std::string GetTrackerType() const override { return Type; }
    TrackerReachabilityProbeResult ProbeReachability(const TrackerConfig& /*cfg*/) override {
        return TrackerReachabilityProbeResult{TrackerReachabilityProbeKind::AuthenticatedReachable, ""};
    }
    ProjectListResult ListProjectsTyped() override {
        ++Calls;
        if (Throws) {
            throw std::runtime_error("listing exploded");
        }
        if (!Error.IsOk()) {
            return ProjectListResult::Err(Error);
        }
        return ProjectListResult::Ok(Projects);
    }

    std::string Type = "Jira";
    std::vector<RemoteProject> Projects;
    TrackerError Error;
    bool Throws = false;
    int Calls = 0;
};

class ThrowingLookupCache : public FakeLookupCache {
  public:
    bool TryGetLookup(const std::string&, const std::string&, const std::string&, LookupCacheRow&) override {
        throw std::runtime_error("disk read failed");
    }
};

class ThrowingTicketCache : public smatchet_tests::FakeSyncCache {
  public:
    std::vector<std::string> GetAllTicketIds(const std::string&) override { throw std::runtime_error("db gone"); }
};

/// A copy of a Job's fields (the Job itself holds atomics and cannot be returned).
struct Answer {
    bool Done = false;
    bool LiveAsked = false;
    bool Offline = false;
    bool ReadFailed = false;
    std::vector<SiteProjects> Sites;
};

struct Fixture {
    std::shared_ptr<FakeLookupCache> Lookups = std::make_shared<FakeLookupCache>();
    std::shared_ptr<smatchet_tests::FakeSyncCache> Tickets = std::make_shared<smatchet_tests::FakeSyncCache>();
    ScriptedConnectivity Live;
    Request Req;

    Fixture() {
        SiteRef active;
        active.Authority = "acme.atlassian.net";
        active.CacheBackendKey = kActiveKey;
        active.Active = true;
        SiteRef other;
        other.Authority = "other.atlassian.net";
        other.CacheBackendKey = kOtherKey;
        Req.Sites = {active, other};
        Req.Projects = {"BLOOP"};
        Req.Lookups = Lookups;
        Req.Tickets = Tickets;
    }

    void SaveList(const std::string& backendKey, const std::vector<RemoteProject>& projects) {
        Lookups->UpsertLookup(backendKey, smatchet::lookup::kProjectsKind, smatchet::lookup::kProjectsKey,
                              smatchet::lookup::SerializeProjects(projects));
    }
    void CacheTicket(const std::string& backendKey, const std::string& id) {
        CachedTicket t;
        t.id = id;
        Tickets->SaveTicket(backendKey, t);
    }
    void AllowLive() {
        Req.AllowLive = true;
        Req.LiveConnectivity = &Live;
    }
    Answer Run() {
        Job job;
        Read(Req, job);
        Answer answer;
        answer.Done = job.Done;
        answer.LiveAsked = job.LiveAsked;
        answer.Offline = job.Offline;
        answer.ReadFailed = job.ReadFailed;
        answer.Sites = job.Sites;
        return answer;
    }
};

std::vector<std::string> ProjectsOf(const Answer& job, const std::string& authority) {
    for (const SiteProjects& entry : job.Sites) {
        if (entry.Authority == authority) {
            return entry.Projects;
        }
    }
    return {"<no entry>"};
}

} // namespace

TEST_SUITE("KnownJiraProjects") {

    TEST_CASE("a project is known from the saved list, from a cached ticket, or not at all") {
        Fixture f;
        f.SaveList(kActiveKey, {Project("BLOOP"), Project("OTHER")});
        f.CacheTicket(kOtherKey, "BLOOP-12");
        const Answer job = f.Run();
        CHECK(job.Done);
        CHECK_FALSE(job.ReadFailed);
        CHECK_FALSE(job.LiveAsked);
        CHECK(ProjectsOf(job, "acme.atlassian.net") == std::vector<std::string>{"BLOOP"});
        CHECK(ProjectsOf(job, "other.atlassian.net") == std::vector<std::string>{"BLOOP"});

        Fixture none;
        none.CacheTicket(kActiveKey, "OTHER-1");
        const Answer miss = none.Run();
        CHECK(ProjectsOf(miss, "acme.atlassian.net").empty());
        CHECK(ProjectsOf(miss, "other.atlassian.net").empty());
    }

    TEST_CASE("only the asked-for projects come back, matched without regard to case") {
        Fixture f;
        f.Req.Projects = {"bloop", "ACME"};
        f.SaveList(kActiveKey, {Project("bloop"), Project("ZZZ"), Project("ACME")});
        const Answer job = f.Run();
        CHECK(ProjectsOf(job, "acme.atlassian.net") == std::vector<std::string>{"ACME", "BLOOP"});
    }

    TEST_CASE("a ticket id of another project, or one with no dash, never counts") {
        Fixture f;
        f.CacheTicket(kActiveKey, "BLOOPY-1");
        f.CacheTicket(kActiveKey, "XBLOOP-1");
        f.CacheTicket(kActiveKey, "BLOOP");
        f.CacheTicket(kActiveKey, "42");
        const Answer job = f.Run();
        CHECK(ProjectsOf(job, "acme.atlassian.net").empty());
    }

    TEST_CASE("an empty request asks nothing and still finishes") {
        Fixture f;
        f.Req.Projects.clear();
        f.AllowLive();
        const Answer job = f.Run();
        CHECK(job.Done);
        CHECK(job.Sites.empty());
        CHECK(f.Live.Calls == 0);

        Fixture noSites;
        noSites.Req.Sites.clear();
        const Answer none = noSites.Run();
        CHECK(none.Done);
        CHECK(none.Sites.empty());
    }

    TEST_CASE("the live list is asked only for the active site, online, when allowed and still unknown") {
        Fixture f;
        f.AllowLive();
        f.Live.Projects = {Project("BLOOP")};
        const Answer job = f.Run();
        CHECK(job.LiveAsked);
        CHECK(f.Live.Calls == 1);
        CHECK(ProjectsOf(job, "acme.atlassian.net") == std::vector<std::string>{"BLOOP"});
        CHECK(ProjectsOf(job, "other.atlassian.net").empty()); // never asked for the other site
        CHECK_FALSE(job.ReadFailed);
        // the list was saved for next time, as the picker's is
        LookupCacheRow row;
        CHECK(
            f.Lookups->TryGetLookup(kActiveKey, smatchet::lookup::kProjectsKind, smatchet::lookup::kProjectsKey, row));
    }

    TEST_CASE("the live list is not asked when local data already knows the project, offline, or when not allowed") {
        Fixture local;
        local.AllowLive();
        local.CacheTicket(kActiveKey, "BLOOP-1");
        const Answer known = local.Run();
        CHECK_FALSE(known.LiveAsked);
        CHECK(local.Live.Calls == 0);

        Fixture offline;
        offline.AllowLive();
        offline.Req.Offline = true;
        offline.Live.Projects = {Project("BLOOP")};
        const Answer off = offline.Run();
        CHECK(off.Offline);
        CHECK_FALSE(off.LiveAsked);
        CHECK(offline.Live.Calls == 0);
        CHECK(ProjectsOf(off, "acme.atlassian.net").empty());

        Fixture notAllowed;
        notAllowed.Req.LiveConnectivity = &notAllowed.Live; // present, but the text was prose
        notAllowed.Live.Projects = {Project("BLOOP")};
        const Answer prose = notAllowed.Run();
        CHECK_FALSE(prose.LiveAsked);
        CHECK(notAllowed.Live.Calls == 0);

        Fixture noConnectivity;
        noConnectivity.Req.AllowLive = true;
        const Answer none = noConnectivity.Run();
        CHECK(none.Done);
        CHECK_FALSE(none.LiveAsked);

        Fixture notJira;
        notJira.AllowLive();
        notJira.Live.Type = "GitHub";
        notJira.Live.Projects = {Project("BLOOP")};
        const Answer github = notJira.Run();
        CHECK_FALSE(github.LiveAsked);
        CHECK(notJira.Live.Calls == 0);
    }

    TEST_CASE("only one live list is in flight at a time") {
        Fixture f;
        f.AllowLive();
        f.Live.Projects = {Project("BLOOP")};
        f.Req.LiveInFlight = std::make_shared<std::atomic<bool>>(true); // another lookup is still asking
        const Answer busy = f.Run();
        CHECK_FALSE(busy.LiveAsked);
        CHECK(f.Live.Calls == 0);
        CHECK(busy.ReadFailed);            // a miss is then "could not be checked", not "no"
        CHECK(f.Req.LiveInFlight->load()); // it did not clear a flag it never set

        Fixture free;
        free.AllowLive();
        free.Live.Projects = {Project("BLOOP")};
        free.Req.LiveInFlight = std::make_shared<std::atomic<bool>>(false);
        const Answer asked = free.Run();
        CHECK(asked.LiveAsked);
        CHECK_FALSE(free.Req.LiveInFlight->load()); // released on the way out

        Fixture throws;
        throws.AllowLive();
        throws.Live.Throws = true;
        throws.Req.LiveInFlight = std::make_shared<std::atomic<bool>>(false);
        CHECK(throws.Run().ReadFailed);
        CHECK_FALSE(throws.Req.LiveInFlight->load()); // released after a throw too
    }

    TEST_CASE("the live list is skipped when the site changed after the request was built") {
        Fixture f;
        f.AllowLive();
        f.Live.Projects = {Project("BLOOP")};
        bool current = false;
        f.Req.LiveSiteCurrent = [&current] { return current; };
        const Answer moved = f.Run();
        CHECK_FALSE(moved.LiveAsked);
        CHECK(f.Live.Calls == 0);
        CHECK(moved.ReadFailed);
        current = true;
        const Answer still = f.Run();
        CHECK(still.LiveAsked);
        CHECK(f.Live.Calls == 1);
        CHECK_FALSE(still.ReadFailed);
    }

    TEST_CASE("a failed live list is an unchecked answer, even over a saved copy") {
        Fixture f;
        f.AllowLive();
        f.Live.Error = TrackerErrorTransport("down");
        const Answer failed = f.Run();
        CHECK(failed.LiveAsked);
        CHECK(failed.ReadFailed);
        CHECK(ProjectsOf(failed, "acme.atlassian.net").empty());

        Fixture saved;
        saved.AllowLive();
        saved.Live.Error = TrackerErrorTransport("down");
        saved.SaveList(kActiveKey, {Project("OTHER")}); // an older saved list that does not hold BLOOP
        const Answer fallback = saved.Run();
        CHECK(fallback.ReadFailed); // the stale copy is what step (a) read: it cannot say the live list lacked BLOOP
        CHECK(ProjectsOf(fallback, "acme.atlassian.net").empty());

        Fixture throws;
        throws.AllowLive();
        throws.Live.Throws = true;
        const Answer thrown = throws.Run();
        CHECK(thrown.Done);
        CHECK(thrown.ReadFailed);
    }

    TEST_CASE("a cache that throws is reported, never raised") {
        Fixture lookups;
        lookups.Req.Lookups = std::make_shared<ThrowingLookupCache>();
        const Answer a = lookups.Run();
        CHECK(a.Done);
        CHECK(a.ReadFailed);
        CHECK(a.Sites.size() == 2);

        Fixture tickets;
        tickets.Req.Tickets = std::make_shared<ThrowingTicketCache>();
        tickets.SaveList(kActiveKey, {Project("BLOOP")});
        const Answer b = tickets.Run();
        CHECK(b.Done);
        CHECK(b.ReadFailed);
        CHECK(ProjectsOf(b, "acme.atlassian.net") == std::vector<std::string>{"BLOOP"}); // what could be read is kept
    }

    TEST_CASE("a site with no authority, or no cache key, reads nothing") {
        Fixture f;
        f.Req.Sites[0].Authority.clear();
        f.Req.Sites[1].CacheBackendKey.clear();
        f.CacheTicket(kOtherKey, "BLOOP-1");
        const Answer job = f.Run();
        CHECK(job.Sites.size() == 1);
        CHECK(ProjectsOf(job, "other.atlassian.net").empty());
    }

} // TEST_SUITE
