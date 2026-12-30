// A Jira client belongs to the site it was built for (#2734). The user can switch the active Jira site while a write is
// still being sent, or while a worker is about to send it; both configurations a client can see then (the saved one
// and the one its caller passes) already name the new site, where the same issue key is another issue. Two loopback
// servers stand for the two sites, reached as "127.0.0.1" and "localhost": sites are told apart by host, never by
// port. The client comes from DefaultTrackerBackendFactory, as in the app.

#include <doctest/doctest.h>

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
#include "TicketSyncService.h"

#include <ghc/filesystem.hpp>
#include <nlohmann/json.hpp>

#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace {

const std::string kIssue = "/rest/api/3/issue/SMT-1";
const std::string kSearch = "/rest/api/3/search/jql";
const std::string kBulkFetch = "/rest/api/3/issue/bulkfetch";
const std::string kBulkWrite = "/rest/api/3/bulk/issues/fields";
const std::string kBulkTask = "/rest/api/3/bulk/queue/77";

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
        Http.ScriptHandler(
            kBulkFetch,
            [this](const httplib::Request&) {
                if (OnBulkFetch) {
                    OnBulkFetch();
                }
                const nlohmann::json issue = {{"id", "10001"}, {"key", "SMT-1"}, {"fields", nlohmann::json::object()}};
                return nlohmann::json{{"issues", nlohmann::json::array({issue})}};
            },
            "POST");
        ScriptPost(kBulkWrite, nlohmann::json{{"taskId", "77"}});
        Http.ScriptJson(kBulkTask, nlohmann::json{{"status", "COMPLETE"},
                                                  {"processedAccessibleIssues", nlohmann::json::array({10001})}});
        Http.ScriptStatus(kIssue, 204, "PUT");
        Http.ScriptJson("/rest/api/3/myself", nlohmann::json{{"accountId", "me"}});
        Http.ScriptJson("/rest/api/3/attachment/meta", nlohmann::json{{"enabled", true}, {"uploadLimit", 1000000}});
        Http.ScriptJson(kIssue,
                        nlohmann::json{{"key", "SMT-1"}, {"fields", {{"attachment", nlohmann::json::array()}}}});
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

    std::function<void()> OnBulkFetch; ///< runs while the ids for a bulk edit are read
    JiraCatalogHttpFixture Http;

  private:
    void ScriptPost(const std::string& path, const nlohmann::json& body) {
        Http.ScriptHandler(
            path,
            [this, body](const httplib::Request& req) {
                std::lock_guard<std::mutex> lock(mutex_);
                lastAuthorization_ = req.get_header_value("Authorization");
                return body;
            },
            "POST");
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
};

/// One value for many issues, sent as one request.
std::vector<TrackerBulkRowResult> BulkAssign(ITrackerBackend& client) {
    TrackerField field;
    field.Id = "assignee";
    field.Type = "user";
    field.IsUserType = true;
    field.Family = TrackerFieldFamily::UserSingle;
    return client.Mutations()->BulkUpdateField(field, {"alice"}, {{"assignee", {{"accountId", "alice"}}}}, {"SMT-1"},
                                               nullptr);
}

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
    SUBCASE("bulk edit") {
        path = kBulkWrite;
        const std::vector<TrackerBulkRowResult> rows = BulkAssign(*sites.Client);
        REQUIRE(rows.size() == 1);
        CHECK(rows[0].State == TrackerBulkRowState::Applied);
        CHECK(sites.New.Count(kBulkFetch) == 0);
        CHECK(sites.New.Count(kBulkTask) == 0);
    }
    CHECK(sites.Old.Count(path) > 0);
    CHECK(sites.New.Count(path) == 0);
}

