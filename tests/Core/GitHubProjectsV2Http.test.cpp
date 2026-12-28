// github-projects-v2-fields.md — fixture coverage for the Projects v2 GraphQL shell
// (GitHubProjectsV2.cpp) and its GitHubClient integration (FetchFieldCatalog append +
// the UpdateField pv2 write path), driven at the in-process httplib loopback over
// real cpr HTTP. Every projects-v2 call POSTs to the same /graphql path, so the
// scripted handler routes by request-BODY content (which GraphQL document ran) —
// unlike the REST fixtures that route by path.

#include "FieldCatalogCache.h"
#include "GitHubClient.h"
#include "GitHubProjectsV2.h"
#include "GitHubProjectsV2Pure.h"
#include "HttpRequestCapture.h"
#include "JiraCatalogHttpFixture.h"
#include "TestEnvGuard.h"
#include "TrackerFieldSchema.h"
#include "TrackerHttpClient.h"

#include <doctest/doctest.h>

#include <nlohmann/json.hpp>

#include <atomic>
#include <chrono>
#include <stdexcept>
#include <string>
#include <vector>

using smatchet_tests::HttpRequestCapture;

namespace {

const std::string kGraphQlPath = "/graphql";

// The cfg-less mutation paths read ConfigManager::Load() per request — persist the
// loopback config (with the projects-v2 board anchor) into the TestEnvGuard-redirected
// dir so they resolve to the fixture.
void SaveLoopbackGitHubConfig(const JiraCatalogHttpFixture& fx, int projectNumber) {
    TrackerConfig cfg = ConfigManager::Load();
    cfg.TrackerType = "github";
    cfg.GitHubBaseUrl = "http://127.0.0.1:" + std::to_string(fx.Port());
    cfg.GitHubPat = "loopback-pat";
    cfg.GitHubOwner = "o";
    cfg.GitHubRepo = "r";
    cfg.GitHubProjectNumber = projectNumber;
    ConfigManager::Save(cfg);
}

std::string BaseUrl(const JiraCatalogHttpFixture& fx) { return "http://127.0.0.1:" + std::to_string(fx.Port()); }

// data.organization.projectV2 response with one single-select field ("Priority")
// and one text field ("Team Notes") — the org half resolved, the user half null.
nlohmann::json CatalogResponse() {
    return nlohmann::json::parse(R"({
      "data": { "organization": { "projectV2": {
        "id": "PVT_1", "title": "Roadmap",
        "fields": { "nodes": [
          { "id": "PVTF_text",  "name": "Team Notes", "dataType": "TEXT" },
          { "id": "PVTSSF_sel", "name": "Priority",   "dataType": "SINGLE_SELECT",
            "options": [ { "id": "opt1", "name": "High" }, { "id": "opt2", "name": "Low" } ] }
        ] } } },
        "user": null },
      "errors": [ { "message": "Could not resolve to a User with the login of 'o'." } ]
    })");
}

nlohmann::json ItemForIssueResponse(const char* itemId, const char* projectId) {
    nlohmann::json node = nlohmann::json::object();
    node["id"] = itemId;
    node["project"] = nlohmann::json{{"id", projectId}};
    nlohmann::json body = nlohmann::json::object();
    body["data"]["repository"]["issueOrPullRequest"]["projectItems"]["nodes"] = nlohmann::json::array({node});
    return body;
}

// Route the single /graphql path by document content: catalog query →
// items/item-id queries → mutations. Captures every request body for
// variable-shape assertions.
void ScriptGraphQlRouter(JiraCatalogHttpFixture& fx, HttpRequestCapture& capture, const nlohmann::json& catalog,
                         const nlohmann::json& itemLookup, const nlohmann::json& mutationResponse) {
    fx.ScriptHandler(
        kGraphQlPath,
        [&capture, catalog, itemLookup, mutationResponse](const httplib::Request& req) {
            capture.Push(req.body);
            if (req.body.find("organization(login:") != std::string::npos) {
                return catalog;
            }
            if (req.body.find("issueOrPullRequest(number:") != std::string::npos) {
                return itemLookup;
            }
            return mutationResponse;
        },
        "POST");
}

