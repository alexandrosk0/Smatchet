// Binding-author rules for this file: docs/guides/lua.md section 5 (Binding authors).
#include "AppControllerImpl.h" // AppController::Impl — cold sol2/automation member storage (pImpl #19b)
#include "ILuaBindingHost.h"
#include "GridLiveContext.h"
#include "LuaAutomationHost.h"
#include "LocalCacheManager.h" // direct: AppController.h now fwd-decls LocalCacheManager (fan-in Phase 1); this TU calls app_.Cache-> methods.

#include "Commands/Command.h"
#include "Commands/CommandRegistry.h"

#include "AiAssistantController.h"
#include "AiLuaPromptRateLimit.h"
#include "ConfigManager.h"
#include "FieldEditAuditSource.h"
#include "IssueTableSerializer.h"
#include "LuaAutomationHookPolicyPure.h"
#include "SmatchetLocalization.h"
#include "SmatchetToast.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <memory> // std::atomic_load / atomic_store on the shared_ptr Cache (DR6)
#include <cstdio>
#include <ctime>
#include <cstdint>
#include <cstring>
#include <cmath>
#include <exception>
#include <future>
#include <ghc/filesystem.hpp>
#include <limits>
#include <mutex>
#include <string>
#include <tuple>
#include <unordered_map>
#include <vector>
#include <unordered_set>
#include <iterator>

#include <nlohmann/json.hpp>

#include "Json/BoundedJsonParse.h"
#include "Lua/LuaIssueCreateResult.h"

#include "imgui.h"
#include "Logger.h"
#include "SmatchetFieldIconRender.h"
#include "StringUtil.h"
#include "TicketGridModel.h"
#include "TrackerFieldValueUtils.h"
#include "UiPerfMonitor.h"

#include "AppController_LuaBindings_detail.h"

