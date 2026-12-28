// Frozen contract surfaces (release gate R6): the HTTP requests each tracker backend sends, per operation.
// The real JiraClient, GitHubClient, LinearClient and PlaneClient, built by the production factory, are pointed at
// the loopback fixture server, and one driver calls every virtual of the six role interfaces on each of them. The
// server records each request (tests/support/TrackerRequestRecorder.h): method, path, query, the headers the
// backend set, and the body. A request that changes, disappears or appears fails the backend's snapshot.
//
// What a snapshot covers is the requests sent against this file's scripted answers. A client stops when an answer
// tells it to, so a request behind a branch these answers do not reach is not recorded; the first request of
// every operation always is. An operation that sends nothing is recorded as such, so starting to send is a change.
// Linked into SmatchetCommandsTests.

#include <doctest/doctest.h>

#include "../_helpers/source_literal_scan.h"
#include "../support/ContractSnapshotDoctest.h"
#include "../support/JiraCatalogHttpFixture.h"
#include "../support/TestEnvGuard.h"
#include "../support/TrackerRequestRecorder.h"

#include "ConfigManager.h"
#include "ITrackerActivity.h"
#include "ITrackerBackend.h"
#include "ITrackerCollaboration.h"
#include "ITrackerConnectivity.h"
#include "ITrackerFieldCatalog.h"
#include "ITrackerIssueMutations.h"
#include "ITrackerIssueReader.h"
#include "StringUtil.h"
#include "Tracker/DefaultTrackerBackendFactory.h"
#include "Tracker/IssueDraft.h"
#include "TrackerFieldSchema.h"

#include <nlohmann/json.hpp>

#include <atomic>
#include <cctype>
#include <chrono>
#include <cstddef>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

using smatchet_tests::contract::CheckAgainstCheckedInSnapshot;
using smatchet_tests::contract::Entries;
using smatchet_tests::contract::ReadFileBounded;
using smatchet_tests::contract::Surface;
using smatchet_tests::contract::TrackerRequestRecorder;