// The pv2 catalog field the grid would hand to UpdateField — matches CatalogResponse().
TrackerField PriorityField() {
    TrackerField f;
    f.Id = "pv2.priority";
    f.Name = "Priority (project)";
    f.Family = TrackerFieldFamily::SelectSingle;
    f.SchemaSystem = "projects_v2";
    f.SchemaCustom = "PVTSSF_sel";
    TrackerFieldOption high;
    high.Id = "opt1";
    high.Value = "High";
    f.AllowedValueOptions.push_back(high);
    f.IsCustom = true;
    return f;
}

} // namespace

TEST_CASE("FetchProjectV2Catalog — dual-owner GraphQL query tolerates the unmatched half's errors[]") {
    JiraCatalogHttpFixture fx;
    SUBCASE("org-owned project parses despite the user-half errors[] entry") {
        fx.ScriptJson(kGraphQlPath, CatalogResponse(), "POST");
        const auto r = smatchet::github::FetchProjectV2Catalog(BaseUrl(fx), "pat", "o", 5);
        REQUIRE(r);
        CHECK(r.value().ProjectNodeId == "PVT_1");
        REQUIRE(r.value().Fields.size() == 2);
        CHECK(r.value().Fields[0].Id == "pv2.team-notes");
        CHECK(r.value().Fields[1].Id == "pv2.priority");
    }
    SUBCASE("neither owner kind resolving → InvalidRequest naming the config anchor") {
        fx.ScriptJson(kGraphQlPath, nlohmann::json::parse(R"({"data": {"organization": null, "user": null},
                                                "errors": [{"message": "nope"}]})"),
                      "POST");
        const auto r = smatchet::github::FetchProjectV2Catalog(BaseUrl(fx), "pat", "o", 5);
        REQUIRE_FALSE(r);
        CHECK(r.error().Kind == TrackerErrorKind::InvalidRequest);
    }
    SUBCASE("HTTP 401 classifies as an auth error") {
        fx.ScriptStatus(kGraphQlPath, 401, "POST");
        const auto r = smatchet::github::FetchProjectV2Catalog(BaseUrl(fx), "pat", "o", 5);
        REQUIRE_FALSE(r);
        CHECK(r.error().Kind == TrackerErrorKind::Auth);
    }
}

TEST_CASE("FetchProjectV2ItemValues — follows endCursor pagination and keys by owner/repo#N") {
    JiraCatalogHttpFixture fx;
    const auto catalogParsed = smatchet::github::ParseProjectV2Catalog(CatalogResponse());
    REQUIRE(catalogParsed);
    const std::vector<TrackerField> fields = catalogParsed.value().Fields;

    auto pageBody = [](int issueNumber, const char* text, bool hasNext, const char* cursor) {
        nlohmann::json item = nlohmann::json::object();
        item["content"] =
            nlohmann::json{{"number", issueNumber},
                           {"repository", nlohmann::json{{"name", "r"}, {"owner", nlohmann::json{{"login", "o"}}}}}};
        nlohmann::json value = nlohmann::json::object();
        value["text"] = text;
        value["field"] = nlohmann::json{{"id", "PVTF_text"}};
        item["fieldValues"]["nodes"] = nlohmann::json::array({value});
        nlohmann::json body = nlohmann::json::object();
        body["data"]["node"]["items"]["pageInfo"] = nlohmann::json{{"hasNextPage", hasNext}, {"endCursor", cursor}};
        body["data"]["node"]["items"]["nodes"] = nlohmann::json::array({item});
        return body;
    };
    fx.ScriptHandler(
        kGraphQlPath,
        [&pageBody](const httplib::Request& req) {
            // Page 2 is requested with the cursor from page 1; page 1 with after:null.
            if (req.body.find("\"after\":\"CUR1\"") != std::string::npos) {
                return pageBody(9, "second", false, "");
            }
            return pageBody(7, "first", true, "CUR1");
        },
        "POST");

    std::string warning;
    const auto r = smatchet::github::FetchProjectV2ItemValues(BaseUrl(fx), "pat", "PVT_1", fields, &warning);
    REQUIRE(r);
    CHECK(warning.empty());
    CHECK(fx.RequestCount(kGraphQlPath) == 2);
    REQUIRE(r.value().size() == 2);
    const auto& seven = r.value().at("o/r#7");
    REQUIRE(seven.size() == 1);
    CHECK(seven[0].first == "pv2.team-notes");
    CHECK(seven[0].second == "first");
    CHECK(r.value().at("o/r#9")[0].second == "second");
}