namespace {

// CPP_CODE_AUDIT.md #20: dense-array join recursion depth cap, mirroring
// lua_json_detail::kJsonToLuaMaxDepth — without it a cyclic dense array
// (`local t={}; t[1]=t`) recurses without bound (stack overflow, SIGSEGV).
constexpr int kLuaObjectToIssueFieldStringMaxDepth = 64;

/** Flatten Lua values the same way as JSON import cells (strings, numbers, bools, simple arrays). */
static std::string LuaObjectToIssueFieldString(const sol::object& v, std::size_t maxDump = 4096, int depth = 0) {
    if (depth > kLuaObjectToIssueFieldStringMaxDepth) {
        return std::string("?");
    }
    if (!v.valid() || v.get_type() == sol::type::lua_nil) {
        return std::string();
    }
    if (v.is<bool>()) {
        return v.as<bool>() ? std::string("true") : std::string("false");
    }
    if (v.is<double>()) {
        const double d = v.as<double>();
        if (d == std::floor(d) && d >= static_cast<double>((std::numeric_limits<std::int64_t>::min)()) &&
            d <= static_cast<double>((std::numeric_limits<std::int64_t>::max)())) {
            return std::to_string(static_cast<std::int64_t>(d));
        }
        return std::to_string(d);
    }
    if (v.is<std::string>()) {
        return v.as<std::string>();
    }
    if (smatchet::lua::IsLuaTable(v)) {
        sol::table tbl = v.as<sol::table>();
        std::size_t maxIdx = 0;
        bool hasNonIntKey = false;
        tbl.for_each([&](sol::object k, sol::object /*val*/) {
            if (hasNonIntKey) {
                return;
            }
            std::size_t idx = 0;
            if (k.is<std::size_t>()) {
                idx = k.as<std::size_t>();
            } else if (k.is<int>()) {
                const int iv = k.as<int>();
                if (iv < 1) {
                    hasNonIntKey = true;
                    return;
                }
                idx = static_cast<std::size_t>(iv);
            } else {
                hasNonIntKey = true;
                return;
            }
            if (idx > maxIdx) {
                maxIdx = idx;
            }
        });
        if (!hasNonIntKey && maxIdx > 0 && maxIdx <= 100000) {
            bool dense = true;
            for (std::size_t i = 1; i <= maxIdx; ++i) {
                const sol::object el = tbl[i];
                if (!el.valid() || el.get_type() == sol::type::lua_nil) {
                    dense = false;
                    break;
                }
            }
            if (dense) {
                std::string joined;
                for (std::size_t i = 1; i <= maxIdx; ++i) {
                    if (!joined.empty()) {
                        joined.push_back(',');
                    }
                    joined += LuaObjectToIssueFieldString(tbl[i], maxDump / (maxIdx + 1), depth + 1);
                }
                return joined;
            }
        }
        try {
            std::string dumped = LuaToJson(v).dump();
            if (dumped.size() > maxDump) {
                return dumped.substr(0, maxDump) + "...";
            }
            return dumped;
        } catch (...) { // catch-all-ok: dump on Lua value for logging
            return std::string("?");
        }
    }
    return std::string();
}

static void LuaApplyIssueCreateKv(IssueDraft& draft, const std::string& rawKey, const std::string& val,
                                  const std::vector<TrackerField>& catalog) {
    const std::string low = AsciiLowerCopy(rawKey);
    if (low == "issuetypeid" || low == "issue_type_id") {
        draft.IssueTypeId = val;
        return;
    }
    if (low == "issuetypename" || low == "issue_type_name") {
        draft.IssueTypeName = val;
        return;
    }
    if (low == "projectkey" || low == "project_key") {
        IssueTableSerializer::ApplyKeyValueToDraft(draft, "project", val);
        return;
    }
    if (low == "parentkey" || low == "parent_key") {
        IssueTableSerializer::ApplyKeyValueToDraft(draft, "parent", val);
        return;
    }
    if (low == "existingissuekey" || low == "existing_issue_key") {
        draft.ExistingIssueKey = val;
        return;
    }
    const std::string resolved = IssueTableSerializer::ResolveColumnKey(rawKey, catalog);
    if (resolved.empty()) {
        return;
    }
    IssueTableSerializer::ApplyKeyValueToDraft(draft, resolved, val);
}

/// `depth`: a table may hold itself under `fields`.
static void LuaMergeIssueCreateSpec(IssueDraft& draft, sol::table spec, const std::vector<TrackerField>& catalog,
                                    int depth = 0) {
    constexpr int kMaxFieldsDepth = 8;
    spec.for_each([&](sol::object kObj, sol::object vObj) {
        if (!kObj.is<std::string>()) {
            return;
        }
        const std::string rawKey = kObj.as<std::string>();
        const std::string low = AsciiLowerCopy(rawKey);
        if (low == "offline" || low == "queue_offline") {
            return;
        }
        if (low == "fields" && smatchet::lua::IsLuaTable(vObj)) {
            if (depth < kMaxFieldsDepth) {
                LuaMergeIssueCreateSpec(draft, vObj.as<sol::table>(), catalog, depth + 1);
            }
            return;
        }
        LuaApplyIssueCreateKv(draft, rawKey, LuaObjectToIssueFieldString(vObj), catalog);
    });
}

} // namespace

// Sol-free interface methods kept on AppController (see AppController.h); Impl forwards to app_.
std::vector<CachedTicket> AppController::LuaGetActiveTicketsBind() {
    const PendingActionTarget target = LatchPendingActionTarget();
    const auto snap = TicketsSnapshotForScript_(target);
    if (!snap) {
        return {};
    }
    std::vector<CachedTicket> tickets(snap->begin(), snap->end());
    for (auto& ticket : tickets) {
        ticket.EditTarget = target;
    }
    return tickets;
}

std::vector<CachedTicket> AppController::Impl::LuaGetActiveTicketsBind() { return app_.LuaGetActiveTicketsBind(); }

