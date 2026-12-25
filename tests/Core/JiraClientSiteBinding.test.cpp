// A Jira client belongs to the site it was built for (#2734). The user can switch the active Jira site while a write is
// still being sent, or while a worker is about to send it; both configurations a client can see then (the saved one
// and the one its caller passes) already name the new site, where the same issue key is another issue. Two loopback
// servers stand for the two sites, reached as "127.0.0.1" and "localhost": sites are told apart by host, never by
// port. The client comes from DefaultTrackerBackendFactory, as in the app.

#include <doctest/doctest.h>

#include "../support/FakeEditMetaDeps.h"
#include "../support/FakeLookupCache.h"
#include "../support/FakeTicketSyncDeps.h"
#include "../support/FakeTrackerClient.h"
#include "../support/JiraCatalogHttpFixture.h"
#include "../support/TestEnvGuard.h"

#include "CacheBackendKeyPure.h"
#include "ConfigManager.h"
#include "DefaultTrackerBackendFactory.h"
#include "ITrackerBackend.h"
#include "ITrackerBackendFactory.h"
#include "JiraBackendInstancesPure.h"
#include "LookupPayloadsPure.h"
#include "ProjectComponentsCacheService.h"
#include "ProjectListLookup.h"
#include "TicketSyncService.h"

#include <ghc/filesystem.hpp>
#include <nlohmann/json.hpp>

#include <chrono>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace {

const std::string kIssue = "/rest/api/3/issue/SMT-1";
const std::string kSearch = "/rest/api/3/search/jql";

/// One loopback Jira site: answers every request the writes under test make, and keeps the last credentials it saw.
class Site {
  public:
    Site() {
        ScriptPost("/rest/api/3/issue", nlohmann::json{{"key", "SMT-9"}});
        ScriptPost(kIssue + "/comment", nlohmann::json{{"id", "1"}});
        ScriptPost(kIssue + "/worklog", nlohmann::json{{"id", "1"}});
        ScriptPost(kIssue + "/watchers", nlohmann::json::object());
        ScriptPost(kIssue + "/transitions", nlohmann::json::object());
        ScriptPost("/rest/agile/1.0/sprint/7/issue", nlohmann::json::object());
        ScriptPost(kIssue + "/attachments", nlohmann::json::array({nlohmann::json{{"id", "5"}, {"filename", "a"}}}));
        Http.ScriptStatus(kIssue, 204, "PUT");
        Http.ScriptHandler("/rest/api/3/myself", [this](const httplib::Request& req) {
            KeepAuthorization(req);
            return nlohmann::json{{"accountId", "me"}};
        });
        Http.ScriptJson("/rest/api/3/field", nlohmann::json::array());
        Http.ScriptJson("/rest/api/3/attachment/meta", nlohmann::json{{"enabled", true}, {"uploadLimit", 1000000}});
        Http.ScriptJson(kIssue, nlohmann::json{{"fields", {{"attachment", nlohmann::json::array()}}}});
        Http.ScriptJson(kIssue + "/editmeta", nlohmann::json{{"fields", nlohmann::json::object()}});
        Http.ScriptJson(kIssue + "/comment", nlohmann::json{{"comments", nlohmann::json::array()}, {"total", 0}});
        Http.ScriptJson(kSearch, nlohmann::json{{"issues", nlohmann::json::array()}, {"isLast", true}});
        Http.ScriptJson(
            kIssue + "/transitions",
            nlohmann::json{
                {"transitions", nlohmann::json::array({nlohmann::json{
                                    {"id", "11"}, {"name", "Done"}, {"to", {{"id", "3"}, {"name", "Done"}}}}})}});
    }

    std::string Url(const std::string& host) const { return "http://" + host + ":" + std::to_string(Http.Port()); }
    int Count(const std::string& path) const { return Http.RequestCount(path); }
    std::string LastAuthorization() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return lastAuthorization_;
    }

    JiraCatalogHttpFixture Http;

  private:
    void ScriptPost(const std::string& path, const nlohmann::json& body) {
        Http.ScriptHandler(
            path,
            [this, body](const httplib::Request& req) {
                KeepAuthorization(req);
                return body;
            },
            "POST");
    }

    void KeepAuthorization(const httplib::Request& req) {
        std::lock_guard<std::mutex> lock(mutex_);
        lastAuthorization_ = req.get_header_value("Authorization");
    }

    mutable std::mutex mutex_;
    std::string lastAuthorization_;
};