TEST_CASE(
    "GitHubClient FetchFieldCatalog — configured board appends pv2 columns; a missing board degrades to Warning") {
    smatchet_tests::TestEnvGuard guard;
    JiraCatalogHttpFixture fx;
    SaveLoopbackGitHubConfig(fx, 5);
    GitHubClient client("http://bogus.invalid", "ctor-pat");
    TrackerConfig cfg = ConfigManager::Load();

    SUBCASE("board reachable → native fields + pv2 columns, no warning") {
        fx.ScriptJson(kGraphQlPath, CatalogResponse(), "POST");
        const auto r = client.FetchFieldCatalog(cfg, "o/r");
        REQUIRE(r);
        CHECK(r.value().Warning.empty());
        bool sawText = false;
        bool sawSelect = false;
        for (const auto& field : r.value().Fields) {
            sawText = sawText || field.Id == "pv2.team-notes";
            sawSelect = sawSelect || field.Id == "pv2.priority";
        }
        CHECK(sawText);
        CHECK(sawSelect);
        // Editmeta must whitelist the pv2 ids — the cache is default-deny for
        // ids missing from a loaded per-issue map.
        const auto editMeta = client.FetchIssueEditMeta(cfg, "o/r#7");
        REQUIRE(editMeta);
        REQUIRE(editMeta.value().count("pv2.priority") == 1);
        CHECK(editMeta.value().at("pv2.priority"));
    }
    SUBCASE("board out of reach and no saved board fields → the native fields load, so the grid can be edited") {
        fx.ScriptStatus(kGraphQlPath, 500, "POST");
        const auto r = client.FetchFieldCatalog(cfg, "o/r");
        REQUIRE(r);
        CHECK_FALSE(r.value().Fields.empty());
        CHECK_FALSE(r.value().Warning.empty());
    }
    SUBCASE("board out of reach → an error, so the saved catalog and editmeta stay (#2934)") {
        SUBCASE("a server error") { fx.ScriptStatus(kGraphQlPath, 500, "POST"); }
        SUBCASE("a redirect to a sign-in page") { fx.ScriptStatus(kGraphQlPath, 302, "POST"); }
        TrackerField saved;
        saved.Id = "pv2.priority";
        saved.Name = "Priority";
        const FieldCatalogCache::FieldCatalogIndexIdentity index =
            FieldCatalogCache::BuildFieldCatalogIndexIdentity(cfg);
        std::string saveError;
        REQUIRE(FieldCatalogCache::SaveFieldCatalogSnapshot(FieldCatalogCache::BuildFieldCatalogCacheKey(cfg, "o/r"),
                                                            index.backend, index.endpoint, "o/r", 8, {saved}, {}, {},
                                                            saveError));
        const auto catalog = client.FetchFieldCatalog(cfg, "o/r");
        REQUIRE_FALSE(catalog);
        CHECK(catalog.error().KeepsCachedData());
        const auto editMeta = client.FetchIssueEditMeta(cfg, "o/r#7");
        REQUIRE_FALSE(editMeta);
        CHECK(editMeta.error().KeepsCachedData());
    }
    SUBCASE("a refresh reads the board again, and keeps the last fields when that fails (#2960)") {
        const auto fieldIds = [&client, &cfg]() {
            std::vector<std::string> ids;
            const auto r = client.FetchFieldCatalog(cfg, "o/r");
            REQUIRE(r);
            for (const auto& field : r.value().Fields) {
                if (field.Id.compare(0, 4, "pv2.") == 0) {
                    ids.push_back(field.Id);
                }
            }
            return ids;
        };
        fx.ScriptJson(kGraphQlPath, CatalogResponse(), "POST");
        CHECK(fieldIds().size() == 2);
        nlohmann::json grown = CatalogResponse();
        grown["data"]["organization"]["projectV2"]["fields"]["nodes"].push_back(
            nlohmann::json{{"id", "PVTF_new"}, {"name", "Brand New"}, {"dataType", "TEXT"}});
        fx.ScriptJson(kGraphQlPath, grown, "POST");
        CHECK(fieldIds().size() == 3);
        fx.ScriptStatus(kGraphQlPath, 500, "POST");
        CHECK(fieldIds().size() == 3);
    }
    SUBCASE("no such board → native catalog still loads, Warning set") {
        fx.ScriptJson(kGraphQlPath, nlohmann::json::parse(R"({"data": {"organization": null, "user": null},
                                                "errors": [{"message": "nope"}]})"),
                      "POST");
        const auto r = client.FetchFieldCatalog(cfg, "o/r");
        REQUIRE(r);
        CHECK_FALSE(r.value().Fields.empty());
        CHECK(r.value().Warning.find("project #5") != std::string::npos);
    }
    SUBCASE("neither the people nor the board can be read → the Warning names both") {
        fx.ScriptStatus("/repos/o/r/assignees", 503);
        const auto peopleOnly = [&]() {
            SaveLoopbackGitHubConfig(fx, 0);
            const auto r = client.FetchFieldCatalog(ConfigManager::Load(), "o/r");
            REQUIRE(r);
            return r.value().Warning;
        }();
        REQUIRE_FALSE(peopleOnly.empty());
        fx.ScriptStatus(kGraphQlPath, 500, "POST");
        const auto r = client.FetchFieldCatalog(cfg, "o/r");
        REQUIRE(r);
        CHECK(r.value().Warning.find(peopleOnly) == 0);
        CHECK(r.value().Warning.find("GitHub project #5") != std::string::npos);
    }
    SUBCASE("no board configured → no /graphql traffic at all") {
        SaveLoopbackGitHubConfig(fx, 0);
        const auto r = client.FetchFieldCatalog(ConfigManager::Load(), "o/r");
        REQUIRE(r);
        CHECK(fx.RequestCount(kGraphQlPath) == 0);
    }
}

