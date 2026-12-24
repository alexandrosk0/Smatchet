// Binding-author rules for this file: docs/guides/lua.md section 5 (Binding authors).
#include "AppControllerImpl.h" // AppController::Impl — cold sol2/automation member storage (pImpl #19b)
#include "ILuaBindingHost.h"
#include "GridLiveContext.h"
#include "LuaAutomationHost.h"
#include "LocalCacheManager.h" // direct: AppController.h now fwd-decls LocalCacheManager (fan-in Phase 1); this TU calls app_.Cache-> methods.

#include "Commands/Command.h"
#include "Commands/CommandRegistry.h"
#include "Commands/MainThreadDispatch.h"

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
#include "Lua/LuaIssueCreateSpec.h"

#include "imgui.h"
#include "Logger.h"
#include "SmatchetFieldIconRender.h"
#include "StringUtil.h"
#include "TicketGridModel.h"
#include "TrackerFieldValueUtils.h"
#include "UiPerfMonitor.h"

#include "AppController_LuaBindings_detail.h"

// Sol-free interface methods kept on AppController (see AppController.h); Impl forwards to app_.
std::vector<CachedTicket> AppController::LuaGetActiveTicketsBind() {
    const PendingActionTarget target = LuaRunTarget(*this);
    const auto snap = TicketsSnapshotForTarget_(target);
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
    return app_.SubmitFieldEditOrQueue(target, issueId, field, values);
}

std::tuple<sol::object, std::string> AppController::Impl::LuaGetTicketBind(sol::state_view sv,
                                                                           const std::string& issueId) {
    // Marshal against the *calling* state `sv`, not the member `lua`: the caller may be an
    // off-UI-thread fresh state (MCP / automation worker). Touching `lua` here would re-introduce
    // cross-thread lua_State access + a cross-state sol::object return. See
    // docs/plans/shipped/mcp-lua-fresh-state-race.md.
    const PendingActionTarget target = LuaRunTarget(app_);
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
    auto cacheSnap = std::atomic_load(&app_.Cache);
    if (cacheSnap && cacheSnap->TryGetTicket(target.BackendKey, issueId, ticket)) {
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

namespace {
/// What create_issue settles in one step on the UI thread, where the focus and the tracker of a pane change.
struct LuaCreateStart {
    IssueDraft Draft;
    std::string Refusal;
    std::future<IssueCreateResult> Live; ///< not set for an offline create or a refusal
};
} // namespace

std::tuple<sol::object, std::string> AppController::Impl::LuaCreateIssueBind(sol::state_view sv, sol::table spec) {
    // Marshal against the calling state `sv`, not the member `lua` (see LuaGetTicketBind):
    // `spec` is already on `sv`, and the result table must be too.
    sol::object offlineObj = spec["offline"];
    if (!offlineObj.valid() || offlineObj.get_type() == sol::type::lua_nil) {
        offlineObj = spec["queue_offline"];
    }
    const bool offline = LuaTruthy(offlineObj);

    // The draft and the create below work on the focused pane, so the run's own pane must still be that one.
    const PendingActionTarget target = LuaRunTarget(app_);
    const auto paneChanged = [this, &target]() {
        return app_.liveContextForTarget_(target) == nullptr || app_.LatchPendingActionTarget().PaneId != target.PaneId;
    };
    static const char* const kPaneChanged = "the pane this run was started from is no longer the focused one, or it "
                                            "switched tracker; nothing was created";
    if (paneChanged()) { // so far for an early answer; the check that counts is the one below
        return {sol::make_object(sv, sol::nil), std::string(kPaneChanged)};
    }

    const smatchet::lua::IssueCreateSpec fields = smatchet::lua::ReadIssueCreateSpec(spec);
    const TrackerConfig cfg = ConfigManager::Load(); // here, not on the UI thread
    LuaCreateStart start;
    try {
        // Check, draft and start in one step on the UI thread: nothing can move the focus in between.
        start = smatchet::cmd::RunOnUiThread<LuaCreateStart>(app_, [this, &paneChanged, &fields, &cfg, offline]() {
            LuaCreateStart s;
            if (paneChanged()) {
                s.Refusal = kPaneChanged;
                return s;
            }
            // A new issue starts like the grid's new-issue row: Settings, then the last row's values.
            const auto seed = [this, &cfg]() { return app_.BuildDraftFromLastTicket(cfg); };
            if (smatchet::lua::BuildDraftFromIssueCreateSpec(fields, *app_.GetAvailableFields(), seed, s.Draft,
                                                             s.Refusal) &&
                !offline) {
                s.Live = app_.CreateIssueAsync(s.Draft);
            }
            return s;
        });
    } catch (const std::exception& e) { // the app is shutting down
        return {sol::make_object(sv, sol::nil), std::string("create_issue did not start: ") + e.what()};
    }
    if (!start.Refusal.empty()) {
        return {sol::make_object(sv, sol::nil), start.Refusal};
    }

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
        const std::int64_t qid = app_.QueueCreateOffline(start.Draft, target.BackendKey, queueRefusal);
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

    IssueCreateResult r;
    try {
        r = start.Live.get();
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
