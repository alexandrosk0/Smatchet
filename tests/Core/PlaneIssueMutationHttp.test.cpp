// TEST_COVERAGE_GAP_MAP.md Tier 2 (coverage-gap-tier2-backend-shell-fixtures.md Slice 3) —
// fixture coverage for the `PlaneIssueMutation.cpp` write shell (the audit's data-loss
// class: field PATCH, issue POST, comment POST). A real `PlaneClient` is driven at an
// in-process httplib loopback over real cpr HTTP. The cfg-less paths (UpdateIssueFields /
// CreateIssue / FetchIssueComments) resolve from on-disk ConfigManager, so those cases
// run under TestEnvGuard with the loopback config saved to the guard's private dir.
// They pin the bodies and routes Plane documents.

#include "AuditEventWindow.h"
#include "HttpRequestCapture.h"
#include "IssueDraft.h"
#include "JiraCatalogHttpFixture.h"
#include "PlaneClient.h"
#include "TestEnvGuard.h"

#include <doctest/doctest.h>

#include <nlohmann/json.hpp>

#include <string>
#include <vector>

using smatchet_tests::HttpRequestCapture;

namespace {

constexpr const char* kProjectUuid = "11111111-aaaa-bbbb-cccc-000000000001";
constexpr const char* kIssueUuid = "22222222-aaaa-bbbb-cccc-000000000002";

const std::string kProjectsPath = "/api/v1/workspaces/ws/projects/";
const std::string kItemsPath = std::string("/api/v1/workspaces/ws/projects/") + kProjectUuid + "/work-items/";
const std::string kItemPath = kItemsPath + kIssueUuid + "/";
const std::string kCommentsPath = kItemsPath + kIssueUuid + "/comments/";

// An issue of another project than the active view's, reached by its visible key.
constexpr const char* kOtherProjectUuid = "33333333-aaaa-bbbb-cccc-000000000003";
constexpr const char* kOtherIssueUuid = "44444444-aaaa-bbbb-cccc-000000000004";
const std::string kByKeyPath = "/api/v1/workspaces/ws/work-items/OPS-7/";
const std::string kOtherItemPath =
    std::string("/api/v1/workspaces/ws/projects/") + kOtherProjectUuid + "/work-items/" + kOtherIssueUuid + "/";
const std::string kCycleIssuesPath =
    std::string("/api/v1/workspaces/ws/projects/") + kProjectUuid + "/cycles/c1/cycle-issues/";

nlohmann::json OtherItem() {
    return nlohmann::json{{"id", kOtherIssueUuid}, {"sequence_id", 7}, {"project", kOtherProjectUuid}};
}

// Records the bodies sent to one route and answers with an object.
void CaptureBodies(JiraCatalogHttpFixture& fx, HttpRequestCapture& capture, const std::string& path,
                   const std::string& method) {
    fx.ScriptHandler(
        path,
        [&capture](const httplib::Request& req) {
            capture.Push(req.body);
            return nlohmann::json{{"id", "x"}};
        },
        method);
}

// The one body `capture` holds; fails the test when there is not exactly one.
nlohmann::json OnlyBody(HttpRequestCapture& capture) {
    const std::vector<std::string> bodies = capture.Snapshot();
    REQUIRE(bodies.size() == 1);
    return nlohmann::json::parse(bodies.front());
}

TrackerConfig LoopbackPlaneConfig(const JiraCatalogHttpFixture& fx) {
    TrackerConfig cfg;
    cfg.TrackerType = "Plane";
    cfg.PlaneUrl = "http://127.0.0.1:" + std::to_string(fx.Port());
    cfg.PlaneWorkspaceSlug = "ws";
    cfg.PlaneApiKey = "fixture-key";
    cfg.JqlQuery = std::string(R"({"project_id":")") + kProjectUuid + "\"}";
    return cfg;
}

// The cfg-less mutation paths read ConfigManager::Load() per request — persist the
// loopback config into the TestEnvGuard-redirected dir so they resolve to the fixture.
void SaveLoopbackPlaneConfig(const JiraCatalogHttpFixture& fx) {
    TrackerConfig cfg = ConfigManager::Load();
    const TrackerConfig loopback = LoopbackPlaneConfig(fx);
    cfg.TrackerType = loopback.TrackerType;
    cfg.PlaneUrl = loopback.PlaneUrl;
    cfg.PlaneWorkspaceSlug = loopback.PlaneWorkspaceSlug;
    cfg.PlaneApiKey = loopback.PlaneApiKey;
    cfg.JqlQuery = loopback.JqlQuery;
    ConfigManager::Save(cfg);
}

void ScriptProjectResolve(JiraCatalogHttpFixture& fx) {
    fx.ScriptJson(kProjectsPath,
                  nlohmann::json{{"results", {{{"id", kProjectUuid}, {"identifier", "SMT"}, {"name", "Smatchet"}}}}});
}

} // namespace

