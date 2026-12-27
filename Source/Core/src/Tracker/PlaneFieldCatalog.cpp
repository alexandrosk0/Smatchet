#include "PlaneClient.h"
#include "PlaneClient_Internal.h"
#include "PlaneFieldCatalogPure.h"
#include "PlaneIssueMappingPure.h"

#include "Json/BoundedJsonParse.h"
#include "Logger.h"
#include "StringUtil.h"
#include "TrackerHttpClient.h"
#include "TrackerHttpUtils.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <cpr/cpr.h>
#include <functional>
#include <iterator>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>

using smatchet::plane_detail::JsonFieldToString;
using smatchet::plane_detail::NormalizePlaneApiBase;
using smatchet::plane_detail::ParseHttpAuthority;
using smatchet::plane_detail::ResolvePlaneProject;
using smatchet::plane_detail::TrimAsciiWs;

namespace {

std::string FormatPlaneCatalogResourceWarn(const char* resourceLabel, int statusCode) {
    if (statusCode == 402) {
        return std::string(resourceLabel) + ": not available on current Plane plan (upgrade required)";
    }
    if (statusCode == 403) {
        return std::string(resourceLabel) + ": permission denied (HTTP 403)";
    }
    return std::string(resourceLabel) + ": HTTP " + std::to_string(statusCode);
}

bool IsPlanePlanGatedCatalogStatus(int statusCode) { return statusCode == 402; }

bool IsPlanePlanGatedCatalogWarn(const std::string& warn) {
    return warn.find("not available on current Plane plan") != std::string::npos;
}

/// Browser deep links use app.plane.so; strip accidental /api paths on cloud api host.
std::string NormalizePlaneWebBase(std::string base) {
    TrimAsciiWs(base);
    while (!base.empty() && (base.back() == '/' || base.back() == '\\')) {
        base.pop_back();
    }
    const auto scheme = base.find("://");
    if (scheme == std::string::npos) {
        return base;
    }
    const size_t hostStart = scheme + 3;
    size_t hostEnd = base.find('/', hostStart);
    if (hostEnd == std::string::npos) {
        hostEnd = base.size();
    }
    std::string hostLower;
    std::string portSuffix;
    ParseHttpAuthority(base, hostStart, hostEnd, hostLower, portSuffix);
    const std::string schemePrefix = base.substr(0, hostStart);
    if (hostLower == "api.plane.so") {
        return schemePrefix + std::string("app.plane.so") + portSuffix;
    }
    if (hostLower == "app.plane.so") {
        return schemePrefix + std::string("app.plane.so") + portSuffix;
    }
    return base;
}

// True when a list Plane rejected must fail the whole catalog: the caller then keeps the one it has, where an empty or
// cut list would replace it (#2932). A list this project or plan does not offer (402, 403, 404) is only a warning.
bool FailsCatalog(const TrackerError& error, bool cutShort) {
    return cutShort || error.IsRetryable() || error.Kind == TrackerErrorKind::Parse || error.HttpStatus == 401;
}

// Appends every row of a paged list. `outFailure` gets the first failure that must fail the catalog, and once it is
// set nothing more is asked for.
void AppendPagedResults(const std::string& listUrl, const cpr::Header& headers, std::vector<nlohmann::json>& outRows,
                        std::string* outWarn, const char* resourceLabel, TrackerError* outFailure,
                        const std::function<bool()>& cancelled = nullptr) {
    if (!outFailure->IsOk()) {
        return;
    }
    const std::string what = std::string("Loading Plane's list '") + resourceLabel + "'";
    std::string cursor;
    for (int page = 0; page < 100; ++page) {
        cpr::Parameters params;
        params.Add({"per_page", "100"});
        if (!cursor.empty()) {
            params.Add({"cursor", cursor});
        }
        auto response = TrackerGetLogged("PlaneClient", listUrl, headers, params, cancelled);
        if (response.status_code != 200) {
            TrackerError error = ClassifyRejectedTrackerResponse(response, DescribeRejectedResponse(what, response));
            if (FailsCatalog(error, page > 0)) {
                *outFailure = std::move(error);
            }
            if (outWarn && outWarn->empty()) {
                if (resourceLabel != nullptr && resourceLabel[0] != '\0') {
                    *outWarn = FormatPlaneCatalogResourceWarn(resourceLabel, static_cast<int>(response.status_code));
                } else {
                    *outWarn = "HTTP " + std::to_string(response.status_code);
                }
            }
            return;
        }
        std::string parseErr;
        const nlohmann::json j = smatchet::json_safe::ParseBounded(StripUtf8BomCopy(response.text), parseErr);
        if (!parseErr.empty()) {
            *outFailure = TrackerErrorParse(what + ": invalid JSON response");
            if (outWarn && outWarn->empty()) {
                *outWarn = (resourceLabel != nullptr && resourceLabel[0] != '\0')
                               ? std::string(resourceLabel) + ": invalid JSON response"
                               : std::string("Invalid JSON response");
            }
            return;
        }
        auto results = (j.is_object() && j.contains("results")) ? j["results"] : j;
        if (!results.is_array()) {
            *outFailure = TrackerErrorParse(what + ": the answer holds no list");
            return;
        }
        std::copy_if(results.begin(), results.end(), std::back_inserter(outRows),
                     [](const auto& row) { return row.is_object(); });
        bool more = false;
        if (j.is_object() && j.contains("next_page_results") && j["next_page_results"].is_boolean()) {
            more = j["next_page_results"].get<bool>();
        }
        cursor.clear();
        if (more && j.is_object() && j.contains("next_cursor") && j["next_cursor"].is_string()) {
            cursor = j["next_cursor"].get<std::string>();
        }
        if (!more || cursor.empty()) {
            break;
        }
    }
}

TrackerField MakeCoreField(const char* id, const char* name, const char* type, TrackerFieldFamily fam, bool readOnly) {
    TrackerField f;
    f.Id = id;
    f.Name = name;
    f.Type = type;
    f.Family = fam;
    f.ReadOnly = readOnly;
    f.IsUserType = (fam == TrackerFieldFamily::UserSingle || fam == TrackerFieldFamily::UserMulti);
    return f;
}

TrackerField MakePriorityField() {
    TrackerField f = MakeCoreField("priority", "Priority", "option", TrackerFieldFamily::SelectSingle, false);
    for (const std::string& priority : smatchet::plane::PlanePriorities()) {
        TrackerFieldOption option;
        option.Id = priority;
        option.Value = priority; // rows store the same spelling
        f.AllowedValueOptions.push_back(std::move(option));
    }
    return f;
}

// Phase: fetch the `states` list, build the status field's options + the parallel (id, name) cache
// pairs. Byte-for-byte mirror of the original inline states block. Appends a warning when nothing
// parsed. Returns neutral id-plus-name pairs rather than the private nested CachedState struct, so
// this free helper stays out of the class; the orchestrator widens the pairs into the typed cache.
TrackerField FetchPlaneStatesField(const std::string& planeApi, const TrackerConfig& cfg,
                                   const std::string& planeProjectId, const cpr::Header& headers,
                                   std::vector<std::pair<std::string, std::string>>& outStates,
                                   std::vector<std::string>& warns, TrackerError& failure,
                                   const std::function<bool()>& cancelled = nullptr) {
    TrackerField statusField = MakeCoreField("status", "State", "string", TrackerFieldFamily::Status, false);
    const std::string statesUrl =
        planeApi + "/api/v1/workspaces/" + cfg.PlaneWorkspaceSlug + "/projects/" + planeProjectId + "/states/";
    std::string stateWarn;
    std::vector<nlohmann::json> stateRows;
    AppendPagedResults(statesUrl, headers, stateRows, &stateWarn, "States", &failure, cancelled);
    for (const auto& s : stateRows) {
        if (!s.is_object()) {
            continue;
        }
        const std::string id = smatchet::plane::AppendPlaneRowOption(s, "id", "name", statusField);
        if (id.empty()) {
            continue;
        }
        outStates.emplace_back(id, JsonFieldToString(s, "name"));
    }
    if (outStates.empty() && !stateWarn.empty()) {
        warns.push_back(std::string("states: ") + stateWarn);
    } else if (outStates.empty()) {
        warns.push_back("No Plane states returned (empty list or unparsed response).");
    }
    return statusField;
}

// Phase: fetch the `cycles` list, build the sprint field's options + the parallel (id, name) cache
// pairs (widened to CachedCycle by the orchestrator — see FetchPlaneStatesField for the rationale).
TrackerField FetchPlaneCyclesField(const std::string& planeApi, const TrackerConfig& cfg,
                                   const std::string& planeProjectId, const cpr::Header& headers,
                                   std::vector<std::pair<std::string, std::string>>& outCycles,
                                   std::vector<std::string>& warns, TrackerError& failure) {
    TrackerField sprintField = MakeCoreField("sprint", "Cycle", "string", TrackerFieldFamily::Sprint, false);
    const std::string cyclesUrl =
        planeApi + "/api/v1/workspaces/" + cfg.PlaneWorkspaceSlug + "/projects/" + planeProjectId + "/cycles/";
    std::string cycleWarn;
    std::vector<nlohmann::json> cycleRows;
    AppendPagedResults(cyclesUrl, headers, cycleRows, &cycleWarn, "Cycles", &failure);
    for (const auto& c : cycleRows) {
        if (!c.is_object()) {
            continue;
        }
        const std::string id = smatchet::plane::AppendPlaneRowOption(c, "id", "name", sprintField);
        if (id.empty()) {
            continue;
        }
        outCycles.emplace_back(id, JsonFieldToString(c, "name"));
    }
    if (outCycles.empty() && !cycleWarn.empty()) {
        warns.push_back(std::string("cycles: ") + cycleWarn);
    }
    return sprintField;
}

std::string MembersUrl(const std::string& planeApi, const TrackerConfig& cfg, const std::string& planeProjectId) {
    return planeApi + "/api/v1/workspaces/" + cfg.PlaneWorkspaceSlug + "/projects/" + planeProjectId + "/members/";
}

// The people `query` finds in the whole member list, or the reason it could not be read whole: a person missing from a
// list cut short would look like somebody who has left. Only matches are kept from page to page.
Result<std::vector<TrackerUser>, TrackerError> FindInMemberList(const std::string& membersUrl,
                                                                const cpr::Header& headers, const std::string& query,
                                                                const std::function<bool()>& cancelled) {
    using UsersResult = Result<std::vector<TrackerUser>, TrackerError>;
    // The server decides how long a page is and whether there is another, so both are bounded.
    constexpr int kMaxPages = 200;
    constexpr std::size_t kMaxMembers = 10000;
    std::vector<TrackerUser> found;
    std::unordered_set<std::string> seenCursors;
    std::string cursor;
    std::size_t members = 0;
    for (int page = 0; page < kMaxPages && members < kMaxMembers; ++page) {
        cpr::Parameters params;
        params.Add({"per_page", "100"});
        if (!cursor.empty()) {
            params.Add({"cursor", cursor});
        }
        const Result<nlohmann::json, TrackerError> answer = TrackerGetJson(
            "PlaneClient", membersUrl, headers, "Reading the Plane project's members", params, cancelled);
        if (cancelled && cancelled()) { // the answer's own error does not tell
            return UsersResult::Err(TrackerErrorCancelled());
        }
        if (!answer) {
            return UsersResult::Err(answer.error());
        }
        const nlohmann::json& body = answer.value();
        const bool wrapped = body.is_object() && body.contains("results");
        const nlohmann::json& list = wrapped ? body["results"] : body;
        if (!list.is_array()) {
            return UsersResult::Err(TrackerErrorParse("Plane's answer holds no list of members."));
        }
        std::vector<TrackerUser> matches = smatchet::plane::FindPlaneMembers(list, query);
        std::move(matches.begin(), matches.end(), std::back_inserter(found));
        members += list.size();
        const auto more = wrapped ? body.find("next_page_results") : body.end();
        if (more == body.end() || !more->is_boolean() || !more->get<bool>()) {
            return UsersResult::Ok(std::move(found));
        }
        cursor = smatchet::plane::NextPaginationCursor(body);
        if (list.empty() || cursor.empty() || !seenCursors.insert(cursor).second) {
            return UsersResult::Err(TrackerErrorParse("Plane says there are more members but not where they start."));
        }
    }
    return UsersResult::Err(TrackerErrorInvalidRequest("The Plane project has too many members to search."));
}

// Phase: fetch the `members` list into TrackerUsers.
void FetchPlaneMembers(const std::string& planeApi, const TrackerConfig& cfg, const std::string& planeProjectId,
                       const cpr::Header& headers, std::vector<TrackerUser>& outUsers, std::vector<std::string>& warns,
                       TrackerError& failure, const std::function<bool()>& cancelled = nullptr) {
    const std::string membersUrl = MembersUrl(planeApi, cfg, planeProjectId);
    std::vector<nlohmann::json> memberRows;
    std::string memberWarn;
    AppendPagedResults(membersUrl, headers, memberRows, &memberWarn, "Members", &failure, cancelled);
    for (const nlohmann::json& row : memberRows) {
        TrackerUser user;
        if (smatchet::plane::PlaneMemberFromRow(row, user)) {
            outUsers.push_back(std::move(user));
        }
    }
    if (outUsers.empty() && !memberWarn.empty()) {
        warns.push_back(std::string("members: ") + memberWarn);
    }
    LOG_INFO("PlaneClient: Fetched %zu project members.", outUsers.size());
}

// Phase: fetch the `labels` list, build the labels field's options + the parallel (id, name) cache
// pairs (widened to CachedLabel by the orchestrator — see FetchPlaneStatesField for the rationale).
TrackerField FetchPlaneLabelsField(const std::string& planeApi, const TrackerConfig& cfg,
                                   const std::string& planeProjectId, const cpr::Header& headers,
                                   std::vector<std::pair<std::string, std::string>>& outLabels,
                                   std::vector<std::string>& warns, TrackerError& failure,
                                   const std::function<bool()>& cancelled = nullptr) {
    const std::string labelsUrl =
        planeApi + "/api/v1/workspaces/" + cfg.PlaneWorkspaceSlug + "/projects/" + planeProjectId + "/labels/";
    std::string labelsWarn;
    std::vector<nlohmann::json> labelRows;
    AppendPagedResults(labelsUrl, headers, labelRows, &labelsWarn, "Labels", &failure, cancelled);

    TrackerField labelsField = MakeCoreField("labels", "Labels", "array", TrackerFieldFamily::Labels, false);
    for (const auto& l : labelRows) {
        if (!l.is_object())
            continue;
        const std::string id = smatchet::plane::AppendPlaneRowOption(l, "id", "name", labelsField);
        if (id.empty())
            continue;
        outLabels.emplace_back(id, JsonFieldToString(l, "name"));
    }
    if (outLabels.empty() && !labelsWarn.empty()) {
        warns.push_back(std::string("labels: ") + labelsWarn);
    }
    LOG_INFO("PlaneClient: Fetched %zu project labels.", outLabels.size());
    return labelsField;
}

// Phase: walk active work-item-types, fetch each type's properties, and map every property into a
// deduped custom-field map. Mirrors the original inline type/property loop byte-for-byte; property
// mapping routes through the pure MapPlanePropertyToField helper.
void FetchPlaneCustomFields(const std::string& planeApi, const TrackerConfig& cfg, const std::string& planeProjectId,
                            const cpr::Header& headers, std::unordered_map<std::string, TrackerField>& outCustoms,
                            std::vector<std::string>& warns, TrackerError& failure) {
    const std::string typesUrl =
        planeApi + "/api/v1/workspaces/" + cfg.PlaneWorkspaceSlug + "/projects/" + planeProjectId + "/work-item-types/";
    std::vector<nlohmann::json> typeRows;
    std::string typeWarn;
    AppendPagedResults(typesUrl, headers, typeRows, &typeWarn, "Custom fields", &failure);

    const bool customFieldPlanGated = typeRows.empty() && !typeWarn.empty() && IsPlanePlanGatedCatalogWarn(typeWarn);
    if (typeRows.empty() && !typeWarn.empty() && !customFieldPlanGated) {
        warns.push_back(typeWarn);
        LOG_WARN("PlaneClient::FetchFieldCatalog: No work-item-types for project %s. %s", planeProjectId.c_str(),
                 typeWarn.c_str());
    } else if (customFieldPlanGated) {
        LOG_TRACE("PlaneClient::FetchFieldCatalog: custom fields plan-gated (HTTP 402); built-in catalog kept");
    }
    for (const auto& tentry : typeRows) {
        if (!tentry.is_object()) {
            continue;
        }
        if (!tentry.value("deleted_at", nlohmann::json()).is_null()) {
            continue;
        }
        if (tentry.contains("is_active") && tentry["is_active"].is_boolean() && !tentry["is_active"].get<bool>()) {
            continue;
        }
        const std::string typeId = JsonFieldToString(tentry, "id");
        if (typeId.empty()) {
            continue;
        }

        const std::string propsUrl = planeApi + "/api/v1/workspaces/" + cfg.PlaneWorkspaceSlug + "/projects/" +
                                     planeProjectId + "/work-item-types/" + typeId + "/work-item-properties/";
        auto pResp = TrackerGetLogged("PlaneClient", propsUrl, headers);
        if (pResp.status_code != 200) {
            TrackerError error = ClassifyRejectedTrackerResponse(
                pResp, DescribeRejectedResponse("Loading Plane's custom fields", pResp));
            if (FailsCatalog(error, false)) {
                failure = std::move(error);
                return;
            }
            if (IsPlanePlanGatedCatalogStatus(static_cast<int>(pResp.status_code))) {
                continue;
            }
            warns.push_back(
                FormatPlaneCatalogResourceWarn("Custom field properties", static_cast<int>(pResp.status_code)) +
                " for type " + typeId.substr(0, 8));
            continue;
        }
        std::string parseErr;
        const nlohmann::json pj = smatchet::json_safe::ParseBounded(StripUtf8BomCopy(pResp.text), parseErr);
        if (!parseErr.empty()) {
            failure = TrackerErrorParse("Plane's custom fields are not valid JSON.");
            return;
        }
        nlohmann::json propList = (pj.is_object() && pj.contains("results")) ? pj["results"] : pj;
        if (!propList.is_array()) {
            continue;
        }
        for (const auto& prop : propList) {
            if (!prop.is_object()) {
                continue;
            }
            TrackerField tf;
            if (!smatchet::plane::MapPlanePropertyToField(prop, tf)) {
                continue;
            }
            if (outCustoms.find(tf.Id) != outCustoms.end()) {
                continue;
            }
            outCustoms.emplace(tf.Id, std::move(tf));
        }
    }
}

// Phase: rewrite every user-type field's options to the full member roster (drop the placeholder
// options the field carried). Mirrors the original inline user-field population.
void PopulateUserFieldOptions(std::vector<TrackerField>& fields, const std::vector<TrackerUser>& users) {
    if (users.empty()) {
        return;
    }
    for (auto& field : fields) {
        if (!field.IsUserType) {
            continue;
        }
        field.AllowedValueOptions.clear();
        field.AllowedValueOptions.reserve(users.size());
        for (const auto& user : users) {
            TrackerFieldOption opt;
            opt.Id = user.AccountId;
            opt.Value = user.DisplayName;
            field.AllowedValueOptions.push_back(std::move(opt));
        }
    }
}

// Widen neutral id-and-name pairs into a typed cache vector. Works for any of
// the simple cache structs that carry an Id and a Name member.
template <typename CachedT>
std::vector<CachedT> PairsToCached(std::vector<std::pair<std::string, std::string>>& pairs) {
    std::vector<CachedT> out;
    out.reserve(pairs.size());
    for (auto& p : pairs) {
        CachedT c;
        c.Id = std::move(p.first);
        c.Name = std::move(p.second);
        out.push_back(std::move(c));
    }
    return out;
}

} // namespace

