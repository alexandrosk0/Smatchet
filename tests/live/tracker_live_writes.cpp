// tracker_live_writes.cpp — opt-in LIVE checks for writes to Plane, Linear and GitHub: each value is written, then read
// back. The hermetic tests answer with recorded replies, so they pass even when a service ignores a field; only a real
// account shows that (docs/self-improvement/categories/tooling/2026-12-23-tracker-parity-live-write-checks.md).
//
// Never part of the test suite and never run in CI: an EXCLUDE_FROM_ALL target, it needs SMATCHET_LIVE_WRITES=1, and it
// refuses to start where CI is set. Use throwaway accounts only. What each account must hold, and the smallest key
// permissions: docs/guides/tracker-live-writes.md.
//
// Environment (a tracker without its key is skipped):
//   SMATCHET_PLANE_LIVE_API_KEY, SMATCHET_PLANE_LIVE_WORKSPACE (slug), SMATCHET_PLANE_LIVE_PROJECT_ID (UUID),
//     SMATCHET_PLANE_LIVE_BASE_URL (default https://api.plane.so)
//   SMATCHET_LINEAR_LIVE_API_KEY, SMATCHET_LINEAR_LIVE_TEAM_KEY ("ENG"),
//     SMATCHET_LINEAR_LIVE_BASE_URL (default https://api.linear.app/graphql)
//   SMATCHET_GITHUB_LIVE_PAT, SMATCHET_GITHUB_LIVE_OWNER, SMATCHET_GITHUB_LIVE_REPO,
//     SMATCHET_GITHUB_LIVE_PROJECT_NUMBER (optional: the board checks), SMATCHET_GITHUB_LIVE_BASE_URL
//
// Exit codes: 0 = every check that ran passed, 1 = a check failed, 2 = refused to start, or no key was set.
// Without SMATCHET_LIVE_WRITES=1 nothing runs and the exit code is 0.

#include "../support/ForgetAppSettings.h"
#include "../support/TestEnvGuard.h"

#include "CachedTicketTypes.h"
#include "ConfigManager.h"
#include "GitHubClient.h"
#include "IssueDraft.h"
#include "Json/BoundedJsonParse.h"
#include "LinearClient.h"
#include "PendingActionPolicyPure.h"
#include "PlaneClient.h"
#include "TrackerFieldSchema.h"
#include "TrackerHttpPure.h"
#include "CappedBodyAccumulator.h"

#include <cpr/cpr.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <functional>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <sys/stat.h> // umask

namespace {

using nlohmann::json;

const char* const kFileName = "smatchet-live.txt";
const std::size_t kMaxLine = 300;
const char* const kFileText = "Smatchet live write check\n";

// Reporting.

struct Report {
    int Failed = 0;
    int Passed = 0;
    int Skipped = 0;
    std::vector<std::string> Secrets; // removed from every line printed