TEST_CASE("Plane update — PATCH wire shape, visual-key cache, and error taxonomy") {
    JiraCatalogHttpFixture fx;
    smatchet_tests::TestEnvGuard env;
    SaveLoopbackPlaneConfig(fx);
    ScriptProjectResolve(fx);
    PlaneClient client;

    SUBCASE("UUID issue id PATCHes the work-item with the payload verbatim") {
        HttpRequestCapture capture;
        fx.ScriptHandler(
            kItemPath,
            [&capture](const httplib::Request& req) {
                capture.Push(req.body);
                return nlohmann::json{{"id", kIssueUuid}};
            },
            "PATCH");
        const nlohmann::json fields = {{"name", "renamed"}, {"priority", "urgent"}};
        const TrackerError err = client.UpdateIssueFields(kIssueUuid, fields);
        CHECK(err.IsOk());
        const std::vector<std::string> bodies = capture.Snapshot();
        REQUIRE(bodies.size() == 1);
        CHECK(nlohmann::json::parse(bodies[0]) == fields);
    }
    SUBCASE("a cycle goes through the cycle's own route, never the work-item") {
        HttpRequestCapture capture;
        CaptureBodies(fx, capture, kCycleIssuesPath, "POST");
        TrackerField sprint;
        sprint.Id = "sprint";
        SUBCASE("as a field edit") { CHECK(client.UpdateField(kIssueUuid, sprint, {"c1"}).IsOk()); }
        SUBCASE("as the sprint step") { CHECK(client.AddIssueToSprint(kIssueUuid, "c1").IsOk()); }
        CHECK(OnlyBody(capture) == nlohmann::json{{"issues", nlohmann::json::array({kIssueUuid})}});
        CHECK(fx.RequestCount(kItemPath) == 0);
    }
    SUBCASE("a cycle mixed with other fields, or no cycle, sends nothing") {
        nlohmann::json fields = {{"cycle", "c1"}, {"name", "x"}};
        SUBCASE("mixed") {}
        SUBCASE("cleared") { fields = {{"cycle", nullptr}}; }
        CHECK(client.UpdateIssueFields(kIssueUuid, fields).Kind == TrackerErrorKind::InvalidRequest);
        CHECK(fx.RequestCount(kItemPath) == 0);
        CHECK(fx.RequestCount(kCycleIssuesPath) == 0);
    }
    SUBCASE("an issue that is not loaded is looked up once, and its own project takes the write") {
        HttpRequestCapture capture;
        fx.ScriptJson(kByKeyPath, OtherItem());
        CaptureBodies(fx, capture, kOtherItemPath, "PATCH");
        CHECK(client.UpdateIssueFields("OPS-7", nlohmann::json{{"name", "a"}}).IsOk());
        CHECK(client.UpdateIssueFields("OPS-7", nlohmann::json{{"name", "b"}}).IsOk());
        CHECK(capture.Snapshot().size() == 2);
        CHECK(fx.RequestCount(kByKeyPath) == 1);
        CHECK(fx.RequestCount(kProjectsPath) == 0);
    }
    SUBCASE("a failed lookup keeps its kind and counts as not sent") {
        TrackerErrorKind expected = TrackerErrorKind::NotFound;
        std::string key = "OPS-7";
        SUBCASE("no such issue") { fx.ScriptStatus(kByKeyPath, 404); }
        SUBCASE("key refused") {
            fx.ScriptStatus(kByKeyPath, 401);
            expected = TrackerErrorKind::Auth;
        }
        SUBCASE("an answer without a project") {
            fx.ScriptJson(kByKeyPath, nlohmann::json{{"id", kOtherIssueUuid}});
            expected = TrackerErrorKind::Parse;
        }
        SUBCASE("an answer for another issue") {
            nlohmann::json other = OtherItem();
            other["sequence_id"] = 8;
            fx.ScriptJson(kByKeyPath, other);
            expected = TrackerErrorKind::Parse;
        }
        SUBCASE("a text that is no key is not looked up") {
            key = "not a key";
            expected = TrackerErrorKind::InvalidRequest;
        }
        const TrackerError err = client.UpdateIssueFields(key, nlohmann::json{{"name", "x"}});
        CHECK(err.Kind == expected);
        CHECK(err.RequestNotSent);
        CHECK(fx.RequestCount(kOtherItemPath) == 0);
    }
    SUBCASE("an assignee edit is sent as the `assignees` list") {
        HttpRequestCapture capture;
        CaptureBodies(fx, capture, kItemPath, "PATCH");
        nlohmann::json queued;
        nlohmann::json expected = nlohmann::json::array({"u1"});
        SUBCASE("several people") {
            queued = "u1, u2";
            expected = nlohmann::json::array({"u1", "u2"});
        }
        SUBCASE("one person, as older versions queued it") { queued = "u1"; }
        SUBCASE("nobody") {
            queued = "";
            expected = nlohmann::json::array();
        }
        SUBCASE("nobody, as older versions queued it") {
            queued = nullptr;
            expected = nlohmann::json::array();
        }
        CHECK(client.UpdateIssueFields(kIssueUuid, nlohmann::json{{"assignee", queued}}).IsOk());
        CHECK(OnlyBody(capture) == nlohmann::json{{"assignees", expected}});
    }
    SUBCASE("a parent named by key is sent by id") {
        HttpRequestCapture capture;
        fx.ScriptJson(kByKeyPath, OtherItem());
        CaptureBodies(fx, capture, kItemPath, "PATCH");
        CHECK(client.UpdateIssueFields(kIssueUuid, nlohmann::json{{"parent", "OPS-7"}}).IsOk());
        CHECK(OnlyBody(capture) == nlohmann::json{{"parent", kOtherIssueUuid}});
    }
    SUBCASE("an update is recorded in Backend Audit, failed or not") {
        const smatchet_tests::AuditEventWindow audit;
        bool ok = false;
        SUBCASE("accepted") {
            fx.ScriptJson(kItemPath, nlohmann::json{{"id", kIssueUuid}}, "PATCH");
            ok = true;
        }
        SUBCASE("refused") { fx.ScriptStatus(kItemPath, 400, "PATCH"); }
        CHECK(client.UpdateIssueFields(kIssueUuid, nlohmann::json{{"name", "x"}}).IsOk() == ok);
        bool read = false;
        const std::vector<nlohmann::json> failed = audit.FailedResults("issue_update_fields", read);
        CHECK(read);
        CHECK(failed.size() == (ok ? 0u : 1u));
    }
    SUBCASE("non-2xx PATCH surfaces the Plane error body and maps the status kind") {
        fx.ScriptRaw(kItemPath, 400, R"({"error":"state is not a valid field"})", "application/json", "PATCH");
        const TrackerError err = client.UpdateIssueFields(kIssueUuid, nlohmann::json{{"state", "bogus"}});
        CHECK(err.Kind == TrackerErrorKind::InvalidRequest);
        CHECK(err.Detail.find("Plane API error: 400") != std::string::npos);
        CHECK(err.Detail.find("state is not a valid field") != std::string::npos);
    }
}