namespace {

// Credentials the fixture configs carry. None may reach a snapshot, in clear or as Basic auth.
const char* const kJiraEmail = "r6-contract@fixture.invalid";
const char* const kJiraToken = "r6-secret-jira-token";
const char* const kGitHubPat = "r6-secret-github-pat";
const char* const kLinearKey = "r6-secret-linear-key";
const char* const kPlaneKey = "r6-secret-plane-key";

const char* const kPlaneProjectUuid = "11111111-aaaa-bbbb-cccc-000000000001";
const char* const kPlaneIssueUuid = "22222222-aaaa-bbbb-cccc-000000000002";
const char* const kLinearIssueUuid = "33333333-aaaa-bbbb-cccc-000000000003";
const char* const kLinearUserUuid = "44444444-aaaa-bbbb-cccc-000000000004";

// What the driver passes to every operation. The values are arbitrary but fixed: they appear in paths and
// queries of the snapshot.
struct Inputs {
    TrackerConfig Config;
    ViewsStore Views;
    std::string IssueKey;
    std::string ParentKey;
    std::string ProjectKey;
    std::string AccountId;
    std::string GroupName;
    std::string AttachmentPath;
    TrackerField Field;
    std::vector<std::string> FieldValues;
    nlohmann::json UpdateFields;
    nlohmann::json CreateFields;
    IssueDraft Draft;
};

// One backend under test: how to point it at the fixture, and what the fixture answers.
struct BackendProfile {
    std::string Name;        ///< snapshot name, e.g. "jira"
    std::string TrackerType; ///< what the factory is asked for
    std::function<void(TrackerConfig&, const std::string& base)> Configure;
    JiraCatalogHttpFixture::JsonHandler Respond;
    std::string IssueKey;
    std::string ParentKey;
    std::string ProjectKey;
    /// A person and a group in the shape the backend accepts. A client refuses another shape before it sends
    /// anything (Linear takes a user UUID and "Name (KEY)"), and the operation would be recorded as silent.
    std::string AccountId = "account-1";
    std::string GroupName = "developers";
};

// One virtual of a role interface. Returns false when the backend does not implement the role.
struct Operation {
    const char* Role;
    const char* Name;
    std::function<bool(ITrackerBackend&, const Inputs&)> Run;
};

bool NeverCancel() { return false; }

template <typename RoleCall> Operation ReaderOp(const char* name, RoleCall call) {
    return Operation{"Reader", name, [call](ITrackerBackend& backend, const Inputs& in) {
                         call(backend.Reader(), in);
                         return true;
                     }};
}

template <typename RoleCall> Operation ConnectivityOp(const char* name, RoleCall call) {
    return Operation{"Connectivity", name, [call](ITrackerBackend& backend, const Inputs& in) {
                         call(backend.Connectivity(), in);
                         return true;
                     }};
}

template <typename Role, typename RoleCall>
Operation OptionalRoleOp(const char* role, const char* name, Role* (ITrackerBackend::*accessor)(), RoleCall call) {
    return Operation{role, name, [accessor, call](ITrackerBackend& backend, const Inputs& in) {
                         Role* const implemented = (backend.*accessor)();
                         if (implemented == nullptr) {
                             return false;
                         }
                         call(*implemented, in);
                         return true;
                     }};
}

template <typename RoleCall> Operation CatalogOp(const char* name, RoleCall call) {
    return OptionalRoleOp<ITrackerFieldCatalog, RoleCall>("FieldCatalog", name, &ITrackerBackend::FieldCatalog, call);
}

template <typename RoleCall> Operation MutationOp(const char* name, RoleCall call) {
    return OptionalRoleOp<ITrackerIssueMutations, RoleCall>("Mutations", name, &ITrackerBackend::Mutations, call);
}

template <typename RoleCall> Operation CollaborationOp(const char* name, RoleCall call) {
    return OptionalRoleOp<ITrackerCollaboration, RoleCall>("Collaboration", name, &ITrackerBackend::Collaboration,
                                                           call);
}

template <typename RoleCall> Operation ActivityOp(const char* name, RoleCall call) {
    return OptionalRoleOp<ITrackerActivity, RoleCall>("Activity", name, &ITrackerBackend::Activity, call);
}

void AppendReaderOperations(std::vector<Operation>& ops) {
    typedef ITrackerIssueReader R;
    ops.push_back(
        ReaderOp("FetchIssues", [](R& r, const Inputs& in) { (void)r.FetchIssues(nullptr, &in.Config, &in.Views); }));
    ops.push_back(ReaderOp("FetchIssuesStreamed", [](R& r, const Inputs& in) {
        (void)r.FetchIssuesStreamed([](std::vector<CachedTicket>&&) {}, NeverCancel, &in.Config, &in.Views);
    }));
    ops.push_back(ReaderOp("FetchIssuesForKeys", [](R& r, const Inputs& in) {
        (void)r.FetchIssuesForKeys(in.Config, {in.IssueKey}, in.Views);
    }));
    ops.push_back(ReaderOp("FetchIssuesForKeysCancellable", [](R& r, const Inputs& in) {
        (void)r.FetchIssuesForKeysCancellable(in.Config, {in.IssueKey}, in.Views, NeverCancel);
    }));
    ops.push_back(ReaderOp("FetchChildrenOfKeys", [](R& r, const Inputs& in) {
        (void)r.FetchChildrenOfKeys(in.Config, {in.ParentKey}, in.Views);
    }));
    ops.push_back(ReaderOp("FetchChildrenOfKeysCancellable", [](R& r, const Inputs& in) {
        (void)r.FetchChildrenOfKeysCancellable(in.Config, {in.ParentKey}, in.Views, NeverCancel);
    }));
    ops.push_back(ReaderOp("FetchChildrenOfKeysReportingTruncation", [](R& r, const Inputs& in) {
        bool truncated = false;
        (void)r.FetchChildrenOfKeysReportingTruncation(in.Config, {in.ParentKey}, in.Views, NeverCancel, truncated);
    }));
    ops.push_back(ReaderOp("SupportsVersionedRoster", [](R& r, const Inputs&) { (void)r.SupportsVersionedRoster(); }));
    ops.push_back(ReaderOp("FetchViewRoster",
                           [](R& r, const Inputs& in) { (void)r.FetchViewRoster(in.Config, in.Views, NeverCancel); }));
    ops.push_back(ReaderOp("FetchRosterForKeys", [](R& r, const Inputs& in) {
        (void)r.FetchRosterForKeys(in.Config, {in.IssueKey}, NeverCancel);
    }));
    ops.push_back(ReaderOp("FetchChildRosterOfKeys", [](R& r, const Inputs& in) {
        (void)r.FetchChildRosterOfKeys(in.Config, {in.ParentKey}, NeverCancel);
    }));
    ops.push_back(ReaderOp("FetchIssuesChangedSince", [](R& r, const Inputs& in) {
        (void)r.FetchIssuesChangedSince(in.Config, in.Views, std::chrono::seconds(600), {"status"});
    }));
    ops.push_back(ReaderOp("FetchIssueKeysForView",
                           [](R& r, const Inputs& in) { (void)r.FetchIssueKeysForView(in.Config, in.Views); }));
    ops.push_back(
        ReaderOp("ProbeIssueExists", [](R& r, const Inputs& in) { (void)r.ProbeIssueExists(in.Config, in.IssueKey); }));
    ops.push_back(ReaderOp("FetchIssueFieldChanges", [](R& r, const Inputs& in) {
        (void)r.FetchIssueFieldChanges(in.Config, {in.IssueKey}, NeverCancel);
    }));
    ops.push_back(ReaderOp("ResolveDisplayValue", [](R& r, const Inputs& in) {
        (void)r.ResolveDisplayValue(in.Field.Id, &in.Field, "value");
    }));
    ops.push_back(
        ReaderOp("BuildBrowseUrl", [](R& r, const Inputs& in) { (void)r.BuildBrowseUrl(in.Config, in.IssueKey); }));
    ops.push_back(ReaderOp("BuildQueryBrowseUrl",
                           [](R& r, const Inputs& in) { (void)r.BuildQueryBrowseUrl(in.Config, in.Config.JqlQuery); }));
    ops.push_back(
        ReaderOp("BuildIssueKeyQuery", [](R& r, const Inputs& in) { (void)r.BuildIssueKeyQuery(in.IssueKey); }));
}

void AppendConnectivityAndCatalogOperations(std::vector<Operation>& ops) {
    typedef ITrackerConnectivity C;
    typedef ITrackerFieldCatalog F;
    ops.push_back(ConnectivityOp("GetTrackerType", [](C& c, const Inputs&) { (void)c.GetTrackerType(); }));
    ops.push_back(
        ConnectivityOp("ProbeReachability", [](C& c, const Inputs& in) { (void)c.ProbeReachability(in.Config); }));
    ops.push_back(ConnectivityOp("ExtractProjectFromQuery",
                                 [](C& c, const Inputs& in) { (void)c.ExtractProjectFromQuery(in.Config.JqlQuery); }));
    ops.push_back(ConnectivityOp("ListProjectsTyped", [](C& c, const Inputs&) { (void)c.ListProjectsTyped(); }));

    ops.push_back(CatalogOp("FetchFieldCatalog",
                            [](F& f, const Inputs& in) { (void)f.FetchFieldCatalog(in.Config, in.ProjectKey); }));
    ops.push_back(CatalogOp("FetchIssueEditMeta",
                            [](F& f, const Inputs& in) { (void)f.FetchIssueEditMeta(in.Config, in.IssueKey); }));
    ops.push_back(CatalogOp("FetchProjectComponents",
                            [](F& f, const Inputs& in) { (void)f.FetchProjectComponents(in.Config, in.ProjectKey); }));
    ops.push_back(CatalogOp("FetchIssueTransitions",
                            [](F& f, const Inputs& in) { (void)f.FetchIssueTransitions(in.Config, in.IssueKey); }));
    ops.push_back(
        CatalogOp("SupportsIssueTransitions", [](F& f, const Inputs&) { (void)f.SupportsIssueTransitions(); }));
    ops.push_back(
        CatalogOp("FetchLabels", [](F& f, const Inputs& in) { (void)f.FetchLabels(in.Config, in.ProjectKey); }));
    ops.push_back(CatalogOp("SupportsLabelList", [](F& f, const Inputs&) { (void)f.SupportsLabelList(); }));
    ops.push_back(CatalogOp("LabelListIsPerProject", [](F& f, const Inputs&) { (void)f.LabelListIsPerProject(); }));
    ops.push_back(CatalogOp("IssueEditMetaVariesPerIssue",
                            [](F& f, const Inputs& in) { (void)f.IssueEditMetaVariesPerIssue(in.IssueKey); }));
}

void AppendMutationOperations(std::vector<Operation>& ops) {
    typedef ITrackerIssueMutations M;
    ops.push_back(MutationOp("SetMutationCancelToken", [](M& m, const Inputs&) {
        m.SetMutationCancelToken(std::make_shared<std::atomic<bool>>(false));
    }));
    ops.push_back(MutationOp("UpdateIssueFields",
                             [](M& m, const Inputs& in) { (void)m.UpdateIssueFields(in.IssueKey, in.UpdateFields); }));
    ops.push_back(MutationOp(
        "UpdateField", [](M& m, const Inputs& in) { (void)m.UpdateField(in.IssueKey, in.Field, in.FieldValues); }));
    ops.push_back(MutationOp("BuildFieldPayload",
                             [](M& m, const Inputs& in) { (void)m.BuildFieldPayload(in.Field, in.FieldValues); }));
    ops.push_back(MutationOp("BulkFieldEditLimits",
                             [](M& m, const Inputs& in) { (void)m.BulkFieldEditLimits(in.Field, in.FieldValues); }));
    // The payload is the backend's own, as for UpdateField. A backend with no bulk request sends nothing.
    ops.push_back(MutationOp("BulkUpdateField", [](M& m, const Inputs& in) {
        const Result<nlohmann::json, TrackerError> payload = m.BuildFieldPayload(in.Field, in.FieldValues);
        (void)m.BulkUpdateField(in.Field, in.FieldValues, payload ? payload.value() : nlohmann::json::object(),
                                {in.IssueKey}, [] { return false; });
    }));
    ops.push_back(MutationOp("RequiresIssueType", [](M& m, const Inputs&) { (void)m.RequiresIssueType(); }));
    ops.push_back(MutationOp("ReplacesAllAssignees", [](M& m, const Inputs&) { (void)m.ReplacesAllAssignees(); }));
    ops.push_back(MutationOp("BuildCreatePayload",
                             [](M& m, const Inputs& in) { (void)m.BuildCreatePayload(in.Draft, {in.Field}); }));
    ops.push_back(MutationOp("BuildUpdatePayload",
                             [](M& m, const Inputs& in) { (void)m.BuildUpdatePayload(in.Draft, {in.Field}); }));
    // The payload is the backend's own: each backend refuses a create body that BuildCreatePayload did not
    // shape. Where the backend builds none, the plain field map goes through.
    ops.push_back(MutationOp("CreateIssue", [](M& m, const Inputs& in) {
        const Result<nlohmann::json, TrackerError> payload = m.BuildCreatePayload(in.Draft, {in.Field});
        (void)m.CreateIssue(payload ? payload.value() : in.CreateFields);
    }));
    ops.push_back(MutationOp("AttachFilesToIssue", [](M& m, const Inputs& in) {
        (void)m.AttachFilesToIssue(in.IssueKey, {in.AttachmentPath});
    }));
    ops.push_back(MutationOp("SupportsAttachments", [](M& m, const Inputs&) { (void)m.SupportsAttachments(); }));
    ops.push_back(MutationOp("UploadIssueAttachment", [](M& m, const Inputs& in) {
        (void)m.UploadIssueAttachment(in.IssueKey, in.AttachmentPath);
    }));
    ops.push_back(
        MutationOp("ListIssueAttachments", [](M& m, const Inputs& in) { (void)m.ListIssueAttachments(in.IssueKey); }));
    ops.push_back(
        MutationOp("AddIssueToSprint", [](M& m, const Inputs& in) { (void)m.AddIssueToSprint(in.IssueKey, "42"); }));
}

void AppendCollaborationAndActivityOperations(std::vector<Operation>& ops) {
    typedef ITrackerCollaboration C;
    typedef ITrackerActivity A;
    ops.push_back(CollaborationOp("AddIssueCommentPlain", [](C& c, const Inputs& in) {
        (void)c.AddIssueCommentPlain(in.Config, in.IssueKey, "A comment.");
    }));
    ops.push_back(
        CollaborationOp("FetchIssueComments", [](C& c, const Inputs& in) { (void)c.FetchIssueComments(in.IssueKey); }));
    ops.push_back(CollaborationOp("FetchIssueWatchers",
                                  [](C& c, const Inputs& in) { (void)c.FetchIssueWatchers(in.Config, in.IssueKey); }));
    ops.push_back(CollaborationOp("AddIssueWatcher",
                                  [](C& c, const Inputs& in) { (void)c.AddIssueWatcher(in.Config, in.IssueKey); }));
    ops.push_back(CollaborationOp("FetchIssueVotes",
                                  [](C& c, const Inputs& in) { (void)c.FetchIssueVotes(in.Config, in.IssueKey); }));
    ops.push_back(CollaborationOp("SearchUsersByQuery",
                                  [](C& c, const Inputs& in) { (void)c.SearchUsersByQuery(in.Config, "ada"); }));
    ops.push_back(CollaborationOp("FetchUsersByAccountIds", [](C& c, const Inputs& in) {
        (void)c.FetchUsersByAccountIds(in.Config, {in.AccountId});
    }));
    ops.push_back(CollaborationOp("SupportsMentions", [](C& c, const Inputs&) { (void)c.SupportsMentions(); }));
    ops.push_back(CollaborationOp("SupportsWorklog", [](C& c, const Inputs&) { (void)c.SupportsWorklog(); }));
    ops.push_back(CollaborationOp("SupportsWatch", [](C& c, const Inputs&) { (void)c.SupportsWatch(); }));
    ops.push_back(CollaborationOp("AddWorklog", [](C& c, const Inputs& in) {
        (void)c.AddWorklog(in.Config, in.IssueKey, "1h", "2h", "new", "Worked on it.", "2026-01-15T09:00:00.000+0000");
    }));

    ops.push_back(ActivityOp("FetchUserActivity", [](A& a, const Inputs& in) {
        TrackerActivityProgress progress;
        (void)a.FetchUserActivity(in.Config, in.AccountId, "2026-01-01", "2026-01-31", in.ProjectKey, progress);
    }));
    ops.push_back(ActivityOp("FetchGroupMembers",
                             [](A& a, const Inputs& in) { (void)a.FetchGroupMembers(in.Config, in.GroupName); }));
    ops.push_back(ActivityOp("FetchUserGroupNames",
                             [](A& a, const Inputs& in) { (void)a.FetchUserGroupNames(in.Config, in.AccountId); }));
    ops.push_back(ActivityOp("ClearUserActivity", [](A& a, const Inputs&) { a.ClearUserActivity(); }));
}

// Every virtual of the six role interfaces, in header order. The completeness case below fails when a header
// gains a virtual this table does not call.
std::vector<Operation> AllOperations() {
    std::vector<Operation> ops;
    AppendReaderOperations(ops);
    AppendConnectivityAndCatalogOperations(ops);
    AppendMutationOperations(ops);
    AppendCollaborationAndActivityOperations(ops);
    return ops;
}

Inputs BuildInputs(const BackendProfile& profile, const smatchet_tests::TestEnvGuard& env) {
    Inputs in;
    in.Config = ConfigManager::Load();
    ViewDefinition view;
    view.Id = "contract-view";
    view.Name = "Contract view";
    view.Jql = in.Config.JqlQuery;
    view.Fields = {"summary", "status"};
    in.Views.ActiveViewId = view.Id;
    in.Views.Views.push_back(view);
    in.IssueKey = profile.IssueKey;
    in.ParentKey = profile.ParentKey;
    in.ProjectKey = profile.ProjectKey;
    in.AccountId = profile.AccountId;
    in.GroupName = profile.GroupName;
    in.AttachmentPath = env.DirWithSep() + "contract-attachment.txt";
    std::ofstream attachment(in.AttachmentPath, std::ios::binary | std::ios::trunc);
    attachment << "contract snapshot attachment\n";
    in.Field.Id = "summary";
    in.Field.Name = "Summary";
    in.Field.Type = "string";
    in.Field.SchemaSystem = "summary";
    in.FieldValues = {"New title"};
    in.UpdateFields["summary"] = "New title";
    in.CreateFields["summary"] = "A new issue";
    in.Draft.ProjectKey = profile.ProjectKey;
    in.Draft.IssueTypeName = "Task";
    in.Draft.FieldValues["summary"] = "A new issue";
    return in;
}

// Sets or unsets environment variables for a scope and puts back what was there, a variable that was unset
// included, on every way out of the scope.
class ScopedEnv {
  public:
    ScopedEnv() = default;
    ~ScopedEnv() {
        for (auto it = saved_.rbegin(); it != saved_.rend(); ++it) {
            if (it->WasSet) {
                ::setenv(it->Name.c_str(), it->Value.c_str(), 1);
            } else {
                ::unsetenv(it->Name.c_str());
            }
        }
    }
    ScopedEnv(const ScopedEnv&) = delete;
    ScopedEnv& operator=(const ScopedEnv&) = delete;