Result<TrackerFieldCatalogResult, TrackerError> PlaneClient::FetchFieldCatalog(const TrackerConfig& cfg,
                                                                               const std::string& projectKeyArg) {
    TrackerFieldCatalogResult outCatalog;
    std::string outError;
    std::vector<std::string> warns;
    TrackerError failure;

    // Project is an explicit per-call argument (no global cfg.PlaneProjectId).
    // Empty ≡ unscoped: caller didn't pin a project, so refuse rather than silently fetching
    // a stale catalog. See remove-global-project-key.md §2.5 / §7.
    const std::string projectKey = projectKeyArg;

    if (cfg.PlaneUrl.empty() || cfg.PlaneWorkspaceSlug.empty() || projectKey.empty()) {
        return Result<TrackerFieldCatalogResult, TrackerError>::Err(TrackerErrorInvalidRequest(
            "Plane is not configured or no project was supplied. "
            "Set URL / Workspace Slug in Preferences, and pick a project before refreshing the field catalog."));
    }
    if (cfg.PlaneApiKey.empty()) {
        return Result<TrackerFieldCatalogResult, TrackerError>::Err(
            TrackerErrorInvalidRequest("Plane API key is missing. Set it in Preferences → Tracker."));
    }

    TrackerError site = CheckSite(cfg); // another workspace's ids would be remembered as this one's
    if (!site.IsOk()) {
        return Result<TrackerFieldCatalogResult, TrackerError>::Err(std::move(site));
    }

    const std::string planeApi = NormalizePlaneApiBase(cfg.PlaneUrl);
    cpr::Header headers;
    for (const auto& kv : BuildPlaneHeaders(cfg)) {
        headers.insert({kv.first, kv.second});
    }

    std::string resolvedProjectId;
    std::string resolvedProjectIdentifier;
    TrackerError resolveClassified;
    if (!ResolvePlaneProject(planeApi, cfg, projectKey, headers, resolvedProjectId, resolvedProjectIdentifier,
                             &outError, &resolveClassified)) {
        // Classified at the resolve failure site (N12 slice 3) — the catalog chain's
        // ErrorTransient consumers (13b) read IsRetryable() off this kind.
        return Result<TrackerFieldCatalogResult, TrackerError>::Err(
            resolveClassified.IsOk() ? TrackerErrorUnknown(std::move(outError)) : resolveClassified);
    }
    const std::string planeProjectId = resolvedProjectId;

    // Built-in fields are emitted in a fixed order; the network-backed states / cycles / members /
    // labels / custom-property phases each map their rows into the matching field + parallel cache.
    std::vector<TrackerField> fields;
    fields.reserve(32);
    fields.push_back(MakeCoreField("summary", "Name", "string", TrackerFieldFamily::Text, false));
    fields.push_back(MakeCoreField("description", "Description", "string", TrackerFieldFamily::Text, false));
    fields.push_back(MakePriorityField());

    // States / cycles / labels phases return neutral (id, name) pairs; widen into the typed nested
    // caches (the private nested Cached structs) here, where those types are in scope.
    std::vector<std::pair<std::string, std::string>> statePairs;
    fields.push_back(FetchPlaneStatesField(planeApi, cfg, planeProjectId, headers, statePairs, warns, failure));

    fields.push_back(MakeCoreField("assignee", "Assignee", "user", TrackerFieldFamily::UserMulti, false));

    std::vector<std::pair<std::string, std::string>> cyclePairs;
    fields.push_back(FetchPlaneCyclesField(planeApi, cfg, planeProjectId, headers, cyclePairs, warns, failure));

    std::vector<TrackerUser> localUsers;
    FetchPlaneMembers(planeApi, cfg, planeProjectId, headers, localUsers, warns, failure);
    outCatalog.Users = localUsers;

    std::vector<std::pair<std::string, std::string>> labelPairs;
    fields.push_back(FetchPlaneLabelsField(planeApi, cfg, planeProjectId, headers, labelPairs, warns, failure));

    fields.push_back(MakeCoreField("created", "Created", "datetime", TrackerFieldFamily::DateTime, true));
    fields.push_back(MakeCoreField("updated", "Updated", "datetime", TrackerFieldFamily::DateTime, true));
    // issue-comments PR-C — read-only comments column. The Plane issue mapper leaves
    // fieldValues["comments"] empty (its list payload carries no comment data), so a fresh
    // row renders a bare comment icon with NO per-row network during sync (Pillar 2). The
    // count + hover-tooltip blob arrive lazily: the grid cell's one-shot first-hover fetch
    // (KickCommentsTooltipFetch → UpdateCachedCommentsFromThread) fills both into the cached
    // ticket. Read-only so the grid offers no edit.
    fields.push_back(MakeCoreField("comments", "Comments", "number", TrackerFieldFamily::Number, true));

    std::unordered_map<std::string, TrackerField> customs;
    FetchPlaneCustomFields(planeApi, cfg, planeProjectId, headers, customs, warns, failure);
    if (!failure.IsOk()) {
        LOG_WARN("PlaneClient::FetchFieldCatalog: not updated: %s", failure.Detail.c_str());
        return Result<TrackerFieldCatalogResult, TrackerError>::Err(std::move(failure));
    }
    fields.reserve(fields.size() + customs.size());
    std::transform(customs.begin(), customs.end(), std::back_inserter(fields),
                   [](auto& kv) { return std::move(kv.second); });

    // Populate user fields with options for the dropdowns
    PopulateUserFieldOptions(fields, localUsers);

    for (size_t i = 0; i < warns.size(); ++i) {
        if (i != 0) {
            outCatalog.Warning += "; ";
        }
        outCatalog.Warning += warns[i];
    }

    outCatalog.Fields = std::move(fields);

    std::vector<CachedState> localStates = PairsToCached<CachedState>(statePairs);
    std::vector<CachedCycle> localCycles = PairsToCached<CachedCycle>(cyclePairs);
    std::vector<CachedLabel> localLabels = PairsToCached<CachedLabel>(labelPairs);

    // Securely publish the fully loaded local cache results under a quick brief lock.
    {
        std::lock_guard<std::recursive_mutex> lock(planeCacheMutex_);
        listsProject_ = ProjectRef{resolvedProjectId, resolvedProjectIdentifier};
        listsAskedFor_ = projectKey;
        projectRefs_[projectKey] = listsProject_;
        cachedStates_ = std::move(localStates);
        cachedCycles_ = std::move(localCycles);
        cachedUsers_ = std::move(localUsers);
        cachedLabels_ = std::move(localLabels);
    }

    return Result<TrackerFieldCatalogResult, TrackerError>::Ok(std::move(outCatalog));
}