TEST_CASE("Plane create — visual key derivation, key→UUID cache write, created-key-unknown") {
    JiraCatalogHttpFixture fx;
    smatchet_tests::TestEnvGuard env;
    SaveLoopbackPlaneConfig(fx);
    ScriptProjectResolve(fx);
    PlaneClient client;

    SUBCASE("201 with id + sequence_id returns the SMT-<seq> visual key and warms the cache") {
        fx.ScriptJson(kItemsPath, nlohmann::json{{"id", kIssueUuid}, {"sequence_id", 9}}, "POST");
        const auto created = client.CreateIssue(nlohmann::json{{"name", "new item"}});
        REQUIRE(created.has_value());
        CHECK(created.value() == "SMT-9");

        // The create recorded SMT-9 → UUID, so an immediate visual-key edit resolves
        // without a grid refresh — the exact offline-replay-after-create seam.
        fx.ScriptJson(kItemPath, nlohmann::json{{"id", kIssueUuid}}, "PATCH");
        CHECK(client.UpdateIssueFields("SMT-9", nlohmann::json{{"name", "renamed"}}).IsOk());
        CHECK(fx.RequestCount(kItemPath) == 1);
    }
    SUBCASE("2xx with an unparseable body is Ok(empty) — the created-key-unknown contract") {
        fx.ScriptRaw(kItemsPath, 200, "definitely not json", "text/plain", "POST");
        const auto created = client.CreateIssue(nlohmann::json{{"name", "new item"}});
        REQUIRE(created.has_value());
        CHECK(created.value().empty());
    }
    SUBCASE("non-2xx create surfaces the field-error object and maps the status kind") {
        fx.ScriptRaw(kItemsPath, 400, R"({"name":["This field may not be blank."]})", "application/json", "POST");
        const auto created = client.CreateIssue(nlohmann::json{{"name", ""}});
        REQUIRE_FALSE(created.has_value());
        CHECK(created.error().Kind == TrackerErrorKind::InvalidRequest);
        CHECK(created.error().Detail.find("may not be blank") != std::string::npos);
    }
}