    bool Set(const char* name, const char* value) {
        Remember(name);
        return ::setenv(name, value, 1) == 0;
    }
    void Clear(const char* name) {
        Remember(name);
        ::unsetenv(name);
    }

  private:
    struct Saved {
        std::string Name;
        std::string Value;
        bool WasSet;
    };
    void Remember(const char* name) {
        const char* value = std::getenv(name);
        saved_.push_back(Saved{name, value != nullptr ? value : "", value != nullptr});
    }
    std::vector<Saved> saved_;
};

// ConfigManager::Load lets these variables win over the saved settings, on every config-less client reload
// too. Left set, a developer's own SMATCHET_TRACKER_BASE_URL would send the recorded operations, writes
// included, to that server instead of the loopback fixture.
void ClearTrackerEnvOverrides(ScopedEnv& scope) {
    static const char* const kNames[] = {"SMATCHET_TRACKER_BASE_URL", "SMATCHET_TRACKER_TOKEN", "SMATCHET_TRACKER_TYPE",
                                         "SMATCHET_BACKEND_TYPE"};
    for (const char* name : kNames) {
        scope.Clear(name);
    }
}

// libcurl sends a loopback request to a proxy named in the environment unless NO_PROXY exempts the host. The
// fixture would then see nothing, so the recording runs with no proxy variable set.
void ClearProxyEnv(ScopedEnv& scope) {
    static const char* const kNames[] = {"http_proxy",  "HTTP_PROXY", "https_proxy",
                                         "HTTPS_PROXY", "all_proxy",  "ALL_PROXY"};
    for (const char* name : kNames) {
        scope.Clear(name);
    }
}

// Runs every operation against `profile`'s backend and returns what the fixture saw.
Entries RecordBackend(const BackendProfile& profile) {
    JiraCatalogHttpFixture fx;
    smatchet_tests::TestEnvGuard env;
    ScopedEnv noEnvOverrides;
    ClearTrackerEnvOverrides(noEnvOverrides);
    ClearProxyEnv(noEnvOverrides);
    TrackerRequestRecorder recorder(fx.Port());
    fx.SetFallbackHandler(profile.Respond);
    // Declared after the recorder: on every way out, a failed REQUIRE included, the fixture stops calling
    // the observer before the recorder it writes to is destroyed.
    const JiraCatalogHttpFixture::ScopedRequestObserver observing(
        fx, [&recorder](const httplib::Request& request) { recorder.Observe(request); });

    // The clients' config-less paths read ConfigManager::Load() per request, so the loopback config is saved
    // into the isolated profile, as the backends' own HTTP suites do.
    TrackerConfig cfg = ConfigManager::Load();
    cfg.TrackerType = profile.TrackerType;
    cfg.ReadOnlyMode = false;
    profile.Configure(cfg, "http://127.0.0.1:" + std::to_string(fx.Port()));
    ConfigManager::Save(cfg);

    const Inputs inputs = BuildInputs(profile, env);
    DefaultTrackerBackendFactory factory;

    // A fresh client per operation: what one operation caches (a project list, a resolved id) must not decide
    // what the next one sends, or the file would depend on the order of the table.
    Entries notImplemented;
    for (const Operation& operation : AllOperations()) {
        const std::unique_ptr<ITrackerBackend> backend = factory.Create(profile.TrackerType, inputs.Config);
        REQUIRE(backend != nullptr);
        const std::string id = std::string(operation.Role) + "." + operation.Name;
        recorder.BeginOperation(id);
        if (!operation.Run(*backend, inputs)) {
            notImplemented[id + " #00"] = "role-not-implemented";
        }
    }
    Entries entries = recorder.TakeEntries();
    for (const auto& entry : notImplemented) {
        entries[entry.first] = entry.second;
    }
    return entries;
}

nlohmann::json JiraAnswer(const httplib::Request& request) {
    if (request.path.find("/search") != std::string::npos) {
        return nlohmann::json{{"issues", nlohmann::json::array()}, {"total", 0}, {"isLast", true}};
    }
    if (request.path.find("/attachments") != std::string::npos || request.path.find("/field") != std::string::npos) {
        return nlohmann::json::array();
    }
    return nlohmann::json{{"id", "10001"}, {"key", "BLU-7"}, {"accountId", "account-1"}};
}

nlohmann::json GitHubAnswer(const httplib::Request& request) {
    if (request.path == "/graphql") {
        nlohmann::json data = nlohmann::json::object();
        // Only the watch lookup finds the issue (not yet watched), so that the write that follows it is sent
        // and recorded. Every other query gets an empty answer and stops after its first request.
        if (request.body.find("viewerSubscription") != std::string::npos) {
            data["repository"]["issueOrPullRequest"] = {{"id", "I_fixture7"}, {"viewerSubscription", "UNSUBSCRIBED"}};
            data["updateSubscription"]["subscribable"] = {{"viewerSubscription", "SUBSCRIBED"}};
        }
        return nlohmann::json{{"data", data}};
    }
    if (request.path.find("/search/") != std::string::npos) {
        return nlohmann::json{{"total_count", 0}, {"incomplete_results", false}, {"items", nlohmann::json::array()}};
    }
    if (request.path == "/repos/o/r/issues/7" || request.path == "/repos/o/r/issues") {
        return nlohmann::json{{"number", 7}, {"title", "Seven"}, {"labels", nlohmann::json::array()}};
    }
    if (request.path == "/user") {
        return nlohmann::json{{"login", "fixture"}};
    }
    return nlohmann::json::array();
}

nlohmann::json LinearAnswer(const httplib::Request& request) {
    const nlohmann::json issue = {{"id", kLinearIssueUuid}, {"identifier", "ENG-7"}};
    nlohmann::json data;
    data["issue"] = issue;
    // Only the bulk edit's id lookup finds the issue, so that the bulk write that follows it is sent and
    // recorded. Every other issues query gets an empty page and stops after its first request.
    const bool bulkLookup = request.body.find("nodes{ id identifier }") != std::string::npos;
    data["issues"] = {{"nodes", bulkLookup ? nlohmann::json::array({issue}) : nlohmann::json::array()},
                      {"pageInfo", {{"hasNextPage", false}}}};
    data["issueBatchUpdate"] = {{"success", true}, {"issues", nlohmann::json::array({issue})}};
    data["teams"] = {{"nodes", {{{"id", "team-1"}, {"key", "ENG"}}}}};
    data["viewer"] = {{"id", "viewer-1"}, {"name", "Fixture"}};
    data["issueUpdate"] = {{"success", true}, {"issue", issue}};
    data["issueCreate"] = {{"success", true}, {"issue", issue}};
    data["commentCreate"] = {{"success", true}};
    return nlohmann::json{{"data", data}};
}

nlohmann::json PlaneAnswer(const httplib::Request& request) {
    if (request.path == "/api/v1/workspaces/ws/projects/") {
        return nlohmann::json{{"results", {{{"id", kPlaneProjectUuid}, {"identifier", "SMT"}, {"name", "Smatchet"}}}}};
    }
    if (request.path.find("/work-items/SMT-") != std::string::npos) {
        return nlohmann::json{{"id", kPlaneIssueUuid}, {"sequence_id", 7}, {"project", kPlaneProjectUuid}};
    }
    if (request.method == "GET") {
        return nlohmann::json{{"results", nlohmann::json::array()}, {"next_page_results", false}};
    }
    return nlohmann::json{{"id", kPlaneIssueUuid}, {"sequence_id", 7}, {"project", kPlaneProjectUuid}};
}

std::vector<BackendProfile> Profiles() {
    std::vector<BackendProfile> profiles(4);

    profiles[0].Name = "jira";
    profiles[0].TrackerType = "Jira";
    profiles[0].Configure = [](TrackerConfig& cfg, const std::string& base) {
        cfg.Domain = base;
        cfg.Email = kJiraEmail;
        cfg.ApiToken = kJiraToken;
        cfg.JqlQuery = "project = BLU ORDER BY created DESC";
    };
    profiles[0].Respond = JiraAnswer;
    profiles[0].IssueKey = "BLU-7";
    profiles[0].ParentKey = "BLU-1";
    profiles[0].ProjectKey = "BLU";

    profiles[1].Name = "github";
    profiles[1].TrackerType = "github";
    profiles[1].Configure = [](TrackerConfig& cfg, const std::string& base) {
        cfg.GitHubBaseUrl = base;
        cfg.GitHubPat = kGitHubPat;
        cfg.GitHubOwner = "o";
        cfg.GitHubRepo = "r";
        cfg.JqlQuery = "is:open";
    };
    profiles[1].Respond = GitHubAnswer;
    profiles[1].IssueKey = "o/r#7";
    profiles[1].ParentKey = "o/r#1";
    profiles[1].ProjectKey = "o/r";

    profiles[2].Name = "linear";
    profiles[2].TrackerType = "Linear";
    profiles[2].Configure = [](TrackerConfig& cfg, const std::string& base) {
        cfg.LinearBaseUrl = base + "/graphql";
        cfg.LinearApiKey = kLinearKey;
        cfg.JqlQuery = "team = ENG";
    };
    profiles[2].Respond = LinearAnswer;
    profiles[2].IssueKey = "ENG-7";
    profiles[2].ParentKey = "ENG-1";
    profiles[2].ProjectKey = "ENG";
    profiles[2].AccountId = kLinearUserUuid;
    profiles[2].GroupName = "Engineering (ENG)";

    profiles[3].Name = "plane";
    profiles[3].TrackerType = "Plane";
    profiles[3].Configure = [](TrackerConfig& cfg, const std::string& base) {
        cfg.PlaneUrl = base;
        cfg.PlaneWorkspaceSlug = "ws";
        cfg.PlaneApiKey = kPlaneKey;
        cfg.JqlQuery = std::string(R"({"project_id":")") + kPlaneProjectUuid + "\"}";
    };
    profiles[3].Respond = PlaneAnswer;
    profiles[3].IssueKey = "SMT-7";
    profiles[3].ParentKey = "SMT-1";
    profiles[3].ProjectKey = "SMT";
    return profiles;
}

// Every fixture credential, in clear and in base64 (the form a Basic header carries).
std::vector<std::string> Secrets() {
    std::vector<std::string> secrets = {kJiraToken, kGitHubPat, kLinearKey,
                                        kPlaneKey,  kJiraEmail, std::string(kJiraEmail) + ":" + kJiraToken};
    const std::size_t clear = secrets.size();
    for (std::size_t i = 0; i < clear; ++i) {
        secrets.push_back(Base64Encode(secrets[i]));
    }
    return secrets;
}

// The first secret found in `text`, or an empty string.
std::string LeakedSecret(const std::string& text) {
    for (const std::string& secret : Secrets()) {
        if (text.find(secret) != std::string::npos) {
            return secret;
        }
    }
    return std::string();
}

std::size_t CountRequests(const Entries& entries) {
    std::size_t count = 0;
    for (const auto& entry : entries) {
        if (entry.second != "sends-no-request" && entry.second != "role-not-implemented") {
            ++count;
        }
    }
    return count;
}

void CheckBackend(const BackendProfile& profile, std::size_t minRequests) {
    const Entries entries = RecordBackend(profile);

    // The backend talked to the fixture at all, and its credential went out in a header.
    // These stop the case before the comparison, so a failed one can never be written into a snapshot.
    REQUIRE(CountRequests(entries) >= minRequests);
    std::string all;
    bool sawRedaction = false;
    for (const auto& entry : entries) {
        all += entry.second + "\n";
        sawRedaction = sawRedaction || entry.second.find("<redacted>") != std::string::npos;
    }
    REQUIRE(sawRedaction);
    REQUIRE_MESSAGE(LeakedSecret(all).empty(), "a fixture credential reached the " << profile.Name << " snapshot");
    REQUIRE(all.find("127.0.0.1") == std::string::npos);

    Surface surface;
    surface.Name = "requests-" + profile.Name;
    surface.FileName = "requests-" + profile.Name + ".snap";
    surface.Profile = "SmatchetCommandsTests on the posix-core-check preset; the real " + profile.Name +
                      " client against the loopback fixture and the scripted answers of "
                      "tests/Commands/TrackerRequestContractSnapshot.posix.test.cpp";
    // Every operation yields at least one entry, a request or a marker; `minRequests` above is the floor on
    // the requests themselves.
    surface.MinEntries = AllOperations().size();
    // A request an operation did not send before reaches a server that may not expect it.
    surface.AddedIsBreaking = [](const std::string&, const std::string&, const Entries&) { return true; };
    CheckAgainstCheckedInSnapshot(surface, entries);
}

// Replaces // and /* */ comments with a space so a word in prose is not read as a declaration. A comment
// separates tokens, so `virtual/*x*/void F()` must not become `virtualvoid F()`.
std::string WithoutComments(const std::string& source) {
    std::string code;
    std::size_t i = 0;
    int line = 0;
    while (i < source.size()) {
        if (source_literal_scan::SkipComment(source, i, line)) {
            code.push_back(' ');
        } else {
            code.push_back(source[i++]);
        }
    }
    return code;
}

bool IsSpace(char c) { return std::isspace(static_cast<unsigned char>(c)) != 0; }

// The virtual member functions a header declares, destructors left out: name -> number of declarations, so
// an overload is seen as a second declaration of its name.
std::map<std::string, int> VirtualNames(const std::string& headerText) {
    const std::string code = WithoutComments(headerText);
    const std::string keyword = "virtual";
    std::map<std::string, int> names;
    for (std::size_t at = code.find(keyword); at != std::string::npos; at = code.find(keyword, at + 1)) {
        const std::size_t after = at + keyword.size();
        const bool wholeWord =
            (at == 0 || !source_literal_scan::IsIdentChar(code[at - 1])) && after < code.size() && IsSpace(code[after]);
        if (!wholeWord) {
            continue;
        }
        const std::size_t paren = code.find('(', after);
        if (paren == std::string::npos) {
            break;
        }
        std::size_t end = paren;
        while (end > after && IsSpace(code[end - 1])) {
            --end;
        }
        std::size_t begin = end;
        while (begin > after && source_literal_scan::IsIdentChar(code[begin - 1])) {
            --begin;
        }
        if (begin < end && code[begin - 1] != '~') {
            ++names[code.substr(begin, end - begin)];
        }
    }
    return names;
}

} // namespace