Result<std::vector<smatchet::plane::UserDisplayLookup>, TrackerError>
PlaneClient::FetchProjectOptions(const TrackerConfig& cfg, const std::string& projectId,
                                 const std::string& payloadKey) {
    using OptionsResult = Result<std::vector<smatchet::plane::UserDisplayLookup>, TrackerError>;
    const std::string planeApi = NormalizePlaneApiBase(cfg.PlaneUrl);
    cpr::Header headers;
    for (const auto& kv : BuildPlaneHeaders(cfg)) {
        headers.insert({kv.first, kv.second});
    }
    std::vector<smatchet::plane::UserDisplayLookup> options;
    std::vector<std::string> warns;
    TrackerError failure;
    if (payloadKey == "assignees") {
        std::vector<TrackerUser> users;
        FetchPlaneMembers(planeApi, cfg, projectId, headers, users, warns, failure, CancelCheck());
        std::transform(users.begin(), users.end(), std::back_inserter(options), [](TrackerUser& user) {
            return smatchet::plane::UserDisplayLookup{std::move(user.AccountId), std::move(user.DisplayName)};
        });
    } else {
        std::vector<std::pair<std::string, std::string>> pairs;
        if (payloadKey == "state") {
            FetchPlaneStatesField(planeApi, cfg, projectId, headers, pairs, warns, failure, CancelCheck());
        } else {
            FetchPlaneLabelsField(planeApi, cfg, projectId, headers, pairs, warns, failure, CancelCheck());
        }
        std::transform(pairs.begin(), pairs.end(), std::back_inserter(options),
                       [](std::pair<std::string, std::string>& pair) {
                           return smatchet::plane::UserDisplayLookup{std::move(pair.first), std::move(pair.second)};
                       });
    }
    if (failure.IsOk() && options.empty()) {
        // Without the list a name cannot be told from a mistake.
        failure = TrackerErrorInvalidRequest("This Plane project lists no " + payloadKey +
                                             (warns.empty() ? std::string(".") : " (" + warns.front() + ")."));
    }
    return failure.IsOk() ? OptionsResult::Ok(std::move(options)) : OptionsResult::Err(std::move(failure));
}

