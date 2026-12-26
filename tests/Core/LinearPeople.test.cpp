// The people side of the Linear client: the user search, and how a mention token (`[@Name](mention:<id>)`) reaches
// Linear, which makes a mention of a person's plain profile address. A real `LinearClient` is driven at an in-process
// loopback over real HTTP.

#include "ConfigManager.h"
#include "HttpRequestCapture.h"
#include "IssueDraft.h"
#include "JiraCatalogHttpFixture.h"
#include "LinearClient.h"
#include "PendingActionPolicyPure.h"
#include "TestEnvGuard.h"
#include "TrackerFieldSchema.h"

#include <doctest/doctest.h>

#include <nlohmann/json.hpp>

#include <string>
#include <vector>

using smatchet_tests::HttpRequestCapture;

namespace {

const char* const kGraphQl = "/graphql";
const std::string kJoId = "11111111-aaaa-bbbb-cccc-000000000001";
const std::string kGoneId = "22222222-aaaa-bbbb-cccc-000000000002";
const std::string kJoAddress = "https://linear.app/acme/profiles/jdoe";
const std::string kJoToken = "[@jdoe](mention:" + kJoId + ")";

nlohmann::json Person(const std::string& id, const std::string& shown, const std::string& address) {
    return nlohmann::json{{"id", id},       {"name", "Full " + shown}, {"displayName", shown}, {"email", ""},
                          {"url", address}, {"isAssignable", true},    {"isMentionable", true}};
}

nlohmann::json PeopleAnswer(const nlohmann::json& nodes) {
    return nlohmann::json{{"data", {{"users", {{"nodes", nodes}}}}}};
}

// Linear with one person, Jo. Keeps the variables of the people requests and the input of the writes.
struct LinearSite {
    JiraCatalogHttpFixture Http;
    HttpRequestCapture PeopleRequests;
    HttpRequestCapture Writes;
    nlohmann::json People = nlohmann::json::array({Person(kJoId, "jdoe", kJoAddress)});
    bool PeopleFail = false; // an internal error in the place of the people
    nlohmann::json Answer;   // when set, the answer to every request
    TrackerConfig Cfg;

    LinearSite() {
        Cfg = ConfigManager::Load();
        Cfg.TrackerType = "Linear";
        Cfg.LinearBaseUrl = "http://127.0.0.1:" + std::to_string(Http.Port()) + kGraphQl;
        Cfg.LinearApiKey = "loopback-key";
        Cfg.LinearTeamId = "team-uuid";
        ConfigManager::Save(Cfg); // creates and updates read the settings themselves
        Http.ScriptHandler(
            kGraphQl,
            [this](const httplib::Request& req) {
                if (!Answer.is_null()) {
                    return Answer;
                }
                const nlohmann::json body = nlohmann::json::parse(req.body);
                const std::string document = body.value("query", std::string());
                for (const char* const write : {"issueUpdate", "issueCreate", "commentCreate"}) {
                    if (document.find(write) != std::string::npos) {
                        Writes.Push(body["variables"]["input"].dump());
                        return nlohmann::json{
                            {"data", {{write, {{"success", true}, {"issue", {{"identifier", "ENG-9"}}}}}}}};
                    }
                }
                if (document.find("users(") != std::string::npos) {
                    PeopleRequests.Push(body["variables"].dump());
                    if (PeopleFail) {
                        return nlohmann::json{
                            {"errors", {{{"message", "oops"}, {"extensions", {{"code", "INTERNAL_SERVER_ERROR"}}}}}}};
                    }
                    return PeopleAnswer(People);
                }
                return nlohmann::json{{"data", {{"issue", {{"id", "issue-uuid"}}}}}};
            },
            "POST");
    }