/// Two configured sites, the first one active when the client is built.
struct TwoSites {
    smatchet_tests::TestEnvGuard Env;
    Site Old;
    Site New;
    std::unique_ptr<ITrackerBackend> Client;

    TwoSites() {
        TrackerConfig cfg = ConfigManager::Load();
        cfg.TrackerType = "Jira";
        cfg.Domain = Old.Url("127.0.0.1");
        cfg.Email = "old@test.invalid";
        cfg.ApiToken = "old-token";
        cfg.JiraBackends.clear();
        smatchet::jira_backends::EnsureHydrated(cfg);
        JiraBackendInstance extra;
        extra.Domain = New.Url("localhost");
        extra.Email = "new@test.invalid";
        extra.ApiToken = "new-token";
        REQUIRE(smatchet::jira_backends::AddExtra(cfg, extra));
        ConfigManager::Save(cfg);
        const TrackerConfig saved = ConfigManager::Load();
        REQUIRE(saved.Domain == Old.Url("127.0.0.1"));
        Client = DefaultTrackerBackendFactory().Create("Jira", saved);
        REQUIRE(Client);
    }

    /// The user switches the active site; the configuration every caller now loads.
    TrackerConfig Switch() {
        TrackerConfig cfg = ConfigManager::Load();
        REQUIRE(smatchet::jira_backends::SelectActive(cfg, New.Url("localhost")));
        ConfigManager::Save(cfg);
        const TrackerConfig live = ConfigManager::Load();
        REQUIRE(live.Domain == New.Url("localhost"));
        return live;
    }

    /// The user removes the site the client was built for; the other one is the only site left.
    TrackerConfig RemoveOld() {
        TrackerConfig cfg = ConfigManager::Load();
        cfg.Domain = New.Url("localhost");
        cfg.JiraBackends.clear();
        cfg.ActiveJiraDomain.clear();
        ConfigManager::Save(cfg);
        const TrackerConfig live = ConfigManager::Load();
        REQUIRE(live.Domain == New.Url("localhost"));
        return live;
    }
};

std::string WriteUploadFile(const smatchet_tests::TestEnvGuard& env) {
    const std::string path = env.DirWithSep() + "a.txt";
    ghc::filesystem::ofstream out(ghc::filesystem::u8path(path), std::ios::binary);
    out << "bytes";
    return path;
}

} // namespace

