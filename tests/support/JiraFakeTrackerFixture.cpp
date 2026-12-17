// Slice 2 of deterministic-jira-test-backend — Jira fixture
// parser/configurator implementation. See JiraFakeTrackerFixture.h for the contract.

#include "JiraFakeTrackerFixture.h"

#include "FakeNetworkSwitch.h"
#include "ITrackerCollaboration.h"
#include "JiraIssueMappingPure.h"
#include "Tracker/TrackerFieldSchema.h"

#include <fstream>
#include <future>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <utility>

namespace smatchet_tests {

namespace {

TrackerReachabilityProbeKind ParseReachabilityKind(const std::string& kind) {
    if (kind == "AuthenticatedReachable")
        return TrackerReachabilityProbeKind::AuthenticatedReachable;
    if (kind == "ReachableAuthOrConfigError")
        return TrackerReachabilityProbeKind::ReachableAuthOrConfigError;
    if (kind == "ServiceUnavailable")
        return TrackerReachabilityProbeKind::ServiceUnavailable;
    if (kind == "TransportDown")
        return TrackerReachabilityProbeKind::TransportDown;
    throw std::runtime_error("JiraFakeTrackerFixture: unknown reachability kind: " + kind);
}

// "fetchErrorKind" -> the TrackerError factory of that kind, with the fetch's error text as its detail. No kind
// named: no structured error (the fetch keeps its plain error text, as before the key existed).
TrackerError ParseFetchErrorKind(const std::string& kind, const std::string& detail) {
    if (kind.empty())
        return TrackerError();
    if (kind == "Auth")
        return TrackerErrorAuth(detail, 401);
    if (kind == "Transport")
        return TrackerErrorTransport(detail);
    if (kind == "InvalidRequest")
        return TrackerErrorInvalidRequest(detail, 400);
    if (kind == "ServerError")
        return TrackerErrorServer(detail, 500);
    if (kind == "RateLimited")
        return TrackerErrorRateLimited(detail);
    throw std::runtime_error("JiraFakeTrackerFixture: unknown fetchErrorKind: " + kind);
}

// One process-wide gate for the updateIssueFields hold: a held call waits on Future until
// ReleaseUpdateIssueFieldsHold makes it ready.
struct UpdateIssueFieldsHoldGate {
    std::mutex Mutex;
    std::unique_ptr<std::promise<void>> Promise;
    std::shared_future<void> Future;
};

UpdateIssueFieldsHoldGate& HoldGate() {
    static UpdateIssueFieldsHoldGate gate;
    return gate;
}

std::shared_future<void> ArmUpdateIssueFieldsHold() {
    UpdateIssueFieldsHoldGate& gate = HoldGate();
    std::lock_guard<std::mutex> lock(gate.Mutex);
    if (!gate.Promise) {
        gate.Promise = std::make_unique<std::promise<void>>();
        gate.Future = gate.Promise->get_future().share();
    }
    return gate.Future;
}

// {"accountId", "displayName", "email"} -> TrackerUser (missing keys stay empty).
TrackerUser ParseFixtureUser(const nlohmann::json& userJson) {
    TrackerUser user;
    user.AccountId = userJson.value("accountId", std::string());
    user.DisplayName = userJson.value("displayName", std::string());
    user.EmailAddress = userJson.value("email", std::string());
    return user;
}

// {"<key>": [user, ...]} -> key -> users; entries that are not arrays are skipped.
std::unordered_map<std::string, std::vector<TrackerUser>> ParseUsersByKey(const nlohmann::json& object) {
    std::unordered_map<std::string, std::vector<TrackerUser>> out;
    for (auto it = object.begin(); it != object.end(); ++it) {
        if (!it.value().is_array()) {
            continue;
        }
        std::vector<TrackerUser> users;
        for (const auto& userJson : it.value()) {
            users.push_back(ParseFixtureUser(userJson));
        }
        out[it.key()] = std::move(users);
    }
    return out;
}

FakeNetworkMode ParseNetworkMode(const std::string& mode) {
    if (mode == "Up")
        return FakeNetworkMode::Up;
    if (mode == "TransportDown")
        return FakeNetworkMode::TransportDown;
    if (mode == "ServiceUnavailable")
        return FakeNetworkMode::ServiceUnavailable;
    throw std::runtime_error("JiraFakeTrackerFixture: unknown network mode: " + mode);
}

// `[{"ok": true}, {"ok": false, "kind": "transport" | "rejected", "error": "..."}]`: "transport" is a lost
// reply (the request may have landed), "rejected" a final 4xx.
void ParseAttachmentReplies(const nlohmann::json& mutations, const char* key, std::vector<TrackerError>& out) {
    if (!mutations.contains(key) || !mutations[key].is_array()) {
        return;
    }
    for (const auto& entry : mutations[key]) {
        if (entry.value("ok", true)) {
            out.push_back(TrackerError::Ok());
            continue;
        }
        const std::string kind = entry.value("kind", std::string("rejected"));
        const std::string error = entry.value("error", std::string("fixture error"));
        if (kind == "transport") {
            out.push_back(TrackerErrorTransport(error));
        } else if (kind == "rejected") {
            out.push_back(TrackerErrorInvalidRequest(error, 400));
        } else {
            throw std::runtime_error("JiraFakeTrackerFixture: unknown attachment reply kind: " + kind);
        }
    }
}

TrackerFieldFamily ParseFieldFamily(const std::string& family) {
    if (family == "Text")
        return TrackerFieldFamily::Text;
    if (family == "Number")
        return TrackerFieldFamily::Number;
    if (family == "Date")
        return TrackerFieldFamily::Date;
    if (family == "DateTime")
        return TrackerFieldFamily::DateTime;
    if (family == "Labels")
        return TrackerFieldFamily::Labels;
    if (family == "UserSingle")
        return TrackerFieldFamily::UserSingle;
    if (family == "UserMulti")
        return TrackerFieldFamily::UserMulti;
    if (family == "SelectSingle")
        return TrackerFieldFamily::SelectSingle;
    if (family == "SelectMulti")
        return TrackerFieldFamily::SelectMulti;
    if (family == "CascadingSelect")
        return TrackerFieldFamily::CascadingSelect;
    if (family == "StructuredSingle")
        return TrackerFieldFamily::StructuredSingle;
    if (family == "StructuredMulti")
        return TrackerFieldFamily::StructuredMulti;
    if (family == "Sprint")
        return TrackerFieldFamily::Sprint;
    if (family == "Status")
        return TrackerFieldFamily::Status;
    if (family == "IssueType")
        return TrackerFieldFamily::IssueType;
    return TrackerFieldFamily::Unknown;
}

} // namespace

JiraFakeTrackerFixture JiraFakeTrackerFixture::LoadFromFile(const std::string& path) {
    std::ifstream f(path);
    if (!f.is_open()) {
        throw std::runtime_error("JiraFakeTrackerFixture: cannot open fixture file: " + path);
    }
    std::string content((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    return LoadFromString(content);
}

JiraFakeTrackerFixture JiraFakeTrackerFixture::LoadFromString(const std::string& json) {
    nlohmann::json root;
    try {
        root = nlohmann::json::parse(json);
    } catch (const std::exception& ex) {
        throw std::runtime_error(std::string("JiraFakeTrackerFixture: JSON parse failed: ") + ex.what());
    }
    return ParseJson(root);
}

JiraFakeTrackerFixture JiraFakeTrackerFixture::ParseJson(const nlohmann::json& root) {
    JiraFakeTrackerFixture fixture;

    // Reachability
    if (root.contains("reachability") && root["reachability"].is_object()) {
        const auto& r = root["reachability"];
        fixture.reachabilityKind_ = ParseReachabilityKind(r.value("kind", std::string("AuthenticatedReachable")));
        fixture.reachabilityDiagnostic_ = r.value("diagnostic", std::string());
    }
    fixture.browseUrlBase_ = root.value("browseUrlBase", std::string());

    // Fetch scripts
    if (root.contains("fetches") && root["fetches"].is_array()) {
        for (const auto& fetchEntry : root["fetches"]) {
            JiraFixtureFetch fetch;
            fetch.FullSyncCompleted = fetchEntry.value("fullSyncCompleted", true);
            fetch.Warning = fetchEntry.value("warning", std::string());
            fetch.FetchError = fetchEntry.value("fetchError", std::string());
            fetch.FetchErrorStructured =
                ParseFetchErrorKind(fetchEntry.value("fetchErrorKind", std::string()), fetch.FetchError);

            // Prefer jiraSearchPages (runs through the shared mapper) over cachedTickets.
            if (fetchEntry.contains("jiraSearchPages") && fetchEntry["jiraSearchPages"].is_array()) {
                const std::vector<std::string> selectedFields = fetchEntry.value(
                    "selectedFields", std::vector<std::string>{"summary", "status", "priority", "assignee"});
                auto noComments = [](const std::string&, nlohmann::json&) -> bool { return false; };
                for (const auto& page : fetchEntry["jiraSearchPages"]) {
                    if (!page.contains("issues") || !page["issues"].is_array()) {
                        continue;
                    }
                    for (const auto& issue : page["issues"]) {
                        smatchet::jira::AppendCachedTicketFromJiraSearchIssue(issue, selectedFields, noComments,
                                                                              fetch.Tickets);
                    }
                }
            } else if (fetchEntry.contains("cachedTickets") && fetchEntry["cachedTickets"].is_array()) {
                for (const auto& ct : fetchEntry["cachedTickets"]) {
                    CachedTicket ticket;
                    ticket.id = ct.value("id", std::string());
                    if (ct.contains("fields") && ct["fields"].is_object()) {
                        for (auto it = ct["fields"].begin(); it != ct["fields"].end(); ++it) {
                            if (it.value().is_string()) {
                                ticket.fieldValues[it.key()] = it.value().get<std::string>();
                            } else {
                                ticket.fieldValues[it.key()] = it.value().dump();
                            }
                        }
                    }
                    fetch.Tickets.push_back(std::move(ticket));
                }
            }
            fixture.fetches_.push_back(std::move(fetch));
        }
    }

    // Mutation scripts
    // Rows only a keyed fetch returns: an issue that left the view can still be read by its key.
    if (root.contains("keyedOnlyTickets") && root["keyedOnlyTickets"].is_array()) {
        for (const auto& ct : root["keyedOnlyTickets"]) {
            CachedTicket ticket;
            ticket.id = ct.value("id", std::string());
            if (ct.contains("fields") && ct["fields"].is_object()) {
                for (auto it = ct["fields"].begin(); it != ct["fields"].end(); ++it) {
                    if (it.value().is_string()) {
                        ticket.fieldValues[it.key()] = it.value().get<std::string>();
                    }
                }
            }
            fixture.keyedOnlyTickets_.push_back(std::move(ticket));
        }
    }

    if (root.contains("mutations") && root["mutations"].is_object()) {
        const auto& m = root["mutations"];
        if (m.contains("updateIssueFields") && m["updateIssueFields"].is_array()) {
            for (const auto& entry : m["updateIssueFields"]) {
                ScriptedReply r;
                r.Ok = entry.value("ok", true);
                r.Error = entry.value("error", std::string());
                fixture.holdUpdateIssueFields_ = fixture.holdUpdateIssueFields_ || entry.value("hold", false);
                fixture.updateIssueFieldsReplies_.push_back(std::move(r));
            }
        }
        ParseAttachmentReplies(m, "uploadAttachment", fixture.uploadAttachmentReplies_);
        ParseAttachmentReplies(m, "listAttachments", fixture.listAttachmentsReplies_);
        if (m.contains("createIssue") && m["createIssue"].is_array()) {
            for (const auto& entry : m["createIssue"]) {
                ScriptedReply r;
                r.Ok = entry.value("ok", true);
                r.IssueKey = r.Ok ? entry.value("issueKey", std::string("FIXTURE-1")) : std::string();
                r.Error = r.Ok ? std::string() : entry.value("error", std::string("fixture error"));
                fixture.createIssueReplies_.push_back(std::move(r));
            }
        }
    }

    // Network mode (optional). Unknown modes throw, like unknown reachability kinds.
    if (root.contains("network") && root["network"].is_object()) {
        fixture.hasNetworkMode_ = true;
        fixture.networkMode_ = ParseNetworkMode(root["network"].value("mode", std::string("Up")));
    }

    // Field catalog from the existing "catalog.fields" key (scripted on the client only when non-empty).
    if (root.contains("catalog") && root["catalog"].is_object()) {
        const auto& catalog = root["catalog"];
        if (catalog.contains("fields") && catalog["fields"].is_array()) {
            for (const auto& fieldJson : catalog["fields"]) {
                TrackerField field;
                field.Id = fieldJson.value("id", std::string());
                field.Name = fieldJson.value("name", std::string());
                field.Type = fieldJson.value("type", std::string("option")); // "date" / "datetime" for a typed field
                field.Family = ParseFieldFamily(fieldJson.value("family", std::string("Unknown")));

                // Parse options (status field options, etc.)
                if (fieldJson.contains("options") && fieldJson["options"].is_array()) {
                    for (const auto& optJson : fieldJson["options"]) {
                        TrackerFieldOption opt;
                        opt.Id = optJson.value("id", std::string());
                        opt.Value = optJson.value("value", std::string());
                        field.AllowedValues.push_back(opt.Value);
                        field.AllowedValueOptions.push_back(std::move(opt));
                    }
                }
                fixture.fields_.push_back(std::move(field));
            }
        }
        if (catalog.contains("users") && catalog["users"].is_array()) {
            for (const auto& userJson : catalog["users"]) {
                fixture.users_.push_back(ParseFixtureUser(userJson));
            }
        }
    }

    // Per-project component options (optional): {"PROJ": [{"id", "name", "description"}]}.
    if (root.contains("projectComponents") && root["projectComponents"].is_object()) {
        for (auto it = root["projectComponents"].begin(); it != root["projectComponents"].end(); ++it) {
            if (!it.value().is_array()) {
                continue;
            }
            std::vector<TrackerFieldOption> options;
            for (const auto& componentJson : it.value()) {
                TrackerFieldOption option;
                option.Id = componentJson.value("id", std::string());
                option.Value = componentJson.value("name", std::string());
                option.SecondaryValue = componentJson.value("description", std::string());
                options.push_back(std::move(option));
            }
            fixture.projectComponentsByKey_[it.key()] = std::move(options);
        }
    }

    // Project list (optional): [{"id", "key", "name"}] — what ListProjectsTyped returns.
    if (root.contains("projects") && root["projects"].is_array()) {
        for (const auto& projectJson : root["projects"]) {
            RemoteProject project;
            project.id = projectJson.value("id", std::string());
            project.key = projectJson.value("key", std::string());
            project.displayName = projectJson.value("name", std::string());
            fixture.projects_.push_back(std::move(project));
        }
    }

    // Issue transitions (optional)
    if (root.contains("transitions") && root["transitions"].is_object()) {
        for (auto it = root["transitions"].begin(); it != root["transitions"].end(); ++it) {
            const std::string& issueKey = it.key();
            if (it.value().is_array()) {
                std::vector<TrackerFieldOption> transitions;
                for (const auto& transJson : it.value()) {
                    TrackerFieldOption trans;
                    trans.Id = transJson.value("id", std::string());
                    trans.Value = transJson.value("name", std::string());
                    transitions.push_back(std::move(trans));
                }
                fixture.issueTransitionsByIssueId_[issueKey] = std::move(transitions);
            }
        }
    }

    // Issue comments (optional)
    if (root.contains("comments") && root["comments"].is_object()) {
        for (auto it = root["comments"].begin(); it != root["comments"].end(); ++it) {
            const std::string& issueKey = it.key();
            if (it.value().is_array()) {
                std::vector<TrackerIssueComment> comments;
                for (const auto& commentJson : it.value()) {
                    TrackerIssueComment comment;
                    comment.Id = commentJson.value("id", std::string());
                    comment.Author = commentJson.value("author", std::string());
                    comment.Body = commentJson.value("body", std::string());
                    comment.CreatedAtSec = commentJson.value("createdAtSec", std::int64_t(0));
                    comment.UpdatedAtSec = commentJson.value("updatedAtSec", comment.CreatedAtSec);
                    comments.push_back(std::move(comment));
                }
                fixture.issueCommentsByIssueKey_[issueKey] = std::move(comments);
            }
        }
    }

    // Issue watchers (optional): {"KEY-1": [user, ...]}.
    if (root.contains("watchers") && root["watchers"].is_object()) {
        fixture.issueWatchersByIssueKey_ = ParseUsersByKey(root["watchers"]);
    }

    // The activity role's groups (optional): {"<accountId>": ["group", ...]} and
    // {"<group>": [user, ...]}.
    if (root.contains("userGroups") && root["userGroups"].is_object()) {
        for (auto it = root["userGroups"].begin(); it != root["userGroups"].end(); ++it) {
            if (!it.value().is_array()) {
                continue;
            }
            std::vector<std::string> names;
            for (const auto& name : it.value()) {
                if (name.is_string()) {
                    names.push_back(name.get<std::string>());
                }
            }
            fixture.userGroupNamesByAccountId_[it.key()] = std::move(names);
        }
    }
    if (root.contains("groupMembers") && root["groupMembers"].is_object()) {
        fixture.groupMembersByGroup_ = ParseUsersByKey(root["groupMembers"]);
    }

    return fixture;
}

void JiraFakeTrackerFixture::Configure(FakeTrackerClient& client) const {
    // Every fixture client honours the process-wide network switch. The switch is only set when the
    // fixture names a mode: the app can create a fresh client mid-test (backend re-init), and that
    // must not silently undo a test's outage. Tests restore it with ScopedFakeNetworkReset.
    client.AttachNetwork(&GlobalFakeNetwork());
    if (hasNetworkMode_) {
        GlobalFakeNetwork().Set(networkMode_);
    }

    client.SetReachabilityResult(reachabilityKind_, reachabilityDiagnostic_);
    client.SetBrowseUrlBase(browseUrlBase_);

    for (const auto& fetch : fetches_) {
        if (fetch.FetchErrorStructured.IsOk()) {
            client.EnqueueFetchResult(fetch.Tickets, fetch.FullSyncCompleted, fetch.FetchError, fetch.Warning);
        } else {
            client.EnqueueFetchResultWithError(fetch.Tickets, fetch.FullSyncCompleted, fetch.FetchErrorStructured,
                                               fetch.Warning);
        }
    }

    // Make the final scripted fetch the sticky static fallback. The production streaming-sync
    // path can fire more times than a fixture scripts (deferred initial auto-sync on first Draw
    // PLUS each test's explicit SyncWithBackend, all sharing one backend instance). Without a
    // fallback, the FakeTrackerClient returns an EMPTY result with FullSyncCompleted=true once
    // the queue drains — which the real sync interprets as "all issues deleted server-side" and
    // stale-prunes the previously-loaded tickets to nothing. Mirroring a real backend (idempotent
    // re-fetch returns the same steady-state issue set) by replaying the last scripted fetch keeps
    // re-syncs stable.
    if (!fetches_.empty()) {
        const JiraFixtureFetch& last = fetches_.back();
        client.SetFetchIssuesResult(last.Tickets, last.FullSyncCompleted, last.FetchError, last.Warning);
        if (!last.FetchErrorStructured.IsOk()) {
            client.SetFetchIssuesError(last.FetchErrorStructured); // the sticky re-fetch keeps the failure's kind
        }
        // A keyed fetch (the offline-replay conflict re-check, the parent top-up) answers from the same
        // steady-state issue set, filtered to the requested keys, as a real tracker does. Without it a
        // replayed edit could never read the server value and would stay parked as "unverified".
        std::vector<CachedTicket> keyed = last.Tickets;
        keyed.insert(keyed.end(), keyedOnlyTickets_.begin(), keyedOnlyTickets_.end());
        client.SetFetchIssuesForKeysResult(true, keyed);
    }

    if (holdUpdateIssueFields_) {
        client.HoldUpdateIssueFields(ArmUpdateIssueFieldsHold());
    }
    for (const auto& reply : updateIssueFieldsReplies_) {
        if (reply.Ok) {
            client.EnqueueUpdateIssueFieldsSuccess();
        } else {
            client.EnqueueUpdateIssueFieldsFailure(reply.Error);
        }
    }

    for (const auto& reply : uploadAttachmentReplies_) {
        client.EnqueueUploadAttachmentResult(reply);
    }
    for (const auto& reply : listAttachmentsReplies_) {
        client.EnqueueListAttachmentsResult(reply);
    }

    for (const auto& reply : createIssueReplies_) {
        if (reply.Ok) {
            client.EnqueueCreateIssueSuccess(reply.IssueKey);
        } else {
            client.EnqueueCreateIssueFailure(reply.Error);
        }
    }

    // Apply field catalog if present
    if (!fields_.empty()) {
        TrackerFieldCatalogResult catalogResult;
        catalogResult.Fields = fields_;
        catalogResult.Users = users_;
        client.SetFieldCatalogResult(catalogResult);
    }
    for (const auto& entry : projectComponentsByKey_) {
        client.SetProjectComponentsSuccess(entry.first, entry.second);
    }
    if (!projects_.empty()) {
        client.SetProjects(projects_);
    }

    // Scripted transitions also turn on the SupportsIssueTransitions capability, as JiraClient reports
    // it; without it IssueTransitionsCacheService skips the fetch entirely.
    if (!issueTransitionsByIssueId_.empty()) {
        client.SetSupportsIssueTransitions(true);
    }
    for (const auto& entry : issueTransitionsByIssueId_) {
        client.SetIssueTransitions(entry.first, entry.second);
    }

    // Comments and watchers live on ITrackerCollaboration, so scripting either turns that role on.
    if (!issueCommentsByIssueKey_.empty() || !issueWatchersByIssueKey_.empty()) {
        client.EnableCollaboration(true);
    }
    for (const auto& entry : issueCommentsByIssueKey_) {
        client.SetIssueComments(entry.first, entry.second);
    }
    for (const auto& entry : issueWatchersByIssueKey_) {
        client.SetIssueWatchers(entry.first, entry.second);
    }

    // Groups live on ITrackerActivity (the User Info window's Activity and Groups sections).
    if (!userGroupNamesByAccountId_.empty() || !groupMembersByGroup_.empty()) {
        client.EnableActivity(true);
    }
    for (const auto& entry : userGroupNamesByAccountId_) {
        client.SetUserGroupNames(entry.first, entry.second);
    }
    for (const auto& entry : groupMembersByGroup_) {
        client.SetGroupMembers(entry.first, entry.second);
    }
}

void JiraFakeTrackerFixture::ReleaseUpdateIssueFieldsHold() {
    UpdateIssueFieldsHoldGate& gate = HoldGate();
    std::lock_guard<std::mutex> lock(gate.Mutex);
    if (gate.Promise) {
        gate.Promise->set_value();
        gate.Promise.reset();
        gate.Future = std::shared_future<void>();
    }
}

std::unique_ptr<FakeTrackerClient> JiraFakeTrackerFixture::CreateClient() const {
    auto client = std::make_unique<FakeTrackerClient>("Jira");
    Configure(*client);
    return client;
}

} // namespace smatchet_tests