    // The text in the only write so far.
    std::string Sent(const char* key) {
        const std::vector<std::string> writes = Writes.Snapshot();
        REQUIRE(writes.size() == 1);
        return nlohmann::json::parse(writes[0]).value(key, std::string("(none)"));
    }
};

std::string SentComment(LinearSite& site, LinearClient& client, const std::string& text) {
    CHECK(client.AddIssueCommentPlain(site.Cfg, "ENG-1", text).IsOk());
    return site.Sent("body");
}

} // namespace

TEST_CASE("Linear people — the user search asks the workspace by name, display name and email") {
    smatchet_tests::TestEnvGuard guard;
    LinearSite site;
    LinearClient client("http://bogus.invalid", "ctor-key");
    CHECK(client.SupportsMentions());

    SUBCASE("the display name is shown, since rows hold it; the full name stands in for an empty one") {
        nlohmann::json unnamed = Person(kGoneId, "", kJoAddress);
        unnamed["email"] = "ann@example.com";
        site.People.push_back(unnamed);
        const auto found = client.SearchUsersByQuery(site.Cfg, " jd ");
        REQUIRE(found.has_value());
        REQUIRE(found.value().size() == 2);
        CHECK(found.value()[0].AccountId == kJoId);
        CHECK(found.value()[0].DisplayName == "jdoe");
        CHECK(found.value()[1].DisplayName == "Full ");
        CHECK(found.value()[1].EmailAddress == "ann@example.com");
        const std::vector<std::string> asked = site.PeopleRequests.Snapshot();
        REQUIRE(asked.size() == 1);
        const nlohmann::json filter = nlohmann::json::parse(asked[0])["filter"]["or"];
        CHECK(filter == nlohmann::json::array({{{"name", {{"containsIgnoreCaseAndAccent", "jd"}}}},
                                               {{"displayName", {{"containsIgnoreCaseAndAccent", "jd"}}}},
                                               {{"email", {{"startsWithIgnoreCase", "jd"}}}}}));
    }
    SUBCASE("entries that are no person, or cannot be both assigned and mentioned, are left out") {
        nlohmann::json app = Person(kGoneId, "bot", kJoAddress);
        app["isMentionable"] = false;
        nlohmann::json viewer = Person(kGoneId, "viewer", kJoAddress);
        viewer["isAssignable"] = false;
        site.People = nlohmann::json::array({nullptr,
                                             7,
                                             nlohmann::json::object(),
                                             {{"id", 7}},
                                             app,
                                             viewer,
                                             Person("no uuid", "odd", kJoAddress),
                                             Person(kJoId, "jdoe", kJoAddress)});
        const auto found = client.SearchUsersByQuery(site.Cfg, "jd");
        REQUIRE(found.has_value());
        REQUIRE(found.value().size() == 1);
        CHECK(found.value()[0].AccountId == kJoId);
    }
    SUBCASE("nothing typed: nobody, and no request") {
        const auto found = client.SearchUsersByQuery(site.Cfg, "  ");
        REQUIRE(found.has_value());
        CHECK(found.value().empty());
        CHECK(site.Http.RequestCount(kGraphQl) == 0);
    }
}

TEST_CASE("Linear people — a failed user search keeps its kind") {
    smatchet_tests::TestEnvGuard guard;
    LinearSite site;
    LinearClient client("http://bogus.invalid", "ctor-key");
    TrackerErrorKind expected = TrackerErrorKind::Parse;

    SUBCASE("no key") {
        site.Cfg.LinearApiKey.clear();
        expected = TrackerErrorKind::Auth;
    }
    SUBCASE("unreachable") {
        site.Cfg.LinearBaseUrl = "http://127.0.0.1:1/graphql";
        expected = TrackerErrorKind::Transport;
    }
    SUBCASE("key refused") {
        site.Http.ScriptStatus(kGraphQl, 401, "POST");
        expected = TrackerErrorKind::Auth;
    }
    SUBCASE("a GraphQL error in a 200 answer") {
        site.Answer = nlohmann::json{{"errors", {{{"message", "bad filter"}}}}};
        expected = TrackerErrorKind::InvalidRequest;
    }
    SUBCASE("no list of people") { site.Answer = nlohmann::json{{"data", {{"users", nullptr}}}}; }
    SUBCASE("lists where objects belong") { site.Answer = nlohmann::json{{"data", nlohmann::json::array({1})}}; }

    const auto found = client.SearchUsersByQuery(site.Cfg, "jd");
    REQUIRE_FALSE(found.has_value());
    CHECK(found.error().Kind == expected);
    CHECK_FALSE(found.error().Detail.empty());
}