    void Line(const char* mark, const std::string& name, const std::string& detail) const {
        // Text from a service must not steer the terminal, start a line of its own or hide in odd bytes: control
        // bytes go, anything outside ASCII becomes '?'. Before the masking, so they cannot split a key either.
        std::string text;
        for (const char c : name + (detail.empty() ? "" : ": " + detail)) {
            const unsigned char byte = static_cast<unsigned char>(c);
            if (byte >= 0x20 && byte != 0x7F) {
                text += byte < 0x80 ? c : '?';
            }
        }
        text = Masked(std::move(text));
        if (text.size() > kMaxLine) { // after the masking, so no part of a key is left at the cut
            text = text.substr(0, kMaxLine) + "...";
        }
        std::printf("[%s] %s\n", mark, text.c_str()); // CLI stdout — product output, not logging
        std::fflush(stdout);
    }
    // `text` without the keys. A key that a client already cut short is found by its first characters.
    std::string Masked(std::string text) const {
        for (const std::string& secret : Secrets) {
            const std::string start = secret.substr(0, 8);
            for (std::size_t at = text.find(start); at != std::string::npos; at = text.find(start, at + 3)) {
                std::size_t length = start.size();
                while (length < secret.size() && at + length < text.size() && text[at + length] == secret[length]) {
                    ++length;
                }
                text.replace(at, length, "***");
            }
        }
        return text;
    }
    void Check(const std::string& name, bool ok, const std::string& detail) {
        ++(ok ? Passed : Failed);
        Line(ok ? "PASS" : "FAIL", name, detail);
    }
    void Skip(const std::string& name, const std::string& why) {
        ++Skipped;
        Line("SKIP", name, why);
    }
    // The key named `name`, or empty. A key is remembered, so no later line can show it.
    std::string Secret(const char* name) {
        const char* const value = std::getenv(name);
        std::string text = value != nullptr ? value : "";
        const char* const blanks = " \t\r\n";
        text.erase(0, std::min(text.size(), text.find_first_not_of(blanks)));
        text.erase(text.find_last_not_of(blanks) + 1);
        if (std::any_of(text.begin(), text.end(), [](char c) { return c < '!' || c > '~'; })) {
            // It would not be found in a printed line, and no server takes it.
            throw std::runtime_error(std::string(name) + " holds a character that no key has; paste it again");
        }
        if (!text.empty()) {
            Secrets.push_back(text);
        }
        return text;
    }
};

std::string EnvOr(const char* name, const char* fallback) {
    const char* const value = std::getenv(name);
    return value != nullptr && value[0] != '\0' ? value : fallback;
}

std::string Title(const char* what) {
    return std::string("[smatchet-live] ") + what + " " + std::to_string(static_cast<long long>(std::time(nullptr)));
}

// Ctrl-C and a closed terminal end the run through an exception, so the settings folder with the keys is removed.
volatile std::sig_atomic_t g_stopRequested = 0;

extern "C" void OnStopSignal(int) { g_stopRequested = 1; } // a second signal changes nothing: the run is ending

void ThrowIfStopped() {
    if (g_stopRequested != 0) {
        throw std::runtime_error("interrupted; the issue it made may still be there");
    }
}

void Pause(int seconds) {
    for (int i = 0; i < seconds * 10; ++i) {
        ThrowIfStopped();
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
}

// Requests the clients do not make (cleanup, uploads, reading a service's own rendering).

struct Reply {
    long Status = 0;
    json Body;        // discarded when the answer is no JSON
    std::string Text; // for messages
    std::string Describe() const { return "HTTP " + std::to_string(Status) + " " + Text; }
};

Reply ToReply(const cpr::Response& response) {
    Reply reply;
    reply.Status = static_cast<long>(response.status_code);
    reply.Body = smatchet::json_safe::ParseBoundedOrDiscarded(response.text);
    reply.Text = response.text.empty() ? response.error.message : response.text;
    return reply;
}

// Never follows a redirect: the header holds the key. An answer over 8 MB ends the request.
Reply Send(const char* method, const std::string& url, const cpr::Header& header, const json& body) {
    ThrowIfStopped();
    CappedBodyAccumulator answer(8u * 1024u * 1024u);
    cpr::Session session;
    session.SetUrl(cpr::Url{url});
    session.SetHeader(header);
    session.SetRedirect(cpr::Redirect{0L});
    session.SetTimeout(cpr::Timeout{30000});
    if (!body.is_null()) {
        session.SetBody(cpr::Body{body.dump()});
    }
    session.SetWriteCallback(
        cpr::WriteCallback{[&answer](const std::string& data, intptr_t) { return answer.Append(data); }});
    const std::string verb = method;
    cpr::Response response = verb == "POST"     ? session.Post()
                             : verb == "PATCH"  ? session.Patch()
                             : verb == "DELETE" ? session.Delete()
                                                : session.Get();
    response.text = answer.TakeBody();
    return ToReply(response);
}

// A storage service's answer is not read, so its size does not matter.
cpr::WriteCallback IgnoreAnswer() {
    return cpr::WriteCallback{[](const std::string&, intptr_t) { return true; }};
}

// The value at `path` (object keys), or null where a step is missing or no object.
json At(const json& from, const std::vector<std::string>& path) {
    const json* here = &from;
    for (const std::string& key : path) {
        const auto next = here->is_object() ? here->find(key) : here->end();
        if (!here->is_object() || next == here->end()) {
            return json();
        }
        here = &*next;
    }
    return *here;
}

std::string TextAt(const json& from, const std::vector<std::string>& path) {
    const json value = At(from, path);
    return value.is_string() ? value.get<std::string>() : std::string();
}

bool IsLocalHttp(const std::string& url) {
    return url.compare(0, 7, "http://") == 0 && !TrackerHttpPure::ShouldUpgradeCleartextBase(url);
}

// https. This machine only when the tracker itself is a stand-in on this machine: a remote service must not be able to
// send requests to programs running here.
bool IsSafeUploadUrl(const std::string& url, const std::string& trackerUrl) {
    return url.compare(0, 8, "https://") == 0 || (IsLocalHttp(url) && IsLocalHttp(trackerUrl));
}

bool HasControlByte(const std::string& text) {
    return std::any_of(text.begin(), text.end(), [](char c) {
        const unsigned char byte = static_cast<unsigned char>(c);
        return byte < 0x20 || byte == 0x7F;
    });
}

// A header an upload reply asks for: no line break that would start another header or request, and none of the headers
// that decide where the request goes or where it ends.
bool IsSafeUploadHeader(std::string name, const std::string& value) {
    std::transform(name.begin(), name.end(), name.begin(),
                   [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; });
    const bool token =
        !name.empty() && name.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789-_") == std::string::npos;
    return token && !HasControlByte(value) && name != "host" && name != "content-length" &&
           name != "transfer-encoding" && name != "connection";
}

// Write a field, read it back.

using ReadIssue = std::function<Result<CachedTicket, TrackerError>()>;

Result<CachedTicket, TrackerError> ReadByKey(ITrackerIssueReader& reader, const TrackerConfig& cfg,
                                             const std::string& key) {
    using TicketResult = Result<CachedTicket, TrackerError>;
    const auto rows = reader.FetchIssuesForKeys(cfg, {key}, ViewsStore());
    if (!rows) {
        return TicketResult::Err(rows.error());
    }
    return rows.value().empty() ? TicketResult::Err(TrackerErrorNotFound("the issue was not returned"))
                                : TicketResult::Ok(rows.value().front());
}

// A value to write to a field, and the text its cell must show afterwards.
struct Sample {
    std::string Value;
    std::string Shown; // empty: the account holds nothing to choose
};

// The text a cell shows for a stored value: a row can hold an id where the grid shows a name.
std::string Show(const ITrackerIssueReader& reader, const TrackerField& field, const std::string& stored) {
    return reader.ResolveDisplayValue(field.Id, &field, stored);
}

// A value the field does not already show, or the read-back would prove nothing.
Sample SampleFor(const TrackerField& field, const std::vector<TrackerUser>& users, const std::string& shownNow) {
    for (const TrackerFieldOption& option : field.AllowedValueOptions) {
        if (!option.Disabled && !option.Value.empty() && option.Value != shownNow) {
            return {option.Id.empty() ? option.Value : option.Id, option.Value};
        }
    }
    if (field.Id == "assignee" && field.AllowedValueOptions.empty()) {
        for (const TrackerUser& user : users) {
            if (!user.DisplayName.empty() && user.DisplayName != shownNow) {
                return {user.AccountId, user.DisplayName};
            }
        }
    }
    // Text typed into any other field would be a made-up label, milestone or person.
    const bool freeText = field.Id == "summary" || field.Id == "description" || field.Id.compare(0, 4, "pv2.") == 0;
    std::string value;
    if (field.Family == TrackerFieldFamily::Text && freeText) {
        value = Title("text");
    } else if (field.Family == TrackerFieldFamily::Number) {
        value = "3";
    } else if (field.Family == TrackerFieldFamily::Date) {
        value = "2030-01-15";
    }
    return value == shownNow ? Sample() : Sample{value, value};
}

// Reads until `accept` is true. A search index can lag behind a write, so a few tries are allowed.
Result<CachedTicket, TrackerError> ReadUntil(const ReadIssue& read,
                                             const std::function<bool(const CachedTicket&)>& accept) {
    Result<CachedTicket, TrackerError> ticket = read();
    for (int wait = 1; wait < 8 && !(ticket && accept(ticket.value())); ++wait) {
        Pause(wait);
        ticket = read();
    }
    return ticket;
}

struct FieldChecks {
    const char* Tracker;
    ITrackerBackend& Client;
    const TrackerConfig& Cfg;
    std::string Key;
    ReadIssue Read;
};

// False when the issue could not be read at all, which would fail every other field the same way.
bool CheckField(Report& report, const FieldChecks& on, const TrackerField& field,
                const std::vector<TrackerUser>& users) {
    const std::string name = std::string(on.Tracker) + " field " + field.Id;
    const ITrackerIssueReader& reader = on.Client.Reader();
    const auto before = ReadUntil(on.Read, [](const CachedTicket&) { return true; });
    if (!before) {
        report.Check(name, false, "the issue could not be read: " + before.error().Detail);
        return false;
    }
    const Sample sample = SampleFor(field, users, Show(reader, field, before.value().GetFieldValue(field.Id)));
    if (sample.Shown.empty()) {
        report.Skip(name, "nothing to choose: not writable, or the account holds no other value");
        return true;
    }
    const TrackerError written = field.Family == TrackerFieldFamily::Sprint
                                     ? on.Client.Mutations()->AddIssueToSprint(on.Key, sample.Value)
                                     : on.Client.Mutations()->UpdateField(on.Key, field, {sample.Value});
    if (!written.IsOk()) {
        report.Check(name, false, "write refused: " + written.Detail);
        return true;
    }
    const auto shown = [&](const CachedTicket& ticket) { return Show(reader, field, ticket.GetFieldValue(field.Id)); };
    const auto after = ReadUntil(on.Read, [&](const CachedTicket& t) { return shown(t) == sample.Shown; });
    report.Check(name, after && shown(after.value()) == sample.Shown,
                 after ? "wrote '" + sample.Shown + "', read '" + shown(after.value()) + "'"
                       : "read failed: " + after.error().Detail);
    return true;
}

// Every writable field of the catalog for which `wanted` is true.
void CheckFields(Report& report, const FieldChecks& on, const std::string& project,
                 const std::function<bool(const TrackerField&)>& wanted) {
    const auto catalog = on.Client.FieldCatalog()->FetchFieldCatalog(on.Cfg, project);
    const std::string name = std::string(on.Tracker) + " field list";
    // A warning names a list that could not be loaded; its field is then skipped below, so it has to fail here.
    report.Check(name, catalog && catalog.value().Warning.empty(),
                 catalog ? catalog.value().Warning : catalog.error().Detail);
    if (!catalog) {
        return;
    }
    int offered = 0;
    for (const TrackerField& field : catalog.value().Fields) {
        ThrowIfStopped();
        if (!field.ReadOnly && field.Id != "issuetype" && field.Id != "parent" && wanted(field)) {
            ++offered;
            if (!CheckField(report, on, field, catalog.value().Users)) {
                return;
            }
        }
    }
    if (offered == 0) {
        report.Check(std::string(on.Tracker) + " fields", false, "the field list holds no field to write");
    }
}

// The key of a new throwaway issue, or empty when it could not be created.
std::string CreateIssue(Report& report, const char* tracker, ITrackerBackend& client, const std::string& project) {
    IssueDraft draft;
    draft.ProjectKey = project;
    draft.FieldValues["summary"] = Title(tracker);
    draft.FieldValues["description"] = "Made by the Smatchet live write check. Safe to delete.";
    ITrackerIssueMutations& mutations = *client.Mutations();
    const auto payload = mutations.BuildCreatePayload(draft, {});
    const auto created =
        payload ? mutations.CreateIssue(payload.value()) : Result<std::string, TrackerError>::Err(payload.error());
    const std::string key = created ? created.value() : std::string();
    report.Check(std::string(tracker) + " new issue", !key.empty(),
                 created ? (key.empty() ? "created, but no key came back" : key) : created.error().Detail);
    return key;
}

// Plane.

// The three requests of a Plane upload, then the list of attachments. The client has no upload yet: this checks the
// protocol the client is going to use, as Plane's own SDK does it.
void CheckPlaneUpload(Report& report, const std::string& attachmentsUrl, const cpr::Header& header) {
    const char* const name = "Plane upload";
    const std::string text = kFileText;
    const Reply asked =
        Send("POST", attachmentsUrl, header, json{{"name", kFileName}, {"type", "text/plain"}, {"size", text.size()}});
    const std::string uploadUrl = TextAt(asked.Body, {"upload_data", "url"});
    const std::string assetId = TextAt(asked.Body, {"asset_id"});
    const json fields = At(asked.Body, {"upload_data", "fields"});
    if (!IsSafeUploadUrl(uploadUrl, attachmentsUrl) || assetId.empty() || !fields.is_object()) {
        report.Check(name, false, "no upload address: HTTP " + std::to_string(asked.Status));
        return;
    }
    cpr::Multipart form{};
    for (auto it = fields.begin(); it != fields.end(); ++it) {
        if (HasControlByte(it.key())) {
            report.Check(name, false, "the reply asks for an unsafe form field");
            return;
        }
        form.parts.emplace_back(it.key(), it.value().is_string() ? it.value().get<std::string>() : it.value().dump());
    }
    form.parts.emplace_back("file", cpr::Buffer{text.begin(), text.end(), kFileName}, "text/plain");
    // No key: the address belongs to a storage service.
    const cpr::Response stored =
        cpr::Post(cpr::Url{uploadUrl}, form, IgnoreAnswer(), cpr::Redirect{0L}, cpr::Timeout{30000});
    if (stored.status_code < 200 || stored.status_code >= 300) {
        report.Check(name, false, "the storage service answered HTTP " + std::to_string(stored.status_code));
        return;
    }
    const Reply confirmed = Send("PATCH", attachmentsUrl + assetId + "/", header, json{{"is_uploaded", true}});
    const Reply listed = Send("GET", attachmentsUrl, header, json());
    const bool shown =
        listed.Body.is_array() && std::any_of(listed.Body.begin(), listed.Body.end(), [&](const json& row) {
            return TextAt(row, {"id"}) == assetId && TextAt(row, {"attributes", "name"}) == kFileName;
        });
    report.Check(name, confirmed.Status == 204 && shown,
                 "confirm HTTP " + std::to_string(confirmed.Status) + ", " + (shown ? "listed" : "not listed"));
}

void CheckPlane(Report& report) {
    TrackerConfig cfg = ConfigManager::Load();
    cfg.TrackerType = "Plane";
    cfg.PlaneApiKey = report.Secret("SMATCHET_PLANE_LIVE_API_KEY");
    cfg.PlaneWorkspaceSlug = EnvOr("SMATCHET_PLANE_LIVE_WORKSPACE", "");
    cfg.PlaneUrl = TrackerHttpPure::UpgradeCleartextBase(EnvOr("SMATCHET_PLANE_LIVE_BASE_URL", "https://api.plane.so"));
    const std::string project = EnvOr("SMATCHET_PLANE_LIVE_PROJECT_ID", "");
    if (cfg.PlaneApiKey.empty()) {
        report.Skip("Plane", "SMATCHET_PLANE_LIVE_API_KEY is not set");
        return;
    }
    if (cfg.PlaneWorkspaceSlug.empty() || project.empty()) {
        report.Check("Plane settings", false, "set SMATCHET_PLANE_LIVE_WORKSPACE and SMATCHET_PLANE_LIVE_PROJECT_ID");
        return;
    }
    cfg.JqlQuery = json{{"project_id", project}}.dump();
    ConfigManager::Save(cfg); // creates and updates read the settings themselves
    PlaneClient client;

    const std::string key = CreateIssue(report, "Plane", client, project);
    if (key.empty()) {
        return;
    }
    const FieldChecks on = {"Plane", client, cfg, key, [&]() { return ReadByKey(client.Reader(), cfg, key); }};
    CheckFields(report, on, project, [](const TrackerField&) { return true; });

    const cpr::Header header{{"X-API-Key", cfg.PlaneApiKey}, {"Content-Type", "application/json"}};
    const std::string name =
        TextAt(Send("GET", cfg.PlaneUrl + "/api/v1/users/me/", header, json()).Body, {"display_name"});
    const auto people = client.SearchUsersByQuery(cfg, name);
    report.Check("Plane people search", people && !people.value().empty(),
                 people ? std::to_string(people.value().size()) + " found" : people.error().Detail);
    const std::string workspace = cfg.PlaneUrl + "/api/v1/workspaces/" + cfg.PlaneWorkspaceSlug;
    const std::string id = TextAt(Send("GET", workspace + "/work-items/" + key + "/", header, json()).Body, {"id"});
    if (id.empty()) {
        report.Check("Plane upload", false, "the new work item's id could not be read; delete " + key + " by hand");
        return;
    }
    const std::string item = workspace + "/projects/" + project + "/work-items/" + id + "/";
    CheckPlaneUpload(report, item + "attachments/", header);
    const Reply removed = Send("DELETE", item, header, json());
    report.Line("INFO", "Plane cleanup", key + ": " + (removed.Status == 204 ? "deleted" : removed.Describe()));
}

// Linear.

struct GraphQl {
    std::string Url;
    cpr::Header Header;

    Reply Ask(const std::string& document, const json& variables) const {
        return Send("POST", Url, Header, json{{"query", document}, {"variables", variables}});
    }
};

// Asks for an address, sends the bytes there, attaches the file to the issue, reads the attachments. The client has no
// upload yet: this checks the protocol it is going to use.
void CheckLinearUpload(Report& report, const GraphQl& linear, const std::string& issue) {
    const char* const name = "Linear upload";
    const std::string text = kFileText;
    const Reply asked = linear.Ask("mutation($c:String!,$f:String!,$s:Int!){ fileUpload(contentType:$c,filename:$f,"
                                   "size:$s){ uploadFile{ uploadUrl assetUrl headers{ key value } } } }",
                                   json{{"c", "text/plain"}, {"f", kFileName}, {"s", text.size()}});
    const std::vector<std::string> filePath = {"data", "fileUpload", "uploadFile"};
    const json file = At(asked.Body, filePath);
    const std::string uploadUrl = TextAt(file, {"uploadUrl"});
    const std::string assetUrl = TextAt(file, {"assetUrl"});
    if (!IsSafeUploadUrl(uploadUrl, linear.Url) || assetUrl.empty()) {
        report.Check(name, false, "no upload address: HTTP " + std::to_string(asked.Status));
        return;
    }
    cpr::Header putHeader{{"Content-Type", "text/plain"}}; // no key: the address is a storage service
    for (const json& header : At(file, {"headers"})) {
        const std::string key = TextAt(header, {"key"});
        const std::string value = TextAt(header, {"value"});
        if (!IsSafeUploadHeader(key, value)) {
            report.Check(name, false, "the reply asks for an unsafe header");
            return;
        }
        putHeader[key] = value;
    }
    const cpr::Response stored = cpr::Put(cpr::Url{uploadUrl}, putHeader, cpr::Body{text}, IgnoreAnswer(),
                                          cpr::Redirect{0L}, cpr::Timeout{30000});
    if (stored.status_code < 200 || stored.status_code >= 300) {
        report.Check(name, false, "the storage service answered HTTP " + std::to_string(stored.status_code));
        return;
    }
    const Reply attached = linear.Ask("mutation($i:AttachmentCreateInput!){ attachmentCreate(input:$i){ success } }",
                                      json{{"i", {{"issueId", issue}, {"title", kFileName}, {"url", assetUrl}}}});
    const Reply listed =
        linear.Ask("query($id:String!){ issue(id:$id){ attachments{ nodes{ title url } } } }", json{{"id", issue}});
    const json rows = At(listed.Body, {"data", "issue", "attachments", "nodes"});
    const bool shown = rows.is_array() && std::any_of(rows.begin(), rows.end(), [&](const json& row) {
                           return TextAt(row, {"url"}) == assetUrl && TextAt(row, {"title"}) == kFileName;
                       });
    report.Check(name, shown, shown ? "listed" : "not listed; attach " + attached.Describe());
}

// The client sends the person's profile address alone. A link to it is tried too, in case that is needed one day.
// A mention keeps the person's id in the comment's stored form; a plain link does not.
void CheckLinearMention(Report& report, const GraphQl& linear, const std::string& key) {
    const Reply me = linear.Ask("query{ viewer{ id url displayName } }", json::object());
    const std::string id = TextAt(me.Body, {"data", "viewer", "id"});
    const std::string url = TextAt(me.Body, {"data", "viewer", "url"});
    if (id.empty() || url.empty()) {
        report.Check("Linear mention", false, "the account could not be read: " + me.Describe());
        return;
    }
    const std::string person = TextAt(me.Body, {"data", "viewer", "displayName"});
    std::string worked;
    const std::vector<std::pair<const char*, std::string>> forms = {{"address", url},
                                                                    {"link", "[@" + person + "](" + url + ")"}};
    for (const auto& form : forms) {
        const Reply posted =
            linear.Ask("mutation($i:CommentCreateInput!){ commentCreate(input:$i){ comment{ bodyData } } }",
                       json{{"i", {{"issueId", key}, {"body", "Live check: " + form.second + " done"}}}});
        const json stored = At(posted.Body, {"data", "commentCreate", "comment", "bodyData"});
        const std::string text = stored.is_string() ? stored.get<std::string>() : stored.dump();
        if (text.find(id) != std::string::npos) {
            worked += std::string(worked.empty() ? "" : ", ") + form.first;
        } else if (!stored.is_string()) {
            report.Line("INFO", std::string("Linear mention as ") + form.first, posted.Describe());
        }
    }
    report.Check("Linear mention", !worked.empty(),
                 worked.empty() ? "neither form became a mention" : "stored as a mention: " + worked);
}

// A mention through the client: found by the search, posted as a token, and read back as the offline queue reads it
// when it asks whether the comment is there already.
void CheckLinearPeople(Report& report, LinearClient& client, const TrackerConfig& cfg, const GraphQl& linear,
                       const std::string& key) {
    const std::string name =
        TextAt(linear.Ask("query{ viewer{ displayName } }", json::object()).Body, {"data", "viewer", "displayName"});
    const auto found = client.SearchUsersByQuery(cfg, name);
    const std::vector<TrackerUser> people = found ? found.value() : std::vector<TrackerUser>();
    const auto me = std::find_if(people.begin(), people.end(),
                                 [&name](const TrackerUser& user) { return user.DisplayName == name; });
    report.Check("Linear people search", me != people.end(),
                 found ? std::to_string(people.size()) + " found" : found.error().Detail);
    if (me == people.end()) {
        return;
    }
    const std::string text = "Live check of the app: [@" + name + "](mention:" + me->AccountId + "), done";
    const TrackerError posted = client.AddIssueCommentPlain(cfg, key, text);
    const auto comments = client.FetchIssueComments(key);
    const bool recognised = comments && smatchet::pendingaction::CommentAlreadyPosted(comments.value(), text, 0);
    report.Check("Linear mention through the app", posted.IsOk() && recognised,
                 !posted.IsOk()                          ? posted.Detail
                 : comments && !comments.value().empty() ? "read back as: " + comments.value().back().Body
                                                         : "not read back");
}

// The view query a key turns into filters by issue number. A number nobody has must find nothing: with one issue in the
// team, a dropped filter would still find the right one.
void CheckLinearNumberFilter(Report& report, LinearClient& client, const TrackerConfig& cfg, const std::string& key) {
    TrackerConfig view = cfg;
    std::string error;
    std::string warning;
    view.JqlQuery = client.BuildIssueKeyQuery(key);
    const std::vector<CachedTicket> found = client.FetchIssues(nullptr, &view, nullptr, &error, &warning);
    view.JqlQuery = client.BuildIssueKeyQuery(cfg.LinearTeamKey + "-99999999");
    std::string noneError;
    std::string noneWarning;
    const std::vector<CachedTicket> none = client.FetchIssues(nullptr, &view, nullptr, &noneError, &noneWarning);
    const std::string problems = error + warning + noneError + noneWarning;
    report.Check("Linear number filter",
                 problems.empty() && found.size() == 1 && found.front().id == key && none.empty(),
                 std::to_string(found.size()) + " issue(s) for " + key + ", " + std::to_string(none.size()) +
                     " for an unused number " + problems);
}

void CheckLinear(Report& report) {
    TrackerConfig cfg = ConfigManager::Load();
    cfg.TrackerType = "Linear";
    cfg.LinearApiKey = report.Secret("SMATCHET_LINEAR_LIVE_API_KEY");
    cfg.LinearBaseUrl =
        TrackerHttpPure::UpgradeCleartextBase(EnvOr("SMATCHET_LINEAR_LIVE_BASE_URL", "https://api.linear.app/graphql"));
    cfg.LinearTeamKey = EnvOr("SMATCHET_LINEAR_LIVE_TEAM_KEY", "");
    if (cfg.LinearApiKey.empty()) {
        report.Skip("Linear", "SMATCHET_LINEAR_LIVE_API_KEY is not set");
        return;
    }
    if (cfg.LinearTeamKey.empty()) {
        report.Check("Linear settings", false, "set SMATCHET_LINEAR_LIVE_TEAM_KEY");
        return;
    }
    ConfigManager::Save(cfg);
    LinearClient client(cfg.LinearBaseUrl, cfg.LinearApiKey);
    const std::string key = CreateIssue(report, "Linear", client, cfg.LinearTeamKey);
    if (key.empty()) {
        return;
    }
    const FieldChecks on = {"Linear", client, cfg, key, [&]() { return ReadByKey(client.Reader(), cfg, key); }};
    CheckFields(report, on, cfg.LinearTeamKey, [](const TrackerField&) { return true; });

    CheckLinearNumberFilter(report, client, cfg, key);

    const GraphQl linear = {cfg.LinearBaseUrl,
                            {{"Authorization", cfg.LinearApiKey}, {"Content-Type", "application/json"}}};
    CheckLinearUpload(report, linear, key);
    CheckLinearMention(report, linear, key);
    CheckLinearPeople(report, client, cfg, linear, key);
    const Reply removed = linear.Ask("mutation($id:String!){ issueArchive(id:$id){ success } }", json{{"id", key}});
    const bool archived = At(removed.Body, {"data", "issueArchive", "success"}) == json(true);
    report.Line("INFO", "Linear cleanup", key + ": " + (archived ? "archived" : removed.Describe()));
}

// GitHub.

std::string RestIssueUrl(const TrackerConfig& cfg, const std::string& key) {
    const std::size_t hash = key.rfind('#');
    return cfg.GitHubBaseUrl + "/repos/" + cfg.GitHubOwner + "/" + cfg.GitHubRepo + "/issues/" +
           (hash == std::string::npos ? std::string() : key.substr(hash + 1));
}

void CheckGitHubMention(Report& report, GitHubClient& client, const TrackerConfig& cfg, const cpr::Header& header,
                        const std::string& key) {
    const std::string login = TextAt(Send("GET", cfg.GitHubBaseUrl + "/user", header, json()).Body, {"login"});
    if (login.empty()) {
        report.Check("GitHub mention", false, "the token's own account could not be read");
        return;
    }
    const auto people = client.SearchUsersByQuery(cfg, login);
    report.Check("GitHub people search",
                 people && std::any_of(people.value().begin(), people.value().end(),
                                       [&](const TrackerUser& user) { return user.AccountId == login; }),
                 people ? std::to_string(people.value().size()) + " found" : people.error().Detail);

    const TrackerError posted =
        client.AddIssueCommentPlain(cfg, key, "Live check: [@" + login + "](mention:" + login + ") done");
    cpr::Header rendered = header;
    rendered["Accept"] = "application/vnd.github.full+json"; // the Markdown and GitHub's HTML
    const Reply listed = Send("GET", RestIssueUrl(cfg, key) + "/comments", rendered, json());
    const json last = listed.Body.is_array() && !listed.Body.empty() ? listed.Body.back() : json();
    const bool ok = posted.IsOk() && TextAt(last, {"body"}) == "Live check: @" + login + " done" &&
                    TextAt(last, {"body_html"}).find("user-mention") != std::string::npos;
    report.Check("GitHub mention", ok, posted.IsOk() ? TextAt(last, {"body"}) : posted.Detail);
}

// The issue's row as a sync reads it. A board that could not be read is a warning here, and fails the check.
Result<CachedTicket, TrackerError> ReadBySearch(GitHubClient& client, TrackerConfig cfg, const std::string& key) {
    using TicketResult = Result<CachedTicket, TrackerError>;
    cfg.JqlQuery = client.BuildIssueKeyQuery(key);
    std::string error;
    std::string warning;
    const std::vector<CachedTicket> rows = client.FetchIssues(nullptr, &cfg, nullptr, &error, &warning);
    const auto row = std::find_if(rows.begin(), rows.end(), [&](const CachedTicket& t) { return t.id == key; });
    // A warning can mean that the board's values are missing from the row.
    return row == rows.end() || !warning.empty()
               ? TicketResult::Err(TrackerErrorNotFound("not read in full by search. " + error + " " + warning))
               : TicketResult::Ok(*row);
}

void CheckGitHubBoard(Report& report, GitHubClient& client, const TrackerConfig& cfg, const cpr::Header& header,
                      const std::string& key) {
    if (cfg.GitHubProjectNumber <= 0) {
        report.Skip("GitHub board", "SMATCHET_GITHUB_LIVE_PROJECT_NUMBER is not set");
        return;
    }
    const GraphQl github = {cfg.GitHubBaseUrl + "/graphql", header};
    const Reply board = github.Ask("query($o:String!,$n:Int!){ repositoryOwner(login:$o){ ... on ProjectV2Owner{ "
                                   "projectV2(number:$n){ id } } } }",
                                   json{{"o", cfg.GitHubOwner}, {"n", cfg.GitHubProjectNumber}});
    const std::string boardId = TextAt(board.Body, {"data", "repositoryOwner", "projectV2", "id"});
    const std::string issueId = TextAt(Send("GET", RestIssueUrl(cfg, key), header, json()).Body, {"node_id"});
    const Reply added =
        github.Ask("mutation($p:ID!,$c:ID!){ addProjectV2ItemById(input:{projectId:$p,contentId:$c}){ item{ id } } }",
                   json{{"p", boardId}, {"c", issueId}});
    const std::string itemId = TextAt(added.Body, {"data", "addProjectV2ItemById", "item", "id"});
    report.Check("GitHub board item", !itemId.empty(), itemId.empty() ? added.Describe() : "added");
    if (itemId.empty()) {
        return;
    }
    const FieldChecks on = {"GitHub board", client, cfg, key, [&]() { return ReadBySearch(client, cfg, key); }};
    CheckFields(report, on, cfg.GitHubOwner + "/" + cfg.GitHubRepo,
                [](const TrackerField& field) { return field.Id.compare(0, 4, "pv2.") == 0; });
    github.Ask("mutation($p:ID!,$i:ID!){ deleteProjectV2Item(input:{projectId:$p,itemId:$i}){ deletedItemId } }",
               json{{"p", boardId}, {"i", itemId}});
}

void CheckGitHub(Report& report) {
    TrackerConfig cfg = ConfigManager::Load();
    cfg.TrackerType = "github";
    cfg.GitHubPat = report.Secret("SMATCHET_GITHUB_LIVE_PAT");
    cfg.GitHubBaseUrl =
        TrackerHttpPure::UpgradeCleartextBase(EnvOr("SMATCHET_GITHUB_LIVE_BASE_URL", "https://api.github.com"));
    cfg.GitHubOwner = EnvOr("SMATCHET_GITHUB_LIVE_OWNER", "");
    cfg.GitHubRepo = EnvOr("SMATCHET_GITHUB_LIVE_REPO", "");
    cfg.GitHubProjectNumber = std::atoi(EnvOr("SMATCHET_GITHUB_LIVE_PROJECT_NUMBER", "0").c_str());
    if (cfg.GitHubPat.empty()) {
        report.Skip("GitHub", "SMATCHET_GITHUB_LIVE_PAT is not set");
        return;
    }
    if (cfg.GitHubOwner.empty() || cfg.GitHubRepo.empty()) {
        report.Check("GitHub settings", false, "set SMATCHET_GITHUB_LIVE_OWNER and SMATCHET_GITHUB_LIVE_REPO");
        return;
    }
    ConfigManager::Save(cfg);
    GitHubClient client(cfg.GitHubBaseUrl, cfg.GitHubPat);
    const std::string project = cfg.GitHubOwner + "/" + cfg.GitHubRepo;
    const std::string key = CreateIssue(report, "GitHub", client, project);
    if (key.empty()) {
        return;
    }
    const cpr::Header header{{"Authorization", "Bearer " + cfg.GitHubPat},
                             {"Accept", "application/vnd.github+json"},
                             {"User-Agent", "Smatchet-live-check"}};
    const FieldChecks on = {"GitHub", client, cfg, key, [&]() { return ReadByKey(client.Reader(), cfg, key); }};
    CheckFields(report, on, project, [](const TrackerField& field) { return field.Id.compare(0, 4, "pv2.") != 0; });
    CheckGitHubMention(report, client, cfg, header, key);
    CheckGitHubBoard(report, client, cfg, header, key);
    const Reply closed = Send("PATCH", RestIssueUrl(cfg, key), header, json{{"state", "closed"}});
    report.Line("INFO", "GitHub cleanup", key + ": " + (closed.Status == 200 ? "closed" : closed.Describe()));
}

} // namespace

int main() {
    if (std::getenv("CI") != nullptr) {
        std::printf("[REFUSED] CI is set: these checks write to real accounts and never run in CI.\n");
        return 2;
    }
    if (EnvOr("SMATCHET_LIVE_WRITES", "") != "1") {
        std::printf("[SKIP] Set SMATCHET_LIVE_WRITES=1 to run the live write checks (throwaway accounts only).\n");
        return 0;
    }
    smatchet_tests::ForgetAppSettings();
    for (const int stop : {SIGINT, SIGTERM, SIGHUP, SIGQUIT}) {
        std::signal(stop, &OnStopSignal);
    }
    std::signal(SIGPIPE, SIG_IGN); // output cut off by `| head` must not end the run before the keys are removed
    // A stand-in on this machine is reached directly: its cleartext requests hold a key, which no proxy may see.
    const std::string direct = EnvOr("no_proxy", EnvOr("NO_PROXY", "").c_str());
    if (direct != "*") {
        ::setenv("no_proxy", (direct + (direct.empty() ? "" : ",") + "localhost,127.0.0.0/8,::1").c_str(), 1);
    }
    ::umask(S_IRWXG | S_IRWXO);       // the settings below hold the keys: readable by this user only
    smatchet_tests::TestEnvGuard env; // private settings folder, removed on the way out
    Report report;
    const std::vector<std::pair<const char*, void (*)(Report&)>> trackers = {
        {"Plane", &CheckPlane}, {"Linear", &CheckLinear}, {"GitHub", &CheckGitHub}};
    for (const auto& tracker : trackers) {
        if (g_stopRequested != 0) {
            break;
        }
        try {
            tracker.second(report);
        } catch (const std::exception& ex) {
            report.Check(tracker.first, false, std::string("stopped by an exception: ") + ex.what());
        }
    }
    std::printf("\n=== %d passed, %d failed, %d skipped ===\n", report.Passed, report.Failed, report.Skipped);
    if (report.Passed + report.Failed == 0) {
        std::printf("Nothing was checked: no tracker's key is set.\n");
        return 2;
    }
    return report.Failed == 0 ? 0 : 1;
}