TEST_CASE("#2734: a write sent after the active Jira site switched reaches the site its client was built for" *
          doctest::test_suite("[high-risk]")) {
    TwoSites sites;
    const TrackerConfig live = sites.Switch();
    ITrackerIssueMutations* const mutations = sites.Client->Mutations();
    ITrackerCollaboration* const collab = sites.Client->Collaboration();
    REQUIRE(mutations != nullptr);
    REQUIRE(collab != nullptr);

    std::string path;
    SUBCASE("field update") {
        path = kIssue;
        CHECK(mutations->UpdateIssueFields("SMT-1", nlohmann::json{{"summary", "s"}}).IsOk());
    }
    SUBCASE("status transition") {
        path = kIssue + "/transitions";
        CHECK(mutations->UpdateIssueFields("SMT-1", nlohmann::json{{"status", {{"id", "3"}}}}).IsOk());
    }
    SUBCASE("create") {
        path = "/rest/api/3/issue";
        CHECK(mutations->CreateIssue(nlohmann::json{{"summary", "s"}}).has_value());
    }
    SUBCASE("sprint") {
        path = "/rest/agile/1.0/sprint/7/issue";
        CHECK(mutations->AddIssueToSprint("SMT-1", "7").IsOk());
    }
    SUBCASE("attachment upload") {
        path = kIssue + "/attachments";
        CHECK(mutations->UploadIssueAttachment("SMT-1", WriteUploadFile(sites.Env)).has_value());
        CHECK(sites.New.Count("/rest/api/3/attachment/meta") == 0);
    }
    SUBCASE("attachments of a create") {
        path = kIssue + "/attachments";
        const auto attached = mutations->AttachFilesToIssue("SMT-1", {WriteUploadFile(sites.Env)});
        REQUIRE(attached.has_value());
        CHECK(attached.value().empty());
    }
    SUBCASE("comment, with the caller's configuration on the new site") {
        path = kIssue + "/comment";
        CHECK(collab->AddIssueCommentPlain(live, "SMT-1", "text").IsOk());
    }
    SUBCASE("worklog, with the caller's configuration on the new site") {
        path = kIssue + "/worklog";
        CHECK(collab->AddWorklog(live, "SMT-1", "1h", "", "auto", "", "2026-01-02T03:04:05.000+0000").IsOk());
    }
    SUBCASE("watch, with the caller's configuration on the new site") {
        path = kIssue + "/watchers";
        CHECK(collab->AddIssueWatcher(live, "SMT-1").IsOk());
        CHECK(sites.New.Count("/rest/api/3/myself") == 0);
    }
    CHECK(sites.Old.Count(path) > 0);
    CHECK(sites.New.Count(path) == 0);
}

TEST_CASE("#2734: a write kept on its site uses that site's credentials, never the active site's") {
    TwoSites sites;
    const TrackerConfig live = sites.Switch();
    REQUIRE(sites.Client->Collaboration()->AddIssueCommentPlain(live, "SMT-1", "text").IsOk());
    const std::string kept = sites.Old.LastAuthorization();
    REQUIRE_FALSE(kept.empty());

    // A client built after the switch sends to the new site with the new site's own credentials.
    const std::unique_ptr<ITrackerBackend> fresh = DefaultTrackerBackendFactory().Create("Jira", live);
    REQUIRE(fresh->Collaboration()->AddIssueCommentPlain(live, "SMT-1", "text").IsOk());
    CHECK(sites.New.Count(kIssue + "/comment") == 1);
    CHECK(sites.Old.Count(kIssue + "/comment") == 1);
    CHECK_FALSE(sites.New.LastAuthorization().empty());
    CHECK(sites.New.LastAuthorization() != kept);
}

TEST_CASE("#2734: the reads that decide a write follow the client's site too") {
    TwoSites sites;
    const TrackerConfig live = sites.Switch();
    std::string path;
    SUBCASE("comments, matched before a comment is resent") {
        path = kIssue + "/comment";
        CHECK(sites.Client->Collaboration()->FetchIssueComments("SMT-1").has_value());
    }
    SUBCASE("attachment list, matched before a file is resent") {
        path = kIssue;
        CHECK(sites.Client->Mutations()->ListIssueAttachments("SMT-1").has_value());
    }
    SUBCASE("editmeta") {
        path = kIssue + "/editmeta";
        CHECK(sites.Client->FieldCatalog()->FetchIssueEditMeta(live, "SMT-1").has_value());
    }
    SUBCASE("transitions") {
        path = kIssue + "/transitions";
        CHECK(sites.Client->FieldCatalog()->FetchIssueTransitions(live, "SMT-1").has_value());
    }
    SUBCASE("issues by key, read for a queued edit's conflict check") {
        path = kSearch;
        CHECK(sites.Client->Reader().FetchIssuesForKeys(live, {"SMT-1"}, ViewsStore()).has_value());
    }
    CHECK(sites.Old.Count(path) == 1);
    CHECK(sites.New.Count(path) == 0);
}

