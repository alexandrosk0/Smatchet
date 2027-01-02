// Slice 2 of docs/plans/shipped/autonomous-debugging-no-creds.md — pure-logic helpers
// extracted from PlaneIssueSearch.cpp. No cpr, no Logger, no PlaneClient
// instance state. See PlaneIssueMappingPure.h for the contract.

#include "PlaneIssueMappingPure.h"

#include "PlaneJsonFieldPure.h"

#include "Json/BoundedJsonParse.h"
#include "StringUtil.h"
#include "UuidPure.h"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <string>
#include <unordered_set>
#include <utility>

namespace smatchet {
namespace plane {

namespace {

using smatchet::plane_pure::JsonFieldToString;

void TrimAsciiWs(std::string& s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front())) != 0) {
        s.erase(0, 1);
    }
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back())) != 0) {
        s.pop_back();
    }
}

std::string PlaneWorkItemTitleForDisplay(const nlohmann::json& issue) {
    std::string title = JsonFieldToString(issue, "name");
    TrimAsciiWs(title);
    return title;
}

// Resolve a value that Plane returns under one of three nesting shapes:
// `<base>_detail.<innerKey>` (object), `<base>.<innerKey>` (object), or the
// bare scalar `<base>`. Used for status, sprint (cycle), and issuetype.
std::string NestedDetailValue(const nlohmann::json& issue, const char* detailKey, const char* baseKey,
                              const char* innerKey) {
    if (issue.contains(detailKey) && issue[detailKey].is_object()) {
        return JsonFieldToString(issue[detailKey], innerKey);
    }
    if (issue.contains(baseKey) && issue[baseKey].is_object()) {
        return JsonFieldToString(issue[baseKey], innerKey);
    }
    return JsonFieldToString(issue, baseKey);
}

// Element `i` of the array `key`, or a null value when there is none.
const nlohmann::json& ArrayElement(const nlohmann::json& issue, const char* key, std::size_t i) {
    static const nlohmann::json kNull;
    const auto it = issue.find(key);
    return it != issue.end() && it->is_array() && i < it->size() ? (*it)[i] : kNull;
}

std::size_t ArraySize(const nlohmann::json& issue, const char* key) {
    const auto it = issue.find(key);
    return it != issue.end() && it->is_array() ? it->size() : 0;
}

// The name of assignee `i`: from the matching `assignee_details` entry, the expanded user object itself (Plane CE
// answers `expand=assignees` that way), the member list, else the id.
std::string PlaneAssigneeName(const nlohmann::json& issue, std::size_t i, const std::vector<UserDisplayLookup>& users) {
    const nlohmann::json& person = ArrayElement(issue, "assignees", i);
    const std::string id = person.is_string() ? person.get<std::string>() : JsonFieldToString(person, "id");
    std::string name = JsonFieldToString(ArrayElement(issue, "assignee_details", i), "display_name");
    if (name.empty()) {
        name = JsonFieldToString(person, "display_name");
    }
    if (name.empty() && !id.empty()) {
        const auto user =
            std::find_if(users.begin(), users.end(), [&id](const UserDisplayLookup& u) { return u.AccountId == id; });
        name = user != users.end() ? user->DisplayName : id;
    }
    return PlanePersonLabel(name);
}

// Every assignee's name, joined with ", ". Sorted, so a different order in Plane's answer is not a change.
std::string ResolvePlaneAssigneeNames(const nlohmann::json& issue, const std::vector<UserDisplayLookup>& users) {
    const std::size_t count = (std::max)(ArraySize(issue, "assignees"), ArraySize(issue, "assignee_details"));
    std::vector<std::string> names;
    names.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
        std::string name = PlaneAssigneeName(issue, i, users);
        if (!name.empty()) {
            names.push_back(std::move(name));
        }
    }
    std::sort(names.begin(), names.end());
    return JoinStrings(names, ", ");
}

// Labels — comma-separated display names. Prefer label_details, fall back to labels.
std::string ResolvePlaneLabelsString(const nlohmann::json& issue) {
    std::string labelStr;
    if (issue.contains("label_details") && issue["label_details"].is_array()) {
        for (const auto& lbl : issue["label_details"]) {
            if (!labelStr.empty())
                labelStr += ", ";
            std::string ln = JsonFieldToString(lbl, "name");
            if (ln.empty())
                ln = JsonFieldToString(lbl, "id");
            labelStr += ln;
        }
    } else if (issue.contains("labels") && issue["labels"].is_array()) {
        for (const auto& lbl : issue["labels"]) {
            if (!labelStr.empty())
                labelStr += ", ";
            if (lbl.is_object()) {
                std::string ln = JsonFieldToString(lbl, "name");
                if (ln.empty())
                    ln = JsonFieldToString(lbl, "id");
                labelStr += ln;
            } else if (lbl.is_string()) {
                labelStr += lbl.get<std::string>();
            }
        }
    }
    return labelStr;
}

