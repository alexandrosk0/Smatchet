// TEST_COVERAGE_GAP_MAP.md Tier 2 (coverage-gap-tier2-backend-shell-fixtures.md Slice 3) —
// fixture coverage for the `PlaneIssueMutation.cpp` write shell (the audit's data-loss
// class: field PATCH, issue POST, comment POST). A real `PlaneClient` is driven at an
// in-process httplib loopback over real cpr HTTP. The cfg-less paths (UpdateIssueFields /
// CreateIssue / FetchIssueComments) resolve from on-disk ConfigManager, so those cases
// run under TestEnvGuard with the loopback config saved to the guard's private dir.
// Characterization tests — they pin CURRENT behaviour of the shipped shell.

#include "HttpRequestCapture.h"
#include "IssueDraft.h"
#include "JiraCatalogHttpFixture.h"
#include "MarkdownConvert.h"
#include "PlaneClient.h"
#include "TrackerFieldPayloadPure.h"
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
    SUBCASE("visual key not in the key→UUID cache is InvalidRequest with the refresh hint") {
        const TrackerError err = client.UpdateIssueFields("SMT-7", nlohmann::json{{"name", "x"}});
        CHECK(err.Kind == TrackerErrorKind::InvalidRequest);
        CHECK(err.Detail.find("Could not resolve Plane visual key 'SMT-7'") != std::string::npos);
        CHECK(fx.RequestCount(kItemPath) == 0);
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

TEST_CASE("Plane create payload — C4: custom (UUID) properties are serialized, not dropped") {
    // No fixture/env guard: BuildCreatePayload is a pure member (no HTTP, no ConfigManager).
    PlaneClient client;

    const char* kCustomUuid = "aaaaaaaa-1111-2222-3333-00000000c400";
    TrackerField custom;
    custom.Id = kCustomUuid;
    custom.Name = "Story Points";
    custom.Family = TrackerFieldFamily::Number;
    custom.Type = "number";
    custom.IsCustom = true;
    const std::vector<TrackerField> catalog{custom};

    SUBCASE("a filled custom rides under properties.<uuid> next to the core fields") {
        IssueDraft draft;
        draft.FieldValues["summary"] = "with customs";
        draft.FieldValues[kCustomUuid] = "8";
        const auto payload = client.BuildCreatePayload(draft, catalog);
        REQUIRE(payload.has_value());
        CHECK(payload.value()["name"] == "with customs");
        REQUIRE(payload.value().contains("properties"));
        CHECK(payload.value()["properties"][kCustomUuid].get<double>() == doctest::Approx(8.0));
    }
    SUBCASE("a core-only draft keeps the pre-C4 wire shape — no properties key") {
        IssueDraft draft;
        draft.FieldValues["summary"] = "plain";
        const auto payload = client.BuildCreatePayload(draft, catalog);
        REQUIRE(payload.has_value());
        CHECK_FALSE(payload.value().contains("properties"));
    }
    SUBCASE("an invalid custom value aborts the build as InvalidRequest — visible, not silent") {
        IssueDraft draft;
        draft.FieldValues[kCustomUuid] = "a lot";
        const auto payload = client.BuildCreatePayload(draft, catalog);
        REQUIRE_FALSE(payload.has_value());
        CHECK(payload.error().Kind == TrackerErrorKind::InvalidRequest);
        CHECK(payload.error().Detail.find("Story Points") != std::string::npos);
    }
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

TEST_CASE("Plane description edit: only the caller says whether the text is HTML or Markdown (#3314)") {
    PlaneClient client;
    TrackerField field;
    field.Id = "description";
    const auto build = [&client, &field](const std::vector<std::string>& values) {
        auto built = client.BuildFieldPayload(field, values);
        REQUIRE(built.has_value());
        return built.value();
    };
    // Markdown that starts with a tag, as a description holding the text "<b>x</b>" is edited, was sent as HTML.
    CHECK(build({"<b>x</b>"}) == nlohmann::json{{"description_html", "<p>&lt;b&gt;x&lt;/b&gt;</p>"}});
    CHECK(build({}) == nlohmann::json{{"description_html", ""}});
    // Text that looks like HTML stays text from the tracker through an edit and back.
    for (const char* stored : {"<p>&lt;i&gt;x&lt;/i&gt;</p>", "<p>\t&lt;i&gt;x&lt;/i&gt;</p><p>hello</p>"}) {
        CAPTURE(stored);
        const std::string sent =
            build({MarkdownConvert::HtmlSubsetToMarkdown(stored, nullptr)})["description_html"].get<std::string>();
        CHECK(sent.find("&lt;i&gt;x&lt;/i&gt;") != std::string::npos);
        CHECK(sent.find("<i>") == std::string::npos);
    }

    // Raw HTML with text typed above the first tag was escaped into visible tags.
    const std::string raw = "Intro line\n<p>x</p><iframe src=\"y\"></iframe>";
    nlohmann::json payload = build({raw});
    REQUIRE(TrackerFieldPayloadPure::SetHtmlValue("description", raw, payload));
    CHECK(payload == nlohmann::json{{"description_html", raw}});

    // A field without HTML keeps the value the builder made.
    field.Id = "summary";
    nlohmann::json name = build({"<b>x</b>"});
    CHECK_FALSE(TrackerFieldPayloadPure::SetHtmlValue("summary", "<b>x</b>", name));
    CHECK(name == nlohmann::json{{"name", "<b>x</b>"}});
}