Result<std::vector<TrackerUser>, TrackerError> PlaneClient::SearchUsersByQuery(const TrackerConfig& cfg,
                                                                               const std::string& query) {
    using UsersResult = Result<std::vector<TrackerUser>, TrackerError>;
    if (cfg.PlaneApiKey.empty()) {
        return UsersResult::Err(TrackerErrorAuth("Plane API key is missing. Set it in Preferences → Tracker."));
    }
    if (cfg.PlaneUrl.empty() || cfg.PlaneWorkspaceSlug.empty()) {
        return UsersResult::Err(TrackerErrorInvalidRequest(
            "Set the Plane URL and workspace in Preferences > Tracker to search for people."));
    }
    if (TrimCopy(query).empty()) {
        return UsersResult::Ok(std::vector<TrackerUser>());
    }
    TrackerError site = CheckSite(cfg); // the loaded project is of this client's workspace
    if (!site.IsOk()) {
        return UsersResult::Err(std::move(site));
    }
    const std::string planeApi = NormalizePlaneApiBase(cfg.PlaneUrl);
    cpr::Header headers;
    for (const auto& kv : BuildPlaneHeaders(cfg)) {
        headers.insert({kv.first, kv.second});
    }
    std::string projectId;
    {
        std::lock_guard<std::recursive_mutex> lock(planeCacheMutex_);
        projectId = planeProjectId_.empty() ? listsProject_.Id : planeProjectId_;
    }
    const std::function<bool()> cancelled = CancelCheck();
    if (projectId.empty()) { // nothing loaded yet: the view's query names the project
        const std::string projectKey = ExtractProjectFromQuery(cfg.JqlQuery);
        if (projectKey.empty()) {
            return UsersResult::Err(
                TrackerErrorInvalidRequest("Pick a Plane project for this view to search for people."));
        }
        const Result<ProjectRef, TrackerError> project = ResolveProject(cfg, projectKey);
        if (!project) {
            return UsersResult::Err(cancelled && cancelled() ? TrackerErrorCancelled() : project.error());
        }
        projectId = project.value().Id;
    }
    // Plane's API has no search for people, so the project's list is read and filtered here. It is read anew: the one
    // kept with the field list can be hours old.
    UsersResult found = FindInMemberList(MembersUrl(planeApi, cfg, projectId), headers, query, cancelled);
    if (!found && found.error().Kind != TrackerErrorKind::Cancelled) {
        LOG_ERROR("PlaneClient: %s", found.error().Detail.c_str());
    }
    return found;
}