// Identity + key fields: uuid, visual key, summary.
void MapPlaneIdentityFields(const nlohmann::json& issue, const std::string& projectIdentifier, CachedTicket& ticket) {
    const std::string uuid = JsonFieldToString(issue, "id");
    const std::string visualKey = PlaneVisualIssueKey(projectIdentifier, JsonFieldToString(issue, "sequence_id"), uuid);

    ticket.id = visualKey;
    ticket.fieldValues["uuid"] = uuid;
    ticket.fieldValues["key"] = visualKey;
    ticket.fieldValues["summary"] = PlaneWorkItemTitleForDisplay(issue);
}

// The key of the expanded parent, which can be in another project of the workspace. A parent that cannot be named
// leaves the field out: empty would say that there is none.
void MapPlaneParent(const nlohmann::json& issue, const ProjectIdentifierLookup& identifierOf, CachedTicket& ticket) {
    const auto parent = issue.find("parent");
    if (parent == issue.end()) {
        return;
    }
    if (parent->is_null()) {
        ticket.fieldValues["parent"] = std::string();
        return;
    }
    const std::string number = JsonFieldToString(*parent, "sequence_id");
    const std::string project = JsonFieldToString(*parent, "project_id");
    if (!identifierOf || project.empty() || number.empty() ||
        number.find_first_not_of("0123456789") != std::string::npos) {
        return;
    }
    std::string identifier;
    if (!identifierOf(project, identifier)) {
        ticket.ParentNotRead = true;
        return;
    }
    // Plane allows 12 characters. The value is copied into every row, so a huge one is not taken.
    constexpr std::size_t kMaxIdentifierBytes = 64;
    if (!identifier.empty() && identifier.size() <= kMaxIdentifierBytes) {
        ticket.fieldValues["parent"] = identifier + "-" + number;
    }
}

// Description (stripped + rich HTML round-trip) and created/updated timestamps.
void MapPlaneDescriptionAndTimestamps(const nlohmann::json& issue, CachedTicket& ticket) {
    ticket.fieldValues["created"] = JsonFieldToString(issue, "created_at");
    ticket.fieldValues["updated"] = JsonFieldToString(issue, "updated_at");
    ticket.fieldValues["description"] = JsonFieldToString(issue, "description_stripped");

    // Preserve original HTML so the long-text modal editor can round-trip via
    // Markdown without destroying formatting on save.
    const std::string descHtml = JsonFieldToString(issue, "description_html");
    if (!descHtml.empty()) {
        ticket.fieldRichValues["description"] = descHtml;
    }
}

} // namespace

std::string PlaneProjectIdOf(const nlohmann::json& issue) {
    const auto project = issue.find("project");
    return project != issue.end() && project->is_object() ? JsonFieldToString(*project, "id")
                                                          : JsonFieldToString(issue, "project");
}

std::string PlaneVisualIssueKey(const std::string& projectIdentifier, const std::string& sequenceId,
                                const std::string& uuid) {
    if (!projectIdentifier.empty() && !sequenceId.empty()) {
        return projectIdentifier + "-" + sequenceId;
    }
    if (!sequenceId.empty()) {
        return "#" + sequenceId;
    }
    return uuid;
}

CachedTicket MapPlaneWorkItemJsonToCachedTicket(const nlohmann::json& issue, const std::string& projectIdentifier,
                                                const std::vector<UserDisplayLookup>& users,
                                                const ProjectIdentifierLookup& identifierOf) {
    CachedTicket ticket;

    MapPlaneIdentityFields(issue, projectIdentifier, ticket);
    ticket.fieldValues["status"] = NestedDetailValue(issue, "state_detail", "state", "id");
    ticket.fieldValues["assignee"] = ResolvePlaneAssigneeNames(issue, users);
    ticket.fieldValues["priority"] = JsonFieldToString(issue, "priority");
    ticket.fieldValues["sprint"] = NestedDetailValue(issue, "cycle_details", "cycle", "id");
    ticket.fieldValues["labels"] = ResolvePlaneLabelsString(issue);
    MapPlaneDescriptionAndTimestamps(issue, ticket);
    ticket.fieldValues["issuetype"] = NestedDetailValue(issue, "type_detail", "type", "name");
    MapPlaneParent(issue, identifierOf, ticket);

    return ticket;
}