TEST_CASE("Projects v2 — a used-up GraphQL allowance is a retryable rate limit, not a refused edit (#2936)") {
    JiraCatalogHttpFixture fx;
    const char* response = R"({"data":null,"errors":[{"type":"RATE_LIMITED","message":"API rate limit exceeded"}]})";
    SUBCASE("hourly allowance") {}
    SUBCASE("secondary limit") {
        response = R"({"data":null,"errors":[{"message":"You have exceeded a secondary rate limit."}]})";
    }
    SUBCASE("the other spelling of the type") {
        response = R"({"data":null,"errors":[{"type":"RATE_LIMIT","message":"limited"}]})";
    }
    SUBCASE("no type, only the text") {
        response = R"({"data":null,"errors":[{"message":"API rate limit already exceeded for user ID 1."}]})";
    }
    fx.ScriptJson(kGraphQlPath, nlohmann::json::parse(response), "POST");

    const TrackerError write =
        smatchet::github::UpdateProjectV2FieldValue(BaseUrl(fx), "pat", "PVT_1", "I_1", "F_1", nullptr);
    CHECK(write.Kind == TrackerErrorKind::RateLimited);
    CHECK(write.IsRetryable());

    // The board query tolerates errors[] for the owner kind that does not match; a rate limit is not one of them.
    const auto catalog = smatchet::github::FetchProjectV2Catalog(BaseUrl(fx), "pat", "o", 1);
    REQUIRE_FALSE(catalog);
    CHECK(catalog.error().Kind == TrackerErrorKind::RateLimited);
}

TEST_CASE("Projects v2 — a reply cut off inside its body: a read is asked for again, an edit is not (#2929)") {
    JiraCatalogHttpFixture fx;
    fx.ScriptCutOff(kGraphQlPath, 200, R"({"data": )", "POST");
    SUBCASE("board values") {
        const auto values = smatchet::github::FetchProjectV2ItemValues(BaseUrl(fx), "pat", "PVT_1", {}, nullptr, {},
                                                                       []() { return false; });
        REQUIRE_FALSE(values.has_value());
        CHECK(values.error().Kind == TrackerErrorKind::Transport);
        CHECK(fx.RequestCount(kGraphQlPath) == TrackerHttpDefaultMaxAttempts());
    }
    SUBCASE("a field edit") {
        const TrackerError error = smatchet::github::UpdateProjectV2FieldValue(
            BaseUrl(fx), "pat", "PVT_1", "PVTI_1", "PVTF_text", nlohmann::json{{"text", "x"}});
        CHECK(error.Kind == TrackerErrorKind::Transport); // GitHub may have taken it: an offline edit stays queued
        CHECK_FALSE(error.RequestNotSent);
        CHECK(fx.RequestCount(kGraphQlPath) == 1);
    }
}