bool AppController::Impl::FindFieldById(const PendingActionTarget& target, const std::string& fieldId,
                                        TrackerField& out) const {
    const GridLiveContext* ctx = app_.liveContextForTarget_(target);
    if (!ctx) {
        return false;
    }
    const GridContextFieldCatalog& catalog = ctx->fieldCatalog;
    std::lock_guard<std::mutex> lock(catalog.availableFieldsMutex_);
    const std::vector<TrackerField>& fields = *catalog.AvailableFields;
    const auto it = std::find_if(fields.begin(), fields.end(),
                                 [&fieldId](const TrackerField& field) { return field.Id == fieldId; });
    if (it == fields.end()) {
        return false;
    }
    out = *it;
    return true;
}

PendingActionSubmitResult AppController::Impl::SubmitFieldEditOrQueue(const PendingActionTarget& target,
                                                                      const std::string& issueId,
                                                                      const TrackerField& field,
                                                                      const std::vector<std::string>& values) {
    if (target.PaneId.empty()) {
        PendingActionSubmitResult result;
        result.Error = "Ticket has no retained tracker target";
        return result;
    }
    if (app_.IsOnUiThread() && app_.HasFrameLoop()) {
        return StartLuaFieldEdit(target, issueId, field, values);
    }
    return app_.SubmitFieldEditOrQueue(target, issueId, field, values);
}

PendingActionSubmitResult AppController::Impl::StartLuaFieldEdit(const PendingActionTarget& target,
                                                                 const std::string& issueId, const TrackerField& field,
                                                                 const std::vector<std::string>& values) {
    if (ConfigManager::Load().ReadOnlyMode) { // known up front: the script gets the refusal, not a toast later
        PendingActionSubmitResult refused;
        refused.Error = "Read-only mode is enabled in Preferences.";
        return refused;
    }
    AppController* const app = &app_;
    const auto shared = std::make_shared<const TrackerField>(field);
    smatchet::cmd::SerialWorkLane::Job job;
    job.Run = [app, target, issueId, shared, values]() {
        PendingActionTarget now = target; // the tracker may have dropped since the script ran
        now.Connectivity = app->GetLastTrackerConnectivityState();
        const PendingActionSubmitResult r = app->IsShuttingDown()
                                                ? app->QueueFieldEditWithoutSending(now, issueId, *shared, values)
                                                : app->SubmitFieldEditOrQueue(now, issueId, *shared, values);
        if (r.K != PendingActionSubmitResult::Kind::Failed) {
            return; // the grid shows the new value; a toast per edit would flood a script that writes many tickets
        }
        LOG_WARN("Lua field edit failed: issue=%s field=%s: %s", issueId.c_str(), shared->Id.c_str(), r.Error.c_str());
        const std::string message = SmatchetLocalization::Format("cmdpalette.run_failed", "Could not run: %s",
                                                                 (issueId + ": " + r.Error).c_str());
        app->PostCompletionToMainThread([message]() {
            SmatchetToastManager::Instance().Push(SmatchetLocalization::T("toast.lua_action", "Lua Action"), message,
                                                  ToastType::Error, 6000);
        });
    };
    job.OnUnrun = [app, target, issueId, shared, values]() {
        UnrunFieldEditJob unrun;
        unrun.Target = target;
        unrun.Field = shared;
        unrun.Rows.push_back(UnrunFieldEditRow{issueId, values});
        app->StashUnrunFieldEdits(std::move(unrun));
    };
    PendingActionSubmitResult result;
    try {
        ticketWriteLane_->Submit(app_, std::move(job));
        result.K = PendingActionSubmitResult::Kind::Sent;
        result.Started = true;
    } catch (const std::exception& ex) {
        result.Error = std::string("the edit could not start: ") + ex.what();
    }
    return result;
}