TEST_CASE("Linear people — a mention token is sent as the person's profile address") {
    smatchet_tests::TestEnvGuard guard;
    LinearSite site;
    LinearClient client(site.Cfg.LinearBaseUrl, "ctor-key");
    const std::string typed = "hi " + kJoToken + ", look";
    const std::string sent = "hi " + kJoAddress + ", look";

    SUBCASE("comment") { CHECK(SentComment(site, client, typed) == sent); }
    SUBCASE("description, also when it was queued with the token") {
        CHECK(client.UpdateIssueFields("ENG-1", nlohmann::json{{"description", typed}}).IsOk());
        CHECK(site.Sent("description") == sent);
    }
    SUBCASE("new issue") {
        IssueDraft draft;
        draft.FieldValues["summary"] = kJoToken; // Linear reads no Markdown in a title
        draft.FieldValues["description"] = typed;
        const auto payload = client.BuildCreatePayload(draft, {});
        REQUIRE(payload.has_value());
        CHECK(site.Http.RequestCount(kGraphQl) == 0); // building a payload makes no request
        CHECK(client.CreateIssue(payload.value()).has_value());
        CHECK(site.Sent("description") == sent);
        CHECK(site.Sent("title") == kJoToken);
    }
    const std::vector<std::string> asked = site.PeopleRequests.Snapshot();
    REQUIRE(asked.size() == 1);
    CHECK(nlohmann::json::parse(asked[0])["filter"] == nlohmann::json{{"id", {{"in", {kJoId}}}}});
}

TEST_CASE("Linear people — what a mention looks like next to other text") {
    smatchet_tests::TestEnvGuard guard;
    LinearSite site;
    LinearClient client(site.Cfg.LinearBaseUrl, "ctor-key");
    std::string typed;
    std::string sent;

    SUBCASE("text that would become part of the address is set apart") {
        typed = "a" + kJoToken + "'s " + kJoToken + kJoToken;
        sent = "a " + kJoAddress + " 's " + kJoAddress + " " + kJoAddress;
    }
    SUBCASE("parentheses, bold text and the end of a sentence stay as they are") {
        typed = "(" + kJoToken + ") **" + kJoToken + "** " + kJoToken + "?! " + kJoToken + ".";
        sent = "(" + kJoAddress + ") **" + kJoAddress + "** " + kJoAddress + "?! " + kJoAddress + ".";
    }
    SUBCASE("punctuation that text follows, and letters a name can end in, would name somebody else") {
        for (const char* const after :
             {".smith", ".Please", "...x", "_", "_old", "~", "-x", "/issues", "?x", "#x", "%41"}) {
            typed += kJoToken + after + " ";
            sent += kJoAddress + " " + after + " ";
        }
    }
    SUBCASE("a token in code is text") {
        typed = "`" + kJoToken + "` " + kJoToken;
        sent = "`" + kJoToken + "` " + kJoAddress;
    }
    SUBCASE("somebody Linear does not know, or an id of another tracker, is sent as the plain name") {
        typed = "[@Ann B](mention:" + kGoneId + ") [@octo](mention:octocat) " + kJoToken;
        sent = "Ann B octo " + kJoAddress;
    }
    SUBCASE("a plain name that is an address itself is none any more") {
        typed = "[@" + kJoAddress + "](mention:" + kGoneId + ")";
        sent = "https:  linear.app acme profiles jdoe";
    }
    SUBCASE("an answer that is no profile address is not put into the text") {
        typed = kJoToken;
        sent = "jdoe";
        SUBCASE("another site") { site.People[0]["url"] = "https://evil.example/acme/profiles/jdoe"; }
        SUBCASE("more than an address") { site.People[0]["url"] = kJoAddress + ") [x](https://evil.example"; }
        SUBCASE("another page") { site.People[0]["url"] = "https://linear.app/acme/settings"; }
        SUBCASE("too long") { site.People[0]["url"] = kJoAddress + std::string(600, 'x'); }
        SUBCASE("no text") { site.People[0]["url"] = 7; }
    }
    CHECK(SentComment(site, client, typed) == sent);
}