TEST_CASE("Projects v2 — a cancel during a page is Cancelled, not a failure (#2919)") {
    JiraCatalogHttpFixture fx;
    std::atomic<bool> cancelled{false};
    fx.ScriptHandler(
        kGraphQlPath,
        [&cancelled](const httplib::Request&) -> nlohmann::json {
            cancelled = true;
            throw std::runtime_error("no answer");
        },
        "POST");
    const auto cancel = [&cancelled]() { return cancelled.load(); };
    SUBCASE("the board values") {
        const auto values =
            smatchet::github::FetchProjectV2ItemValues(BaseUrl(fx), "pat", "PVT_1", {}, nullptr, {}, cancel);
        REQUIRE_FALSE(values.has_value());
        CHECK(values.error().Kind == TrackerErrorKind::Cancelled);
    }
    SUBCASE("a whole sync, cancelled while it reads the board's field list") {
        smatchet_tests::TestEnvGuard env;
        SaveLoopbackGitHubConfig(fx, 5);
        const TrackerConfig cfg = ConfigManager::Load();
        GitHubClient client(cfg.GitHubBaseUrl, cfg.GitHubPat);
        const TrackerIssueFetchSummary summary =
            client.FetchIssuesStreamed([](std::vector<CachedTicket>&&) {}, cancel, &cfg, nullptr);
        CHECK_FALSE(summary.FullSyncCompleted);
        CHECK(summary.Warning.empty());
        CHECK(summary.FetchError.empty());
    }
    CHECK(fx.RequestCount(kGraphQlPath) == 1);
}

TEST_CASE("Projects v2 — a validation error stays a refused edit (#2936)") {
    JiraCatalogHttpFixture fx;
    fx.ScriptJson(kGraphQlPath, nlohmann::json::parse(R"({"errors":[{"type":"VALIDATION","message":"Bad option"}]})"),
                  "POST");
    CHECK(smatchet::github::UpdateProjectV2FieldValue(BaseUrl(fx), "pat", "PVT_1", "I_1", "F_1", nullptr).Kind ==
          TrackerErrorKind::InvalidRequest);
}