std::tuple<sol::object, std::string> AppController::Impl::LuaGetTicketBind(sol::state_view sv,
                                                                           const std::string& issueId) {
    // Marshal against the *calling* state `sv`, not the member `lua`: the caller may be an
    // off-UI-thread fresh state (MCP / automation worker). Touching `lua` here would re-introduce
    // cross-thread lua_State access + a cross-state sol::object return. See
    // docs/plans/shipped/mcp-lua-fresh-state-race.md.
    const PendingActionTarget target = app_.LatchPendingActionTarget();
    CachedTicket ticket;
    // CacheBackendKeyCopy is mutex-guarded — this bind runs on the Lua automation / MCP
    // worker thread while the UI thread may re-stamp the key on a tracker swap (Slice 1b).
    // DR6: snapshot Cache with atomic_load and hold the shared_ptr for the whole deref, so a
    // concurrent UI-thread StartRecreateLocalCacheDatabase swap can't free the cache under us. A null
    // snapshot degrades to a nil return (missing ticket) rather than a crash (Pillar 3). Mirrors
    // the ADR-0012 Backend atomic_load reader pattern.
    //
    // On the UI thread (a per-frame Lua draw callback) the SQLite read is off limits: the connection is
    // serialized, so one worker transaction would stall the frame. Serve only what the focused view already
    // holds in memory; a ticket no view has loaded reads as missing there. Worker and MCP states keep the
    // cache read.
    if (app_.IsOnUiThread()) {
        const std::shared_ptr<const std::vector<CachedTicket>> active = app_.GetActiveTicketsSnapshot();
        if (active) {
            for (std::size_t i = 0; i < active->size(); ++i) {
                if ((*active)[i].id == issueId) {
                    ticket = (*active)[i];
                    ticket.EditTarget = target;
                    return {sol::make_object(sv, ticket), ""};
                }
            }
        }
        return {sol::make_object(sv, sol::nil), "Ticket not loaded in the focused view"};
    }
    // The pane may still have the key of the previous Linear user, whose saved issues are not for this one (ADR 0028).
    auto cacheSnap = std::atomic_load(&app_.Cache);
    if (cacheSnap && app_.ShowsRowsOf_(target.BackendKey) &&
        cacheSnap->TryGetTicket(target.BackendKey, issueId, ticket)) {
        ticket.EditTarget = target;
        return {sol::make_object(sv, ticket), ""};
    }
    return {sol::make_object(sv, sol::nil), "Ticket not found in local cache"};
}

// `decode_json` parses ATTACKER-CONTROLLED text (a Lua script can hand it any
// string). nlohmann's DOM parser is iterative (it drives `json_sax_dom_parser`
// from `sax_parse`, NOT a per-level recursion), so a deeply-nested payload
// ("[[[[...]]]]") does NOT overflow while parsing — it builds the full DOM, and
// THAT deep tree overflows the C++ stack when it is destroyed (`~json` recurses
// per nesting level) and grows the heap unboundedly while it is built (Pillar 3 —
// Never crash). The 4 MB byte cap in LuaDecodeJsonBind does NOT bound depth —
// ~2 M nested arrays fit easily.
// The depth/node-bounded parse lives in the shared smatchet::json_safe helper
// (Source/Core/include/Json/BoundedJsonParse.h) so this sink, the MCP REST /
// JSON-RPC ingress, and the Lua-MCP-tool params path all route through ONE
// BoundedDecodeSax (DRY / Pillar 5). The caps sit far above any legitimate JSON
// the bindings exchange. On overflow we return a parse error string up to Lua —
// graceful degradation, NOT a C++ throw across the sol2 boundary.
std::tuple<sol::object, std::string> AppController::Impl::LuaDecodeJsonBind(sol::state_view sv, const std::string& s) {
    // Marshal against the calling state `sv` (see LuaGetTicketBind).
    // Depth/node-bounded parse via the shared json_safe helper (NOT a bare
    // json::parse, which would build the full DOM and then stack-overflow when that
    // deep tree is torn down — see the recursive `~json` note above). On a cap hit
    // ParseBounded returns null + a non-empty errOut: report it to Lua as a parse
    // error string rather than crashing or throwing across the sol2 boundary
    // (Pillar 3). Keep the 4 MiB byte cap on top of the depth/node caps.
    constexpr std::size_t kMaxDecodeBytes = 4u * 1024u * 1024u;
    std::string err;
    const nlohmann::json j = smatchet::json_safe::ParseBounded(s, err, kMaxDecodeBytes);
    if (!err.empty()) {
        if (err == smatchet::json_safe::OverflowError()) {
            // decode_json is reachable concurrently (Lua automation + MCP worker
            // threads), so the once-only warn latch must be atomic — a plain `static
            // bool` is a data race under concurrent overflow (issue #1287). exchange()
            // makes exactly one thread observe the false→true edge.
            static std::atomic<bool> warned{false};
            if (!warned.exchange(true)) {
                LOG_WARN("decode_json: input exceeded depth (%d) or node (%zu) cap; rejecting. "
                         "Possible hostile or malformed payload.",
                         smatchet::json_safe::kDefaultMaxDepth, smatchet::json_safe::kDefaultMaxNodes);
            }
        }
        return {sol::make_object(sv, sol::nil), err};
    }
    return {JsonToLua(sv, j), std::string()};
}