TEST_CASE("contract snapshot: the operation table calls every virtual of the six tracker role interfaces") {
    const std::map<std::string, std::string> headers = {
        {"Reader", "ITrackerIssueReader.h"},          {"Connectivity", "ITrackerConnectivity.h"},
        {"FieldCatalog", "ITrackerFieldCatalog.h"},   {"Mutations", "ITrackerIssueMutations.h"},
        {"Collaboration", "ITrackerCollaboration.h"}, {"Activity", "ITrackerActivity.h"}};

    std::set<std::string> declared;
    for (const auto& header : headers) {
        std::string text;
        const std::string path = std::string(SMATCHET_TESTS_REPO_ROOT) + "/Source/Core/include/" + header.second;
        REQUIRE_MESSAGE(ReadFileBounded(path, 1024u * 1024u, text), "cannot read " << path);
        const std::map<std::string, int> names = VirtualNames(text);
        CHECK_MESSAGE(names.size() >= 4, header.second << " yielded " << names.size() << " virtuals");
        for (const auto& name : names) {
            declared.insert(header.first + "." + name.first);
            // The operation table names an operation once, so it can drive one overload only.
            CHECK_MESSAGE(name.second == 1,
                          header.first << "." << name.first << " is declared " << name.second << " times in "
                                       << header.second
                                       << ": the request-shape driver calls one overload. Give each overload its "
                                          "own entry in the operation table (and let this check count them).");
        }
    }

    std::set<std::string> driven;
    for (const Operation& operation : AllOperations()) {
        CHECK_MESSAGE(driven.insert(std::string(operation.Role) + "." + operation.Name).second,
                      operation.Role << "." << operation.Name << " is in the operation table twice");
    }

    for (const std::string& name : declared) {
        CHECK_MESSAGE(driven.count(name) == 1,
                      name << " is declared in its role header but the request-shape driver does not call it. Add "
                              "it to the operation table, then regenerate the request snapshots.");
    }
    for (const std::string& name : driven) {
        CHECK_MESSAGE(declared.count(name) == 1, name << " is in the operation table but no role header declares it");
    }
}