TEST_CASE("GitHubClient — every read of an issue brings its board values, or says that it could not (#2934, #2935)") {
    smatchet_tests::TestEnvGuard guard;
    JiraCatalogHttpFixture fx;
    SaveLoopbackGitHubConfig(fx, 5);
    GitHubClient client("http://bogus.invalid", "ctor-pat");
    const TrackerConfig cfg = ConfigManager::Load();
    fx.ScriptJson("/repos/o/r/issues/7", nlohmann::json{{"number", 7}, {"title", "seventh"}, {"state", "open"}});
    std::atomic<bool> itemsFail{false};
    fx.ScriptHandler(
        kGraphQlPath,
        [&itemsFail](const httplib::Request& req) {
            if (req.body.find("organization(login:") != std::string::npos) {
                return CatalogResponse();
            }
            if (req.body.find("search(") != std::string::npos) {
                return nlohmann::json::parse(R"({"data":{"search":{"issueCount":2,"nodes":[
                    {"__typename":"Issue","number":7,"title":"seventh","state":"OPEN",
                     "repository":{"name":"r","owner":{"login":"o"}}},
                    {"__typename":"Issue","number":8,"title":"not on the board","state":"OPEN",
                     "repository":{"name":"r","owner":{"login":"o"}}}],
                    "pageInfo":{"hasNextPage":false,"endCursor":""}}}})");
            }
            if (itemsFail) {
                return nlohmann::json::parse(R"({"errors":[{"type":"RATE_LIMITED","message":"limit"}]})");
            }
            return nlohmann::json::parse(R"({"data":{"node":{"items":{"pageInfo":{"hasNextPage":true,"endCursor":"C"},
                "nodes":[{"content":{"number":7,"repository":{"name":"r","owner":{"login":"o"}}},
                          "fieldValues":{"nodes":[{"text":"ours","field":{"id":"PVTF_text"}}]}}]}}}})");
        },
        "POST");

    SUBCASE("read by key: with the values, and without walking the rest of the board") {
        const auto r = client.FetchIssuesForKeys(cfg, {"o/r#7"}, ViewsStore());
        REQUIRE(r);
        REQUIRE(r.value().size() == 1);
        CHECK(r.value()[0].GetFieldValue("pv2.team-notes") == "ours");
        CHECK(r.value()[0].fieldValues.count("pv2.priority") == 1); // read, and empty
        CHECK(fx.RequestCount(kGraphQlPath) == 2);                  // the catalog and one page of items
    }
    SUBCASE("read by key while the board cannot be read: the issue without any board field") {
        // The save of an assignee reads the issue first, and must not depend on the board.
        itemsFail = true;
        const auto r = client.FetchIssuesForKeys(cfg, {"o/r#7"}, ViewsStore());
        REQUIRE(r);
        REQUIRE(r.value().size() == 1);
        CHECK(r.value()[0].GetFieldValue("summary") == "seventh");
        CHECK(r.value()[0].fieldValues.count("pv2.team-notes") == 0);
        CHECK(r.value()[0].fieldValues.count("pv2.priority") == 0);
        CHECK_FALSE(client.FetchIssuesChangedSince(cfg, ViewsStore(), std::chrono::seconds(60), {}));
    }
    SUBCASE("changed-since probe") {
        const auto r = client.FetchIssuesChangedSince(cfg, ViewsStore(), std::chrono::seconds(60), {});
        REQUIRE(r);
        REQUIRE(r.value().size() == 2);
        CHECK(r.value()[0].GetFieldValue("pv2.team-notes") == "ours");
    }
    SUBCASE("view sync while the board cannot be read: rows without any board field") {
        itemsFail = true;
        std::string warning;
        bool full = false;
        const std::vector<CachedTicket> rows = client.FetchIssues(&full, &cfg, nullptr, nullptr, &warning, nullptr);
        REQUIRE(rows.size() == 2);
        CHECK(rows[0].fieldValues.count("pv2.team-notes") == 0);
        CHECK(warning.find("project #5") != std::string::npos);
    }
}