Result<std::unordered_map<std::string, bool>, TrackerError>
PlaneClient::FetchIssueEditMeta(const TrackerConfig& /*cfg*/, const std::string& /*issueKeyOrId*/) {
    // Plane v1 has no per-issue capability endpoint: report the built-in fields BuildFieldPayload can send. The
    // server still has the last word on each update. Custom fields stay out, so they read as not editable.
    std::unordered_map<std::string, bool> outFieldIdCanEdit;
    for (const char* fieldId : {"summary", "description", "priority", "status", "assignee", "labels", "sprint"}) {
        outFieldIdCanEdit[fieldId] = true;
    }
    return Result<std::unordered_map<std::string, bool>, TrackerError>::Ok(std::move(outFieldIdCanEdit));
}

std::string PlaneClient::BuildBrowseUrl(const TrackerConfig& cfg, const std::string& issueKey) const {
    // User wants: https://app.plane.so/<workspace-slug>/browse/<issue-key>/
    // NormalizePlaneWebBase trims trailing '/' from webBase; guard against a slug that starts with
    // '/' to prevent a double-slash like https://app.plane.so//workspace/browse/PROJ-1/.
    const std::string webBase = NormalizePlaneWebBase(cfg.PlaneUrl);
    const std::string& slug = cfg.PlaneWorkspaceSlug;
    const std::string sep = (!slug.empty() && slug[0] == '/') ? "" : "/";
    return webBase + sep + slug + "/browse/" + issueKey + "/";
}

std::string PlaneClient::BuildIssueKeyQuery(const std::string& issueKey) const {
    return smatchet::plane::BuildPlaneIssueKeyQuery(issueKey);
}