TEST_CASE("Plane BuildFieldPayload — a label's id wins over another label's name") {
    PlaneClient client; // empty cache, so the field's own options are used: no HTTP
    TrackerField labels;
    labels.Id = "labels";
    labels.AllowedValueOptions = {TrackerFieldOption{"l1", "l2"}, TrackerFieldOption{"l2", "Bug"}};
    for (const char* const value : {"l2", "Bug"}) {
        const auto built = client.BuildFieldPayload(labels, {value});
        REQUIRE(built);
        CHECK(built.value()["labels"] == nlohmann::json::array({"l2"}));
    }
}

TEST_CASE("Plane BuildFieldPayload — the body each grid edit sends") {
    // Pure on an empty cache: no HTTP, no ConfigManager.
    PlaneClient client;
    const auto build = [&client](const char* fieldId, const std::vector<std::string>& values) {
        TrackerField field;
        field.Id = fieldId;
        const auto payload = client.BuildFieldPayload(field, values);
        REQUIRE(payload.has_value());
        return payload.value();
    };

    SUBCASE("title, status and labels use Plane's own names") {
        CHECK(build("summary", {"t"}) == nlohmann::json{{"name", "t"}});
        CHECK(build("status", {"state-uuid"}) == nlohmann::json{{"state", "state-uuid"}});
        CHECK(build("labels", {"l1", "l2"}) == nlohmann::json{{"labels", nlohmann::json::array({"l1", "l2"})}});
    }
    SUBCASE("a set priority is sent as is") {
        CHECK(build("priority", {"high"}) == nlohmann::json{{"priority", "high"}});
    }
    SUBCASE("clearing the priority sends none") {
        CHECK(build("priority", {}) == nlohmann::json{{"priority", "none"}});
        CHECK(build("priority", {""}) == nlohmann::json{{"priority", "none"}});
    }
    SUBCASE("the assignees stay one text under the field's id, which the conflict dialog can show and re-use") {
        CHECK(build("assignee", {"u1", "u2"}) == nlohmann::json{{"assignee", "u1, u2"}});
        CHECK(build("assignee", {"u1, u2"}) == nlohmann::json{{"assignee", "u1, u2"}});
        CHECK(build("assignee", {}) == nlohmann::json{{"assignee", ""}});
    }
    SUBCASE("a cycle is on its own") { CHECK(build("sprint", {"c1"}) == nlohmann::json{{"cycle", "c1"}}); }
}