TEST_CASE("Linear people — text without a person to look up needs no extra request") {
    smatchet_tests::TestEnvGuard guard;
    LinearSite site;
    LinearClient client(site.Cfg.LinearBaseUrl, "ctor-key");
    std::string typed = "plain **text**";
    std::string sent = typed;
    SUBCASE("no mention") {}
    SUBCASE("only an id of another tracker") {
        typed = "[@octo](mention:octocat)";
        sent = "octo";
    }
    SUBCASE("a mention inside code") {
        typed = "`" + kJoToken + "`";
        sent = typed;
    }
    CHECK(SentComment(site, client, typed) == sent);
    CHECK(site.PeopleRequests.Snapshot().empty());
}

TEST_CASE("Linear people — a write whose people cannot be looked up is not sent, and can wait") {
    smatchet_tests::TestEnvGuard guard;
    LinearSite site;
    LinearClient client(site.Cfg.LinearBaseUrl, "ctor-key");
    site.Http.ScriptStatus(kGraphQl, 503, "POST");
    TrackerError error;
    SUBCASE("description") { error = client.UpdateIssueFields("ENG-1", nlohmann::json{{"description", kJoToken}}); }
    SUBCASE("new issue") {
        const auto created =
            client.CreateIssue(nlohmann::json{{"teamId", "team-uuid"}, {"title", "t"}, {"description", kJoToken}});
        REQUIRE_FALSE(created.has_value());
        error = created.error();
    }
    CHECK(error.Kind == TrackerErrorKind::ServerError);
    CHECK(error.ProvablyNotApplied());
    CHECK(site.Http.RequestCount(kGraphQl) == 1);
}

TEST_CASE("Linear people — a comment whose issue is found but whose people are not is not sent, and can wait") {
    smatchet_tests::TestEnvGuard guard;
    LinearSite site;
    LinearClient client(site.Cfg.LinearBaseUrl, "ctor-key");
    site.People = nullptr; // an unreadable list
    TrackerErrorKind kind = TrackerErrorKind::Parse;
    SUBCASE("no list") {}
    SUBCASE("Linear's own failure") {
        site.PeopleFail = true;
        kind = TrackerErrorKind::ServerError;
    }
    const TrackerError error = client.AddIssueCommentPlain(site.Cfg, "ENG-1", kJoToken);
    CHECK(error.Kind == kind);
    CHECK(error.ProvablyNotApplied());
    CHECK(site.Http.RequestCount(kGraphQl) == 2); // the issue, then the people
    CHECK(site.PeopleRequests.Snapshot().size() == 1);
    CHECK(site.Writes.Snapshot().empty());
}