TEST_CASE("#2734: a write whose site was removed from the configuration is not sent anywhere") {
    TwoSites sites;
    const TrackerConfig live = sites.RemoveOld();

    TrackerError err;
    std::string path;
    SUBCASE("field update") {
        path = kIssue;
        err = sites.Client->Mutations()->UpdateIssueFields("SMT-1", nlohmann::json{{"summary", "s"}});
    }
    SUBCASE("sprint keeps its error kind") {
        path = "/rest/agile/1.0/sprint/7/issue";
        err = sites.Client->Mutations()->AddIssueToSprint("SMT-1", "7");
    }
    SUBCASE("create") {
        path = "/rest/api/3/issue";
        const auto created = sites.Client->Mutations()->CreateIssue(nlohmann::json{{"summary", "s"}});
        REQUIRE_FALSE(created.has_value());
        err = created.error();
    }
    SUBCASE("comment") {
        path = kIssue + "/comment";
        err = sites.Client->Collaboration()->AddIssueCommentPlain(live, "SMT-1", "text");
    }
    // Retryable and provably unsent: the write waits in the offline queue under its own site's key.
    CHECK(err.Kind == TrackerErrorKind::Transport);
    CHECK(err.RequestNotSent);
    CHECK(sites.Old.Count(path) == 0);
    CHECK(sites.New.Count(path) == 0);
}

TEST_CASE("#2734: a client built before any site was configured follows the configuration") {
    smatchet_tests::TestEnvGuard env;
    const std::unique_ptr<ITrackerBackend> client = DefaultTrackerBackendFactory().Create("Jira", TrackerConfig());
    Site site;
    TrackerConfig cfg = site.Http.Config();
    ConfigManager::Save(cfg);
    CHECK(client->Mutations()->UpdateIssueFields("SMT-1", nlohmann::json{{"summary", "s"}}).IsOk());
    CHECK(site.Count(kIssue) == 1);
}