std::vector<CachedTicket> MapPlaneWorkItemsArrayToCachedTickets(
    const nlohmann::json& results, const std::string& projectIdentifier, const std::vector<UserDisplayLookup>& users,
    std::unordered_map<std::string, std::string>* outKeyToId, const ProjectIdentifierLookup& identifierOf) {
    std::vector<CachedTicket> out;
    if (!results.is_array()) {
        return out;
    }
    out.reserve(results.size());
    for (const auto& issue : results) {
        try {
            CachedTicket t = MapPlaneWorkItemJsonToCachedTicket(issue, projectIdentifier, users, identifierOf);
            if (t.id.empty()) {
                continue;
            }
            if (outKeyToId) {
                const auto uuidIt = t.fieldValues.find("uuid");
                if (uuidIt != t.fieldValues.end()) {
                    (*outKeyToId)[t.id] = uuidIt->second;
                }
            }
            out.push_back(std::move(t));
        } catch (const std::exception&) {
            // Silently skip — production fetcher logs at WARN; pure helper stays logger-free.
            continue;
        } catch (...) {
            continue;
        }
    }
    return out;
}

std::unordered_map<std::string, std::string> BuildPlaneAuthHeaders(const std::string& planeApiKey) {
    std::unordered_map<std::string, std::string> headers;
    headers["Accept"] = "application/json";
    headers["Content-Type"] = "application/json";
    headers["x-api-key"] = planeApiKey;
    return headers;
}

std::string NextPaginationCursor(const nlohmann::json& listPayload) {
    if (!listPayload.is_object()) {
        return std::string();
    }
    bool more = false;
    if (listPayload.contains("next_page_results") && listPayload["next_page_results"].is_boolean()) {
        more = listPayload["next_page_results"].get<bool>();
    }
    if (!more) {
        return std::string();
    }
    if (listPayload.contains("next_cursor") && listPayload["next_cursor"].is_string()) {
        return listPayload["next_cursor"].get<std::string>();
    }
    return std::string();
}

bool SaysNoPageFollows(const nlohmann::json& listPayload) {
    if (!listPayload.is_object()) {
        return listPayload.is_array();
    }
    const auto more = listPayload.find("next_page_results");
    return more != listPayload.end() && more->is_boolean() && !more->get<bool>();
}

std::string ExtractKeyFromPlaneQuery(const std::string& planeQueryJson) {
    if (planeQueryJson.empty()) {
        return std::string();
    }
    try {
        const nlohmann::json j = smatchet::json_safe::ParseBoundedOrDiscarded(planeQueryJson);
        if (j.is_object()) {
            auto it = j.find("key");
            if (it != j.end() && it->is_string()) {
                return it->get<std::string>();
            }
        }
    } catch (const std::exception&) {
        return std::string();
    }
    return std::string();
}

// A bare UUID is never a visual key: its last segment can, by chance, be all decimal digits and would then pass for a
// sequence number.
bool LooksLikePlaneUuid(const std::string& s) { return IsUuid(s); }

namespace {

// Splits `<identifier>-<sequence_id>` at the last '-'. False for a bare UUID (its last segment can be all digits),
// a key with no '-', an empty identifier, or a suffix that is not all digits.
bool SplitPlaneVisualKey(const std::string& key, std::string& outIdentifier, std::string& outSequence) {
    const std::string::size_type dash = key.rfind('-');
    if (LooksLikePlaneUuid(key) || dash == std::string::npos || dash == 0 || dash + 1 >= key.size()) {
        return false;
    }
    if (!std::all_of(key.begin() + static_cast<std::string::difference_type>(dash) + 1, key.end(),
                     [](char c) { return c >= '0' && c <= '9'; })) {
        return false;
    }
    outIdentifier = key.substr(0, dash);
    outSequence = key.substr(dash + 1);
    return true;
}

} // namespace

std::string PlaneProjectIdentifierOfKey(const std::string& key) {
    std::string identifier;
    std::string sequence;
    return SplitPlaneVisualKey(key, identifier, sequence) ? identifier : std::string();
}

std::string BuildPlaneIssueKeyQuery(const std::string& issueKey) {
    // The project lookup and the key filter compare exactly, and Plane's identifiers are uppercase.
    const std::string key = ToUpperAsciiCopy(issueKey);
    const std::string identifier = PlaneProjectIdentifierOfKey(key);
    if (identifier.empty()) {
        return std::string();
    }
    nlohmann::json query = nlohmann::json::object();
    query["project_id"] = identifier;
    query["key"] = key;
    // `replace`: a key that is not valid UTF-8 must not throw on the UI thread.
    return query.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
}

std::string BuildPlaneSequenceIdInFilter(const std::vector<std::string>& issueKeys) {
    if (issueKeys.empty()) {
        return std::string();
    }
    std::string out;
    std::unordered_set<std::string> seen;
    seen.reserve(issueKeys.size());
    for (const std::string& key : issueKeys) {
        // Any key that names no sequence_id abandons the whole filter, so the caller does the unfiltered sweep
        // rather than server-side-excluding an issue we still need.
        std::string identifier;
        std::string suffix;
        if (!SplitPlaneVisualKey(key, identifier, suffix)) {
            return std::string();
        }
        if (seen.insert(suffix).second) {
            if (!out.empty()) {
                out += ',';
            }
            out += suffix;
        }
    }
    return out;
}