TEST_CASE("#2734: a bulk edit keeps one site and account when the active site switches between its requests" *
          doctest::test_suite("[high-risk]")) {
    TwoSites sites;
    sites.Old.OnBulkFetch = [&sites]() { sites.Switch(); };
    const std::vector<TrackerBulkRowResult> rows = BulkAssign(*sites.Client);
    REQUIRE(rows.size() == 1);
    CHECK(rows[0].State == TrackerBulkRowState::Applied);
    CHECK(sites.Old.Count(kBulkWrite) == 1);
    CHECK(sites.Old.Count(kBulkTask) == 1);
    CHECK(sites.New.Count(kBulkFetch) + sites.New.Count(kBulkWrite) + sites.New.Count(kBulkTask) == 0);
    const std::string used = sites.Old.LastAuthorization();
    REQUIRE(sites.Client->Collaboration()->AddIssueCommentPlain(ConfigManager::Load(), "SMT-1", "text").IsOk());
    CHECK(used == sites.Old.LastAuthorization()); // the account of the client's own site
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
    TrackerConfig cfg = ConfigManager::Load();
    cfg.Domain = sites.New.Url("localhost"); // the only site left
    cfg.JiraBackends.clear();
    cfg.ActiveJiraDomain.clear();
    ConfigManager::Save(cfg);
    const TrackerConfig live = ConfigManager::Load();
    REQUIRE(live.Domain == sites.New.Url("localhost"));

    TrackerError err;
    std::string path;
    SUBCASE("field update") {
        path = kIssue;
        err = sites.Client->Mutations()->UpdateIssueFields("SMT-1", nlohmann::json{{"summary", "s"}});
    }
    SUBCASE("bulk edit") {
        path = kBulkWrite;
        const std::vector<TrackerBulkRowResult> rows = BulkAssign(*sites.Client);
        REQUIRE(rows.size() == 1);
        CHECK(rows[0].State == TrackerBulkRowState::NotApplied);
        err = rows[0].Error;
        CHECK(sites.Old.Count(kBulkFetch) + sites.New.Count(kBulkFetch) == 0);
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

TEST_CASE("#2922: a client does not act for another account of its site") {
    TwoSites sites;
    TrackerConfig cfg = ConfigManager::Load();
    cfg.Email = "someone-else@test.invalid";
    SUBCASE("another email") {}
    SUBCASE("no email any more") { cfg.Email.clear(); }
    for (JiraBackendInstance& site : cfg.JiraBackends) {
        if (site.Domain == cfg.Domain) {
            site.Email = cfg.Email;
        }
    }
    ConfigManager::Save(cfg);
    const TrackerConfig live = ConfigManager::Load();
    REQUIRE(live.Email == cfg.Email);

    const TrackerError err = sites.Client->Mutations()->UpdateIssueFields("SMT-1", nlohmann::json{{"summary", "s"}});
    CHECK(err.Kind == TrackerErrorKind::Transport);
    CHECK(err.RequestNotSent);
    CHECK_FALSE(sites.Client->Reader().FetchIssuesForKeys(live, {"SMT-1"}, ViewsStore()).has_value());
    const std::vector<TrackerBulkRowResult> rows = BulkAssign(*sites.Client);
    REQUIRE(rows.size() == 1);
    CHECK(rows[0].State == TrackerBulkRowState::NotApplied);
    CHECK(rows[0].Error.Kind == TrackerErrorKind::Transport); // the row waits for its own account
    CHECK(rows[0].Error.RequestNotSent);
    CHECK(sites.Old.Count(kBulkFetch) == 0);
    CHECK(sites.Old.Count(kBulkWrite) == 0);
    CHECK(sites.Old.Count(kIssue) == 0);
    CHECK(sites.Old.Count(kSearch) == 0);
}

TEST_CASE("#2922: a client of a site without an account keeps working") {
    smatchet_tests::TestEnvGuard env;
    Site site;
    TrackerConfig cfg = site.Http.Config();
    cfg.Email.clear();
    ConfigManager::Save(cfg);
    const std::unique_ptr<ITrackerBackend> client =
        DefaultTrackerBackendFactory().Create("Jira", ConfigManager::Load());
    CHECK(client->Mutations()->UpdateIssueFields("SMT-1", nlohmann::json{{"summary", "s"}}).IsOk());
    CHECK(site.Count(kIssue) == 1);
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