namespace {

template <typename T> TrackerError ErrorOf(const Result<T, TrackerError>& result) {
    return result.has_value() ? TrackerError::Ok() : result.error();
}

/// One read of the Jira client: what it requests, and the call, made with the caller's configuration. A path the
/// loopback site does not script answers 404, which is still a counted request.
struct SiteRead {
    const char* Name;
    std::string Path;
    std::function<TrackerError(ITrackerBackend&, const TrackerConfig&)> Call;
};

std::vector<SiteRead> SearchReads() {
    const auto never = []() { return false; };
    std::vector<SiteRead> reads;
    reads.push_back(
        {"full sync", kSearch, [never](ITrackerBackend& client, const TrackerConfig& cfg) {
             const ViewsStore views;
             return client.Reader().FetchIssuesStreamed([](std::vector<CachedTicket>&&) {}, never, &cfg, &views).Error;
         }});
    reads.push_back(
        {"full sync with the saved configuration", kSearch, [never](ITrackerBackend& client, const TrackerConfig&) {
             const ViewsStore views;
             return client.Reader()
                 .FetchIssuesStreamed([](std::vector<CachedTicket>&&) {}, never, nullptr, &views)
                 .Error;
         }});
    reads.push_back({"children", kSearch, [](ITrackerBackend& client, const TrackerConfig& cfg) {
                         return ErrorOf(client.Reader().FetchChildrenOfKeys(cfg, {"SMT-1"}, ViewsStore()));
                     }});
    reads.push_back({"changed since", kSearch, [](ITrackerBackend& client, const TrackerConfig& cfg) {
                         return ErrorOf(
                             client.Reader().FetchIssuesChangedSince(cfg, ViewsStore(), std::chrono::minutes(5), {}));
                     }});
    reads.push_back({"view roster", kSearch, [never](ITrackerBackend& client, const TrackerConfig& cfg) {
                         return ErrorOf(client.Reader().FetchViewRoster(cfg, ViewsStore(), never));
                     }});
    reads.push_back({"roster for keys", kSearch, [never](ITrackerBackend& client, const TrackerConfig& cfg) {
                         return ErrorOf(client.Reader().FetchRosterForKeys(cfg, {"SMT-1"}, never));
                     }});
    reads.push_back({"child roster", kSearch, [never](ITrackerBackend& client, const TrackerConfig& cfg) {
                         return ErrorOf(client.Reader().FetchChildRosterOfKeys(cfg, {"SMT-1"}, never));
                     }});
    reads.push_back({"keys of a view", kSearch, [](ITrackerBackend& client, const TrackerConfig& cfg) {
                         return ErrorOf(client.Reader().FetchIssueKeysForView(cfg, ViewsStore()));
                     }});
    reads.push_back({"field changes", kSearch, [never](ITrackerBackend& client, const TrackerConfig& cfg) {
                         return ErrorOf(client.Reader().FetchIssueFieldChanges(cfg, {"SMT-1"}, never));
                     }});
    reads.push_back({"issue exists", kIssue, [](ITrackerBackend& client, const TrackerConfig& cfg) {
                         return ErrorOf(client.Reader().ProbeIssueExists(cfg, "SMT-1"));
                     }});
    reads.push_back({"user activity", kSearch, [](ITrackerBackend& client, const TrackerConfig& cfg) {
                         TrackerActivityProgress progress;
                         return ErrorOf(client.Activity()->FetchUserActivity(cfg, "acct", "2026-01-01", "2026-01-02",
                                                                             "SMT", progress));
                     }});
    return reads;
}

std::vector<SiteRead> PeopleAndCatalogReads() {
    std::vector<SiteRead> reads;
    reads.push_back({"watchers", kIssue + "/watchers", [](ITrackerBackend& client, const TrackerConfig& cfg) {
                         return ErrorOf(client.Collaboration()->FetchIssueWatchers(cfg, "SMT-1"));
                     }});
    reads.push_back({"votes", kIssue + "/votes", [](ITrackerBackend& client, const TrackerConfig& cfg) {
                         return ErrorOf(client.Collaboration()->FetchIssueVotes(cfg, "SMT-1"));
                     }});
    reads.push_back({"people search", "/rest/api/3/user/search", [](ITrackerBackend& client, const TrackerConfig& cfg) {
                         return ErrorOf(client.Collaboration()->SearchUsersByQuery(cfg, "ann"));
                     }});
    reads.push_back({"people by id", "/rest/api/3/user/bulk", [](ITrackerBackend& client, const TrackerConfig& cfg) {
                         return ErrorOf(client.Collaboration()->FetchUsersByAccountIds(cfg, {"acct"}));
                     }});
    reads.push_back({"groups of a user", "/rest/api/3/user", [](ITrackerBackend& client, const TrackerConfig& cfg) {
                         return ErrorOf(client.Activity()->FetchUserGroupNames(cfg, "acct"));
                     }});
    reads.push_back(
        {"group members", "/rest/api/3/group/member", [](ITrackerBackend& client, const TrackerConfig& cfg) {
             return ErrorOf(client.Activity()->FetchGroupMembers(cfg, "team"));
         }});
    reads.push_back({"field catalog", "/rest/api/3/field", [](ITrackerBackend& client, const TrackerConfig& cfg) {
                         return ErrorOf(client.FieldCatalog()->FetchFieldCatalog(cfg, ""));
                     }});
    reads.push_back({"people of the field catalog", "/rest/api/3/users/search",
                     [](ITrackerBackend& client, const TrackerConfig& cfg) {
                         return ErrorOf(client.FieldCatalog()->FetchFieldCatalog(cfg, ""));
                     }});
    reads.push_back({"project components", "/rest/api/3/project/SMT/component",
                     [](ITrackerBackend& client, const TrackerConfig& cfg) {
                         return ErrorOf(client.FieldCatalog()->FetchProjectComponents(cfg, "SMT"));
                     }});
    reads.push_back({"project list", "/rest/api/3/project", [](ITrackerBackend& client, const TrackerConfig&) {
                         return ErrorOf(client.Connectivity().ListProjectsTyped());
                     }});
    return reads;
}

std::vector<SiteRead> AllSiteReads() {
    std::vector<SiteRead> reads = SearchReads();
    const std::vector<SiteRead> more = PeopleAndCatalogReads();
    reads.insert(reads.end(), more.begin(), more.end());
    return reads;
}

nlohmann::json ProjectNamed(const std::string& key) {
    return nlohmann::json::array({nlohmann::json{{"id", "1"}, {"key", key}, {"name", key}}});
}

} // namespace