std::string PlanePersonLabel(const std::string& displayName) {
    if (displayName.find(',') == std::string::npos) {
        return displayName;
    }
    std::string out;
    for (const std::string& part : SplitAndTrim(displayName)) {
        if (!out.empty()) {
            out += ' ';
        }
        out += part;
    }
    return out;
}

namespace {

// People are not named in an error text: it is kept in the audit trail, which bug reports copy.
bool NamesPeople(const char* noun) { return std::string(noun) == kPlaneMemberNoun; }

// Resolves one value that names a single entry. Empty `outError` and false = no such entry.
bool ResolveOnePlaneId(const std::string& value, const std::vector<UserDisplayLookup>& known, const char* noun,
                       std::string& outId, std::string& outError) {
    if (LooksLikePlaneUuid(value)) {
        outId = value;
        return true;
    }
    const UserDisplayLookup* byName = nullptr;
    for (const UserDisplayLookup& entry : known) {
        if (entry.AccountId == value) {
            outId = value;
            return true;
        }
        if (entry.DisplayName != value || (byName != nullptr && byName->AccountId == entry.AccountId)) {
            continue;
        }
        if (byName != nullptr) {
            outError = NamesPeople(noun) ? std::string("A chosen name belongs to more than one Plane ") + noun
                                         : std::string("More than one Plane ") + noun + " is called '" + value + "'";
            outError += ". Use the id instead.";
            return false;
        }
        byName = &entry;
    }
    if (byName == nullptr) {
        return false;
    }
    outId = byName->AccountId;
    return true;
}

} // namespace

Result<std::vector<std::string>> ResolvePlaneIds(const std::vector<std::string>& values,
                                                 const std::vector<UserDisplayLookup>& known, const char* noun) {
    using IdsResult = Result<std::vector<std::string>>;
    std::vector<std::string> ids;
    const auto add = [&ids](std::string id) {
        if (std::find(ids.begin(), ids.end(), id) == ids.end()) {
            ids.push_back(std::move(id));
        }
    };
    for (const std::string& value : values) {
        std::string id;
        std::string error;
        if (ResolveOnePlaneId(value, known, noun, id, error)) { // before splitting: a label name may hold a comma
            add(std::move(id));
            continue;
        }
        if (!error.empty()) {
            return IdsResult::Err(std::move(error));
        }
        for (const std::string& part : SplitAndTrim(value)) {
            if (ResolveOnePlaneId(part, known, noun, id, error)) {
                add(std::move(id));
            } else if (!error.empty()) {
                return IdsResult::Err(std::move(error));
            } else if (known.empty()) {
                add(part);
            } else {
                return IdsResult::Err((NamesPeople(noun) ? std::string("A chosen person") : "'" + part + "'") +
                                      " is not a known " + noun +
                                      " of this Plane project. Check the spelling or refresh the field list.");
            }
        }
    }
    return IdsResult::Ok(std::move(ids));
}

const std::vector<std::string>& PlanePriorities() {
    static const std::vector<std::string> kPriorities = {"none", "low", "medium", "high", "urgent"};
    return kPriorities;
}

Result<std::string> NormalizePlanePriority(const std::string& raw) {
    const std::string value = ToLowerAsciiCopy(TrimCopy(raw));
    if (value.empty()) {
        return Result<std::string>::Ok("none");
    }
    const std::vector<std::string>& known = PlanePriorities();
    if (std::find(known.begin(), known.end(), value) == known.end()) {
        return Result<std::string>::Err("'" + raw +
                                        "' is not a Plane priority. Use none, low, medium, high or urgent.");
    }
    return Result<std::string>::Ok(value);
}

nlohmann::json ToPlaneWireFields(const nlohmann::json& fields) {
    if (!fields.is_object()) {
        return nlohmann::json::object();
    }
    nlohmann::json wire = fields;
    const auto assignee = wire.find("assignee");
    if (assignee != wire.end()) {
        nlohmann::json people = nlohmann::json::array();
        if (assignee->is_string()) {
            for (const std::string& id : SplitAndTrim(assignee->get<std::string>())) {
                people.push_back(id);
            }
        } else if (assignee->is_array()) {
            people = *assignee;
        }
        wire.erase(assignee);
        wire["assignees"] = std::move(people);
    }
    const auto priority = wire.find("priority");
    if (priority != wire.end() &&
        (priority->is_null() || (priority->is_string() && priority->get<std::string>().empty()))) {
        *priority = "none";
    }
    return wire;
}

} // namespace plane
} // namespace smatchet