TEST_CASE("Plane BuildFieldPayload — refuses what Plane would misread") {
    PlaneClient client;
    TrackerField field;
    std::vector<std::string> values;
    SUBCASE("an unknown priority") {
        field.Id = "priority";
        values = {"sky-high"};
    }
    SUBCASE("a person who is not in the member list, before the member list is loaded into the client") {
        field.Id = "assignee";
        TrackerFieldOption alice;
        alice.Id = "u1";
        alice.Value = "Alice";
        field.AllowedValueOptions.push_back(alice);
        values = {"u1", "Zed"};
    }
    SUBCASE("clearing the cycle") { field.Id = "sprint"; }
    SUBCASE("a custom field") { field.Id = "aaaaaaaa-1111-2222-3333-00000000c400"; }
    const auto payload = client.BuildFieldPayload(field, values);
    REQUIRE_FALSE(payload.has_value());
    CHECK(payload.error().Kind == TrackerErrorKind::InvalidRequest);
}

TEST_CASE("Plane draft payloads — Plane's own names, and only the values the draft holds") {
    PlaneClient client;
    IssueDraft draft;
    const char* const kTypeUuid = "55555555-aaaa-bbbb-cccc-000000000005";

    SUBCASE("a create") {
        draft.IssueTypeId = kTypeUuid;
        draft.ParentKey = "SMT-3";
        draft.FieldValues["summary"] = "t";
        draft.FieldValues["assignee"] = "u1, u2";
        draft.FieldValues["labels"] = "l1, l2";
        const auto payload = client.BuildCreatePayload(draft, {});
        REQUIRE(payload.has_value());
        const nlohmann::json expected = {{"name", "t"},
                                         {"type_id", kTypeUuid},
                                         {"parent", "SMT-3"},
                                         {"assignee", "u1, u2"},
                                         {"labels", nlohmann::json::array({"l1", "l2"})}};
        CHECK(payload.value() == expected);
    }
    SUBCASE("a type Plane has no id for is left out") {
        draft.IssueTypeName = "Task";
        draft.FieldValues["summary"] = "t";
        const auto payload = client.BuildCreatePayload(draft, {});
        REQUIRE(payload.has_value());
        CHECK(payload.value() == nlohmann::json{{"name", "t"}});
    }
    SUBCASE("an update of the status touches nothing else") {
        draft.FieldValues["status"] = "state-uuid";
        draft.FieldValues["priority"] = "";
        const auto payload = client.BuildUpdatePayload(draft, {});
        REQUIRE(payload.has_value());
        CHECK(payload.value() == nlohmann::json{{"state", "state-uuid"}});
    }
}

TEST_CASE("Plane draft payloads — a custom field is refused by name, never dropped") {
    PlaneClient client;
    const char* const kCustomUuid = "aaaaaaaa-1111-2222-3333-00000000c400";
    TrackerField custom;
    custom.Id = kCustomUuid;
    custom.Name = "Story Points";
    custom.IsCustom = true;
    IssueDraft draft;
    draft.FieldValues["summary"] = "t";

    SUBCASE("filled in") {
        draft.FieldValues[kCustomUuid] = "8";
        for (const auto& payload :
             {client.BuildCreatePayload(draft, {custom}), client.BuildUpdatePayload(draft, {custom})}) {
            REQUIRE_FALSE(payload.has_value());
            CHECK(payload.error().Kind == TrackerErrorKind::InvalidRequest);
            CHECK(payload.error().Detail.find("Story Points") != std::string::npos);
        }
        CHECK_FALSE(client.BuildCreatePayload(draft, {}).has_value()); // also without the catalog
    }
    SUBCASE("left blank") {
        draft.FieldValues[kCustomUuid] = " ";
        CHECK(client.BuildCreatePayload(draft, {custom}).value() == nlohmann::json{{"name", "t"}});
    }
}