TEST_CASE("Linear people — a person seen in this session is shown as Linear will show them, but asked for anew") {
    smatchet_tests::TestEnvGuard guard;
    LinearSite site;
    LinearClient client(site.Cfg.LinearBaseUrl, "ctor-key");
    TrackerField description;
    description.Id = "description";
    TrackerField summary;
    summary.Id = "summary";
    CHECK(client.ResolveDisplayValue("description", &description, kJoToken) == kJoToken); // not known yet
    REQUIRE(client.SearchUsersByQuery(site.Cfg, "jd").has_value());

    CHECK(client.ResolveDisplayValue("description", &description, kJoToken) == kJoAddress);
    CHECK(client.ResolveDisplayValue("description", nullptr, kJoToken) == kJoAddress);
    CHECK(client.ResolveDisplayValue("summary", &summary, kJoToken) == kJoToken);
    const std::string unknown = "[@Ann \\[B\\]](mention:" + kGoneId + ")";
    CHECK(client.ResolveDisplayValue("description", &description, unknown) == unknown);
    const auto payload = client.BuildFieldPayload(description, {kJoToken});
    REQUIRE(payload.has_value());
    CHECK(payload.value()["description"].get<std::string>() == kJoToken); // the queue keeps the id, not the name

    // The name moved on, or the key is of another workspace now.
    std::string sent = "https://linear.app/acme/profiles/jo-new";
    SUBCASE("another name") { site.People[0]["url"] = sent; }
    SUBCASE("nobody there") {
        site.People = nlohmann::json::array();
        sent = "jdoe";
    }
    CHECK(SentComment(site, client, kJoToken) == sent);
}

TEST_CASE("Linear people — a mention in a comment that is read back is a name again") {
    smatchet_tests::TestEnvGuard guard;
    LinearSite site;
    LinearClient client(site.Cfg.LinearBaseUrl, "ctor-key");
    std::string stored;
    std::string shown;
    SUBCASE("the address") {
        stored = "hi " + kJoAddress + ", look at " + kJoAddress + ".";
        shown = "hi @jdoe, look at @jdoe.";
    }
    SUBCASE("a link to it") {
        stored = "hi [jdoe](" + kJoAddress + ") and [Alice](" + kJoAddress + ")"; // not Alice, whatever the text says
        shown = "hi @jdoe and @jdoe";
    }
    SUBCASE("other addresses stay") {
        stored = "https://linear.app/acme/issue/ENG-1 " + kJoAddress + "/issues https://linear.app/acme/profiles/ " +
                 "](" + kJoAddress + ") https://linear.app/";
        shown = stored;
        const std::size_t bare = shown.find("](" + kJoAddress) + 2;
        shown.replace(bare, kJoAddress.size(), "@jdoe"); // no link text, so it is only an address
    }
    nlohmann::json answer;
    answer["data"]["issue"]["comments"]["nodes"] =
        nlohmann::json::array({{{"id", "c1"}, {"body", stored}, {"createdAt", "2026-01-01T00:00:00.000Z"}}});
    site.Answer = answer;
    const auto comments = client.FetchIssueComments("ENG-1");
    REQUIRE(comments.has_value());
    REQUIRE(comments.value().size() == 1);
    CHECK(comments.value()[0].Body == shown);
}

TEST_CASE("Linear people — a queued comment with a mention is recognised once it was posted, whatever follows it") {
    smatchet_tests::TestEnvGuard guard;
    for (const char* const after : {"",  " ", ".", ",", ":", "!", "?", "?!", "...", ")", ") ?",
                                    "*", "_", "~", "'", "/", "#", ";", "-",  "?x",  ".x"}) {
        CAPTURE(after);
        LinearSite site;
        LinearClient client(site.Cfg.LinearBaseUrl, "ctor-key");
        const std::string typed = "can you look " + kJoToken + after + " thanks";
        const nlohmann::json stored = {
            {"id", "c1"}, {"body", SentComment(site, client, typed)}, {"createdAt", "2026-01-01T00:00:00.000Z"}};
        site.Answer["data"]["issue"]["comments"]["nodes"].push_back(stored);
        const auto comments = client.FetchIssueComments("ENG-1");
        REQUIRE(comments.has_value());
        REQUIRE(comments.value().size() == 1);
        CHECK(comments.value()[0].Body.find("linear.app") == std::string::npos);
        CHECK(smatchet::pendingaction::CommentAlreadyPosted(comments.value(), typed, 1767225600));
    }
}