TEST_CASE("GitHubClient UpdateField pv2 — item resolve + typed updateProjectV2ItemFieldValue mutation") {
    smatchet_tests::TestEnvGuard guard;
    JiraCatalogHttpFixture fx;
    SaveLoopbackGitHubConfig(fx, 5);
    GitHubClient client("http://bogus.invalid", "ctor-pat");
    nlohmann::json mutationOk = nlohmann::json::object();
    mutationOk["data"]["updateProjectV2ItemFieldValue"]["projectV2Item"] = nlohmann::json{{"id", "ITEM_1"}};

    SUBCASE("option display name resolves to singleSelectOptionId in the mutation variables") {
        HttpRequestCapture capture;
        ScriptGraphQlRouter(fx, capture, CatalogResponse(), ItemForIssueResponse("ITEM_1", "PVT_1"), mutationOk);
        const TrackerError err = client.UpdateField("o/r#7", PriorityField(), {"High"});
        CHECK(err.IsOk());
        const std::vector<std::string> bodies = capture.Snapshot();
        // catalog ensure + item resolve + mutation = 3 GraphQL round-trips.
        REQUIRE(bodies.size() == 3);
        const nlohmann::json mutation = nlohmann::json::parse(bodies[2]);
        CHECK(mutation["query"].get<std::string>().find("updateProjectV2ItemFieldValue") != std::string::npos);
        CHECK(mutation["variables"]["project"].get<std::string>() == "PVT_1");
        CHECK(mutation["variables"]["item"].get<std::string>() == "ITEM_1");
        CHECK(mutation["variables"]["field"].get<std::string>() == "PVTSSF_sel");
        CHECK(mutation["variables"]["value"] == nlohmann::json{{"singleSelectOptionId", "opt1"}});
    }
    SUBCASE("empty value routes to the clear mutation (no $value input)") {
        nlohmann::json clearOk = nlohmann::json::object();
        clearOk["data"]["clearProjectV2ItemFieldValue"]["projectV2Item"] = nlohmann::json{{"id", "ITEM_1"}};
        HttpRequestCapture capture;
        ScriptGraphQlRouter(fx, capture, CatalogResponse(), ItemForIssueResponse("ITEM_1", "PVT_1"), clearOk);
        const TrackerError err = client.UpdateField("o/r#7", PriorityField(), {""});
        CHECK(err.IsOk());
        const std::vector<std::string> bodies = capture.Snapshot();
        REQUIRE(bodies.size() == 3);
        const nlohmann::json mutation = nlohmann::json::parse(bodies[2]);
        CHECK(mutation["query"].get<std::string>().find("clearProjectV2ItemFieldValue") != std::string::npos);
        CHECK(mutation["variables"].find("value") == mutation["variables"].end());
    }
    SUBCASE("issue not on the board → InvalidRequest telling the user to add it, no mutation sent") {
        HttpRequestCapture capture;
        ScriptGraphQlRouter(fx, capture, CatalogResponse(), ItemForIssueResponse("ITEM_x", "PVT_other"), mutationOk);
        const TrackerError err = client.UpdateField("o/r#7", PriorityField(), {"High"});
        REQUIRE_FALSE(err.IsOk());
        CHECK(err.Kind == TrackerErrorKind::InvalidRequest);
        CHECK(err.Detail.find("add it to the project") != std::string::npos);
        CHECK(capture.Snapshot().size() == 2); // catalog + item resolve only
    }
    SUBCASE("an unreadable answer: only one to a lookup says that nothing was sent") {
        HttpRequestCapture capture;
        const nlohmann::json unreadable = "Sign in";
        SUBCASE("the board") { ScriptGraphQlRouter(fx, capture, unreadable, unreadable, mutationOk); }
        SUBCASE("the item") { ScriptGraphQlRouter(fx, capture, CatalogResponse(), unreadable, mutationOk); }
        SUBCASE("the edit itself") {
            ScriptGraphQlRouter(fx, capture, CatalogResponse(), ItemForIssueResponse("ITEM_1", "PVT_1"), unreadable);
        }
        const TrackerError err = client.UpdateField("o/r#7", PriorityField(), {"High"});
        CHECK(err.Kind == TrackerErrorKind::Parse);
        CHECK(err.RequestNotSent == (capture.Snapshot().size() < 3)); // catalog, item, edit
    }
    SUBCASE("no connection for the second of two edits: part of it was sent") {
        std::atomic<int> edits{0};
        fx.ScriptHandler(
            kGraphQlPath,
            [&fx, &edits, mutationOk](const httplib::Request& req) {
                if (req.body.find("organization(login:") != std::string::npos) {
                    return CatalogResponse();
                }
                if (req.body.find("issueOrPullRequest(number:") != std::string::npos) {
                    return ItemForIssueResponse("ITEM_1", "PVT_1");
                }
                ++edits;
                fx.StopListening();
                return mutationOk;
            },
            "POST");
        nlohmann::json two = nlohmann::json::object();
        two["pv2.priority"] = nlohmann::json{{"fieldId", "PVTSSF_sel"}, {"value", {{"singleSelectOptionId", "opt1"}}}};
        two["pv2.team_notes"] = nlohmann::json{{"fieldId", "PVTF_text"}, {"value", {{"text", "x"}}}};
        const TrackerError err = client.UpdateIssueFields("o/r#7", two);
        CHECK(err.IsTransport());
        CHECK_FALSE(err.RequestNotSent);
        CHECK(edits == 1);
    }
    SUBCASE("value not matching any option is rejected before any HTTP") {
        const TrackerError err = client.UpdateField("o/r#7", PriorityField(), {"Nonexistent"});
        REQUIRE_FALSE(err.IsOk());
        CHECK(err.Kind == TrackerErrorKind::InvalidRequest);
        CHECK(fx.RequestCount(kGraphQlPath) == 0);
    }
    SUBCASE("mutation-level GraphQL errors[] surface as a failed update") {
        HttpRequestCapture capture;
        ScriptGraphQlRouter(fx, capture, CatalogResponse(), ItemForIssueResponse("ITEM_1", "PVT_1"),
                            nlohmann::json::parse(R"({"data": null,
                                                      "errors": [{"message": "Field value is locked"}]})"));
        const TrackerError err = client.UpdateField("o/r#7", PriorityField(), {"High"});
        REQUIRE_FALSE(err.IsOk());
        CHECK(err.Detail.find("Field value is locked") != std::string::npos);
    }
}