TEST_CASE("Plane create — sends the translated body, and nothing when the parent is unknown") {
    JiraCatalogHttpFixture fx;
    smatchet_tests::TestEnvGuard env;
    SaveLoopbackPlaneConfig(fx);
    ScriptProjectResolve(fx);
    PlaneClient client;
    HttpRequestCapture capture;
    CaptureBodies(fx, capture, kItemsPath, "POST");
    const nlohmann::json fields = {{"name", "t"}, {"assignee", "u1, u2"}, {"parent", "OPS-7"}};
    const smatchet_tests::AuditEventWindow audit;

    SUBCASE("parent found") {
        fx.ScriptJson(kByKeyPath, OtherItem());
        CHECK(client.CreateIssue(fields).has_value());
        const nlohmann::json expected = {
            {"name", "t"}, {"assignees", nlohmann::json::array({"u1", "u2"})}, {"parent", kOtherIssueUuid}};
        CHECK(OnlyBody(capture) == expected);
    }
    SUBCASE("parent lookup fails") {
        fx.ScriptStatus(kByKeyPath, 403);
        const auto created = client.CreateIssue(fields);
        REQUIRE_FALSE(created.has_value());
        CHECK(created.error().Kind == TrackerErrorKind::Auth);
        CHECK(created.error().RequestNotSent);
        CHECK(capture.Snapshot().empty());
        bool read = false;
        const std::vector<nlohmann::json> failed = audit.FailedResults("issue_create", read);
        CHECK(read);
        CHECK(failed.size() == 1);
    }
}

TEST_CASE("Plane lookups with the network down — retryable and not sent, so the caller can queue the write") {
    JiraCatalogHttpFixture fx;
    smatchet_tests::TestEnvGuard env;
    SaveLoopbackPlaneConfig(fx);
    ScriptProjectResolve(fx);
    PlaneClient client;
    TrackerConfig cfg = LoopbackPlaneConfig(fx);
    TrackerError err;
    // The issue / parent lookup drops the connection; everything else would answer.
    SUBCASE("update") {
        cfg.PlaneUrl = "http://127.0.0.1:9";
        ConfigManager::Save(cfg);
        err = client.UpdateIssueFields("OPS-7", nlohmann::json{{"name", "x"}});
    }
    SUBCASE("comment") {
        cfg.PlaneUrl = "http://127.0.0.1:9";
        err = client.AddIssueCommentPlain(cfg, "OPS-7", "text");
    }
    SUBCASE("create with a parent") {
        REQUIRE(client.AddIssueToSprint(kIssueUuid, "c1").Kind == TrackerErrorKind::NotFound); // resolves the project
        cfg.PlaneUrl = "http://127.0.0.1:9";
        ConfigManager::Save(cfg);
        const auto created = client.CreateIssue(nlohmann::json{{"name", "t"}, {"parent", "OPS-7"}});
        REQUIRE_FALSE(created.has_value());
        err = created.error();
    }
    CHECK(err.Kind == TrackerErrorKind::Transport);
    CHECK(err.IsRetryable());
    CHECK(err.RequestNotSent);
}

TEST_CASE("Plane lookup — a server error is retryable and not sent") {
    JiraCatalogHttpFixture fx;
    smatchet_tests::TestEnvGuard env;
    SaveLoopbackPlaneConfig(fx);
    fx.ScriptStatus(kByKeyPath, 503);
    PlaneClient client;
    const TrackerError err = client.UpdateIssueFields("OPS-7", nlohmann::json{{"name", "x"}});
    CHECK(err.IsRetryable());
    CHECK(err.RequestNotSent);
}