std::tuple<sol::object, std::string> AppController::Impl::LuaCreateIssueBind(sol::state_view sv, sol::table spec) {
    // Marshal against the calling state `sv`, not the member `lua` (see LuaGetTicketBind):
    // `spec` is already on `sv`, and the result table must be too.
    const TrackerConfig cfg = ConfigManager::Load();
    // Same base as the grid new-issue row: config fallbacks plus last-row project / issue type when present.
    IssueDraft draft = app_.BuildDraftFromLastTicket(cfg);

    sol::object offlineObj = spec["offline"];
    if (!offlineObj.valid() || offlineObj.get_type() == sol::type::lua_nil) {
        offlineObj = spec["queue_offline"];
    }
    const bool offline = LuaTruthy(offlineObj);

    LuaMergeIssueCreateSpec(draft, std::move(spec), *app_.GetAvailableFields());

    sol::table result = sv.create_table();

    if (offline) {
        // DR6: snapshot Cache with atomic_load — this bind runs on the Lua automation / MCP
        // worker thread and StartRecreateLocalCacheDatabase may swap the cache concurrently on the UI
        // thread. Mirrors the ADR-0012 Backend atomic_load reader pattern. QueueCreateOffline
        // itself takes its own snapshot via deps_.CacheShared() for the enqueue path.
        // A recreate in its early window still has the old cache: the service refuses (nothing written) with the
        // shared "being recreated, retry in a moment" message, checked before the cache is looked at.
        std::string queueRefusal;
        auto cacheSnap = std::atomic_load(&app_.Cache);
        if (!cacheSnap && app_.LocalCacheEnqueueBlock() == smatchet::persistence::CacheEnqueueBlock::None) {
            return {sol::make_object(sv, sol::nil),
                    std::string("Local cache not initialized (cannot queue offline create)")};
        }
        const std::int64_t qid = app_.QueueCreateOffline(draft, queueRefusal);
        if (qid <= 0) {
            result["ok"] = false;
            result["error"] =
                queueRefusal.empty() ? std::string("Failed to queue offline create (see logs)") : queueRefusal;
            return {result, std::string()};
        }
        result["ok"] = true;
        result["offline_queued_id"] = static_cast<double>(qid);
        result["issue_key"] = std::string("offline:") + std::to_string(qid);
        result["error"] = std::string();
        return {result, std::string()};
    }

    std::future<IssueCreateResult> fut = app_.CreateIssueAsync(draft);
    IssueCreateResult r;
    try {
        r = fut.get();
    } catch (const std::exception& e) {
        return {sol::make_object(sv, sol::nil),
                std::string("create_issue failed while waiting for result: ") + e.what()};
    } catch (...) { // catch-all-ok: future::get may throw any type; surface as a clean error string
        return {sol::make_object(sv, sol::nil),
                std::string("create_issue failed while waiting for result: unknown exception")};
    }

    smatchet::lua::FillIssueCreateResultTable(sv, r, result);
    return {result, std::string()};
}