TEST_CASE("contract snapshot: the virtual-name scan reads declarations, not comments") {
    const std::map<std::string, int> names = VirtualNames("class I {\n"
                                                          "  public:\n"
                                                          "    virtual ~I() = default;\n"
                                                          "    // a virtual Commented(int) is prose\n"
                                                          "    /* virtual void Blocked(); */\n"
                                                          "    virtual Result<std::vector<int>, Error>\n"
                                                          "    FetchThings(const Config& cfg) = 0;\n"
                                                          "    virtual bool Supports() const { return false; }\n"
                                                          "    virtual\tvoid Tabbed\t(int) = 0;\n"
                                                          "    virtual void Wrapped\n"
                                                          "        (int) = 0;\n"
                                                          "    virtual/*note*/void Commented/*x*/() {}\n"
                                                          "    virtual void Twice(int) = 0;\n"
                                                          "    virtual void Twice(long) = 0;\n"
                                                          "    void nonvirtual(int);\n"
                                                          "};\n");
    const std::map<std::string, int> expected = {{"FetchThings", 1}, {"Supports", 1},  {"Tabbed", 1},
                                                 {"Wrapped", 1},     {"Commented", 1}, {"Twice", 2}};
    CHECK(names == expected);
}

TEST_CASE("contract snapshot: a credential in a recorded request is caught") {
    CHECK(LeakedSecret("GET /x | headers: authorization: Bearer <redacted> | body: none").empty());
    CHECK(LeakedSecret(std::string("GET /x ?token=") + kGitHubPat) == kGitHubPat);
    CHECK_FALSE(
        LeakedSecret("authorization: Basic " + Base64Encode(std::string(kJiraEmail) + ":" + kJiraToken)).empty());
}