TEST_CASE("#2445: a read made after the active Jira site switched stays on the site its client was built for") {
    TwoSites sites;
    const TrackerConfig live = sites.Switch();
    for (const SiteRead& read : AllSiteReads()) {
        CAPTURE(read.Name);
        const int oldBefore = sites.Old.Count(read.Path);
        const int newBefore = sites.New.Count(read.Path);
        read.Call(*sites.Client, live);
        CHECK(sites.Old.Count(read.Path) > oldBefore);
        CHECK(sites.New.Count(read.Path) == newBefore);
    }
}

TEST_CASE("#2445: a read whose site was removed from the configuration is not sent anywhere") {
    TwoSites sites;
    const TrackerConfig live = sites.RemoveOld();
    for (const SiteRead& read : AllSiteReads()) {
        CAPTURE(read.Name);
        const TrackerError err = read.Call(*sites.Client, live);
        // Retryable, so what is cached for the site stays.
        CHECK(err.Kind == TrackerErrorKind::Transport);
        CHECK(err.RequestNotSent);
        CHECK(sites.Old.Count(read.Path) == 0);
        CHECK(sites.New.Count(read.Path) == 0);
    }
}

TEST_CASE("#2445: a read without a token is not sent") {
    TwoSites sites;
    TrackerConfig edited = ConfigManager::Load();
    edited.ApiToken.clear();
    ConfigManager::Save(edited); // two of the reads take the saved configuration
    const TrackerConfig cfg = ConfigManager::Load();
    REQUIRE(cfg.ApiToken.empty());
    REQUIRE(cfg.Domain == sites.Old.Url("127.0.0.1"));
    for (const SiteRead& read : AllSiteReads()) {
        CAPTURE(read.Name);
        CHECK_FALSE(read.Call(*sites.Client, cfg).IsOk());
        CHECK(sites.Old.Count(read.Path) == 0);
        CHECK(sites.New.Count(read.Path) == 0);
    }
    CHECK(sites.Client->Reader().FetchIssueFieldChanges(cfg, {"SMT-1"}, []() { return false; }).error().Kind ==
          TrackerErrorKind::Auth);
}

TEST_CASE("#2445: the reachability probe asks the client's own site, with that site's credentials") {
    const std::string path = "/rest/api/3/myself";
    TwoSites sites;
    SUBCASE("after a switch") {
        const TrackerConfig live = sites.Switch();
        CHECK(sites.Client->Connectivity().ProbeReachability(live).Kind ==
              TrackerReachabilityProbeKind::AuthenticatedReachable);
        CHECK(sites.Old.Count(path) == 1);
        CHECK(sites.New.Count(path) == 0);

        const std::unique_ptr<ITrackerBackend> fresh = DefaultTrackerBackendFactory().Create("Jira", live);
        fresh->Connectivity().ProbeReachability(live);
        CHECK(sites.New.Count(path) == 1);
        REQUIRE_FALSE(sites.Old.LastAuthorization().empty());
        CHECK(sites.Old.LastAuthorization() != sites.New.LastAuthorization());
    }
    SUBCASE("a removed site is a settings problem, not an outage") {
        const TrackerReachabilityProbeResult probe = sites.Client->Connectivity().ProbeReachability(sites.RemoveOld());
        CHECK(probe.Kind == TrackerReachabilityProbeKind::ReachableAuthOrConfigError);
        CHECK_FALSE(probe.Diagnostic.empty());
        CHECK(sites.Old.Count(path) + sites.New.Count(path) == 0);
    }
}

TEST_CASE("#2445: a browse link names the client's own site, or nothing once that site is removed") {
    TwoSites sites;
    const ITrackerIssueReader& reader = sites.Client->Reader();
    const std::string expected = sites.Old.Url("127.0.0.1") + "/browse/SMT-1";
    CHECK(reader.BuildBrowseUrl(ConfigManager::Load(), "SMT-1") == expected);
    CHECK(reader.BuildBrowseUrl(sites.Switch(), "SMT-1") == expected);
    CHECK(reader.BuildBrowseUrl(sites.RemoveOld(), "SMT-1").empty());
}