TEST_CASE("Plane ProbeIssueExists — only the issue's own page can say deleted") {
    JiraCatalogHttpFixture fx;
    smatchet_tests::TestEnvGuard env;
    SaveLoopbackPlaneConfig(fx);
    const TrackerConfig cfg = LoopbackPlaneConfig(fx);
    PlaneClient client;
    SUBCASE("an unknown key still exists, with no request") {
        CHECK(client.ProbeIssueExists(cfg, "OPS-7").value());
        CHECK(fx.RequestCount(kByKeyPath) == 0);
    }
    SUBCASE("a known key is asked for in its own project") {
        fx.ScriptJson(kByKeyPath, OtherItem());
        fx.ScriptJson(kOtherItemPath, OtherItem(), "PATCH");
        REQUIRE(client.UpdateIssueFields("OPS-7", nlohmann::json{{"name", "x"}}).IsOk());
        bool exists = true;
        SUBCASE("there") { fx.ScriptJson(kOtherItemPath, OtherItem()); }
        SUBCASE("deleted") {
            fx.ScriptStatus(kOtherItemPath, 404);
            exists = false;
        }
        const auto probe = client.ProbeIssueExists(cfg, "OPS-7");
        REQUIRE(probe.has_value());
        CHECK(probe.value() == exists);
    }
}

TEST_CASE("Plane AddIssueToSprint — a refusal is recorded in Backend Audit") {
    JiraCatalogHttpFixture fx;
    smatchet_tests::TestEnvGuard env;
    SaveLoopbackPlaneConfig(fx);
    ScriptProjectResolve(fx);
    fx.ScriptStatus(kCycleIssuesPath, 400, "POST");
    PlaneClient client;
    const smatchet_tests::AuditEventWindow audit;
    CHECK_FALSE(client.AddIssueToSprint(kIssueUuid, "c1").IsOk());
    bool read = false;
    const std::vector<nlohmann::json> failed = audit.FailedResults("issue_add_to_sprint", read);
    CHECK(read);
    CHECK(failed.size() == 1);
}

TEST_CASE("Plane asks for the re-read before an assignee write") { CHECK(PlaneClient().ReplacesAllAssignees()); }

TEST_CASE("Plane FetchIssueEditMeta — built-in fields only, with no request") {
    PlaneClient client;
    const auto meta = client.FetchIssueEditMeta(TrackerConfig(), "SMT-1");
    REQUIRE(meta.has_value());
    CHECK(meta.value().count("assignee") == 1);
    CHECK(meta.value().count("aaaaaaaa-1111-2222-3333-00000000c400") == 0);
}