TEST_CASE("contract snapshot: the checked-in request snapshots hold no fixture credential") {
    for (const BackendProfile& profile : Profiles()) {
        const std::string path = smatchet_tests::contract::SnapshotDirectory(SMATCHET_TESTS_REPO_ROOT) + "/requests-" +
                                 profile.Name + ".snap";
        std::string text;
        REQUIRE_MESSAGE(ReadFileBounded(path, smatchet_tests::contract::kMaxSnapshotBytes, text),
                        "cannot read " << path);
        CHECK_MESSAGE(LeakedSecret(text).empty(), path << " holds a fixture credential");
    }
}

TEST_CASE("contract snapshot: tracker overrides in the environment do not redirect the recording") {
    // Port 9 (discard) answers nothing: were the override honoured, GitHub would record no request at all.
    // The tracker-type overrides are cleared: one would route the URL override into the Jira slot and hide
    // the fault.
    Entries entries;
    {
        ScopedEnv overrides;
        overrides.Clear("SMATCHET_TRACKER_TYPE");
        overrides.Clear("SMATCHET_BACKEND_TYPE");
        REQUIRE(overrides.Set("SMATCHET_TRACKER_BASE_URL", "http://127.0.0.1:9"));
        REQUIRE(overrides.Set("SMATCHET_TRACKER_TOKEN", "env-override-token"));
        entries = RecordBackend(Profiles()[1]);
        // The recording put its own scope back: the override is in place again here.
        const char* restored = std::getenv("SMATCHET_TRACKER_BASE_URL");
        CHECK(std::string(restored != nullptr ? restored : "") == "http://127.0.0.1:9");
    }
    const Entries plain = RecordBackend(Profiles()[1]);
    CHECK(plain.size() >= 20);
    CHECK(entries == plain);
}