TEST_CASE("#2445: the project list saved under the client's site comes from that site") {
    TwoSites sites;
    sites.Old.Http.ScriptJson("/rest/api/3/project", ProjectNamed("OLD"));
    sites.New.Http.ScriptJson("/rest/api/3/project", ProjectNamed("NEW"));
    const std::string key = smatchet::cache_keys::ActiveJiraSiteCacheKey(ConfigManager::Load());
    sites.Switch();
    const std::shared_ptr<FakeLookupCache> store = std::make_shared<FakeLookupCache>();
    const smatchet::projects::ProjectListOutcome online =
        smatchet::projects::LoadProjectList(sites.Client->Connectivity(), store, key, /*offline=*/false);
    REQUIRE_FALSE(online.Failed);
    const smatchet::projects::ProjectListOutcome saved =
        smatchet::projects::LoadProjectList(sites.Client->Connectivity(), store, key, /*offline=*/true);
    REQUIRE(saved.Projects.size() == 1u);
    CHECK(saved.Projects[0].key == "OLD");
}

TEST_CASE("#2445: the project components saved under the client's site come from that site") {
    TwoSites sites;
    const std::string path = "/rest/api/3/project/SMT/component";
    const auto componentNamed = [](const std::string& name) {
        return nlohmann::json{{"values", {{{"id", "1"}, {"name", name}}}}, {"isLast", true}};
    };
    sites.Old.Http.ScriptJson(path, componentNamed("Old-site part"));
    sites.New.Http.ScriptJson(path, componentNamed("New-site part"));
    const std::string key = smatchet::cache_keys::ActiveJiraSiteCacheKey(ConfigManager::Load());
    sites.Switch();
    const std::shared_ptr<FakeLookupCache> store = std::make_shared<FakeLookupCache>();
    smatchet_tests::FakeEditMetaDeps deps;
    deps.BackendImpl = std::shared_ptr<ITrackerBackend>(std::move(sites.Client));
    deps.LookupCacheImpl = store;
    deps.CacheBackendKeyImpl = key;
    ProjectComponentsCacheService service(deps);
    service.EnsureComponentsLoaded("SMT");
    const std::vector<LookupCacheRow> rows = store->LoadLookups(key, smatchet::lookup::kProjectComponentsKind);
    REQUIRE(rows.size() == 1u);
    CHECK(rows[0].PayloadJson.find("Old-site part") != std::string::npos);
}

namespace {

class CountingFactory : public ITrackerBackendFactory {
  public:
    int Creates = 0;
    std::unique_ptr<ITrackerBackend> Create(const std::string& trackerType, const TrackerConfig& /*cfg*/) override {
        ++Creates;
        return std::unique_ptr<ITrackerBackend>(new smatchet_tests::FakeTrackerClient(trackerType));
    }
};

} // namespace

TEST_CASE("#2734: a site switch before the first sync replaces the startup client, which is bound to the old site") {
    smatchet_tests::TestEnvGuard env;
    smatchet_tests::FakeTicketSyncDeps deps;
    std::unique_ptr<CountingFactory> owned = std::make_unique<CountingFactory>();
    CountingFactory* const factory = owned.get();
    deps.Factory = std::move(owned);
    deps.SetBackend(std::make_unique<smatchet_tests::FakeTrackerClient>("Jira"));
    TicketSyncService svc(deps);

    TrackerConfig cfg;
    cfg.TrackerType = "Jira";
    cfg.Domain = "first.atlassian.net";
    svc.NoteInstalledBackendKey(smatchet::cache_keys::TrackerCacheBackendKey(cfg));
    const ViewsStore views;
    int expected = 0;
    SUBCASE("same site: the startup client stays") {}
    SUBCASE("another site: a new client") {
        cfg.Domain = "second.atlassian.net";
        expected = 1;
    }
    svc.SyncWithBackend(&cfg, &views);
    CHECK(factory->Creates == expected);
    svc.CancelAndJoinActiveStreamingSync();
}