TEST_CASE("Plane comments — post converts markdown to comment_html; fetch maps the envelope") {
    JiraCatalogHttpFixture fx;
    smatchet_tests::TestEnvGuard env;
    SaveLoopbackPlaneConfig(fx);
    ScriptProjectResolve(fx);
    PlaneClient client;
    const TrackerConfig cfg = LoopbackPlaneConfig(fx);

    SUBCASE("AddIssueCommentPlain POSTs comment_html to the work-item comments route") {
        HttpRequestCapture capture;
        fx.ScriptHandler(
            kCommentsPath,
            [&capture](const httplib::Request& req) {
                capture.Push(req.body);
                return nlohmann::json{{"id", "comment-1"}};
            },
            "POST");
        const TrackerError err = client.AddIssueCommentPlain(cfg, kIssueUuid, "some **bold** text");
        CHECK(err.IsOk());
        const std::vector<std::string> bodies = capture.Snapshot();
        REQUIRE(bodies.size() == 1);
        const nlohmann::json body = nlohmann::json::parse(bodies[0]);
        REQUIRE(body.contains("comment_html"));
        // MarkdownConvert renders to Plane's HTML subset — the text and the emphasis
        // must survive; the exact tag shape is the converter's contract, not ours.
        CHECK(body["comment_html"].get<std::string>().find("bold") != std::string::npos);
    }
    SUBCASE("a comment on an issue the grid has not loaded goes to the issue's own project") {
        fx.ScriptJson(kByKeyPath, OtherItem());
        fx.ScriptJson(kOtherItemPath + "comments/", nlohmann::json{{"id", "c"}}, "POST");
        CHECK(client.AddIssueCommentPlain(cfg, "OPS-7", "text").IsOk());
    }
    SUBCASE("a comment whose issue cannot be looked up was not sent") {
        fx.ScriptStatus(kByKeyPath, 403);
        const TrackerError err = client.AddIssueCommentPlain(cfg, "OPS-7", "text");
        CHECK(err.Kind == TrackerErrorKind::Auth);
        CHECK(err.RequestNotSent);
    }
    SUBCASE("missing config is a fail-fast Auth error with zero HTTP calls") {
        TrackerConfig blank;
        const TrackerError err = client.AddIssueCommentPlain(blank, kIssueUuid, "text");
        CHECK(err.Kind == TrackerErrorKind::Auth);
        CHECK(fx.RequestCount(kCommentsPath) == 0);
    }
    SUBCASE("FetchIssueComments unwraps the results envelope and maps rows") {
        fx.ScriptJson(kCommentsPath, nlohmann::json{{"results",
                                                     {{{"id", "c1"}, {"comment_html", "<p>first</p>"}},
                                                      {{"id", "c2"}, {"comment_html", "<p>second</p>"}}}}});
        const auto comments = client.FetchIssueComments(kIssueUuid);
        REQUIRE(comments.has_value());
        CHECK(comments.value().size() == 2);
    }
    SUBCASE("FetchIssueComments non-200 maps the status kind") {
        fx.ScriptStatus(kCommentsPath, 404);
        const auto comments = client.FetchIssueComments(kIssueUuid);
        REQUIRE_FALSE(comments.has_value());
        CHECK(comments.error().Kind == TrackerErrorKind::NotFound);
    }
}

// #2951: labels are edited as comma-joined text, so a label with a comma in its name arrives as its parts.
TEST_CASE("Plane BuildFieldPayload sends the id of a label with a comma in its name") {
    JiraCatalogHttpFixture fx;
    smatchet_tests::TestEnvGuard env;
    SaveLoopbackPlaneConfig(fx);
    ScriptProjectResolve(fx);
    fx.ScriptJson(std::string("/api/v1/workspaces/ws/projects/") + kProjectUuid + "/labels/",
                  nlohmann::json{{"results",
                                  {{{"id", "l-1"}, {"name", "bug, urgent"}},
                                   {{"id", "l-2"}, {"name", "new"}},
                                   {{"id", "l-3"}, {"name", "a"}},
                                   {{"id", "l-4"}, {"name", "a, b"}},
                                   {{"id", "l-5"}, {"name", "b"}}}}});
    PlaneClient client;
    REQUIRE(client.FetchFieldCatalog(LoopbackPlaneConfig(fx), "SMT").has_value());

    TrackerField labels;
    labels.Id = "labels";
    const auto built = client.BuildFieldPayload(labels, {"bug", "new", "urgent"});
    REQUIRE(built.has_value());
    CHECK(built.value() == nlohmann::json{{"labels", nlohmann::json::array({"l-2", "l-1"})}});

    // A command hands the whole text over as one value.
    const auto joined = client.BuildFieldPayload(labels, {"bug, urgent, new"});
    REQUIRE(joined.has_value());
    CHECK(joined.value() == built.value());
    const auto whole = client.BuildFieldPayload(labels, {"a, b"}); // names one label exactly
    REQUIRE(whole.has_value());
    CHECK(whole.value() == nlohmann::json{{"labels", nlohmann::json::array({"l-4"})}});

    for (const std::vector<std::string>& values : {std::vector<std::string>{"a", "b"}, {"a, b, new"}}) {
        const auto unclear = client.BuildFieldPayload(labels, values); // "a, b", or the two labels?
        REQUIRE_FALSE(unclear.has_value());
        CHECK(unclear.error().Detail.find("a, b") != std::string::npos);
    }
}