TEST_CASE("contract snapshot: a proxy in the environment does not hide the recording") {
    // Nothing listens on port 9: were a proxy honoured, no request would reach the fixture. The exemption
    // lists are cleared so that the proxy variables alone decide.
    Entries entries;
    {
        ScopedEnv proxy;
        proxy.Clear("NO_PROXY");
        proxy.Clear("no_proxy");
        REQUIRE(proxy.Set("http_proxy", "http://127.0.0.1:9"));
        REQUIRE(proxy.Set("all_proxy", "http://127.0.0.1:9"));
        REQUIRE(proxy.Set("ALL_PROXY", "http://127.0.0.1:9"));
        entries = RecordBackend(Profiles()[1]);
        // The recording put its own scope back: the proxy is in place again here.
        const char* restored = std::getenv("http_proxy");
        CHECK(std::string(restored != nullptr ? restored : "") == "http://127.0.0.1:9");
    }
    const Entries plain = RecordBackend(Profiles()[1]);
    CHECK(plain.size() >= 20);
    CHECK(entries == plain);
}

TEST_CASE("contract snapshot: the fixture stops calling an observer once its scope has ended") {
    JiraCatalogHttpFixture fx;
    fx.SetFallbackHandler([](const httplib::Request&) { return nlohmann::json::object(); });
    std::atomic<int> seen(0);
    httplib::Client client("127.0.0.1", fx.Port());
    {
        const JiraCatalogHttpFixture::ScopedRequestObserver observing(fx, [&seen](const httplib::Request&) { ++seen; });
        REQUIRE(client.Get("/observed"));
    }
    REQUIRE(client.Get("/not-observed"));
    CHECK(seen.load() == 1);
}

TEST_CASE("contract snapshot: Jira request shapes") { CheckBackend(Profiles()[0], 45); }

TEST_CASE("contract snapshot: GitHub request shapes") { CheckBackend(Profiles()[1], 20); }

TEST_CASE("contract snapshot: Linear request shapes") { CheckBackend(Profiles()[2], 18); }

TEST_CASE("contract snapshot: Plane request shapes") { CheckBackend(Profiles()[3], 34); }
