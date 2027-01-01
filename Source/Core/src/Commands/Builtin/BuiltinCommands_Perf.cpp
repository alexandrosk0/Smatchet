// perf.* — UI performance monitor snapshot, reset, dump, and panel toggle.
// debug.grid.edit-burst — headless cell-edit burst harness (docs/plans/shipped/grid-cell-edit-perf.md).

#include "BuiltinCommands_Internal.h"

#include "Commands/Command.h"
#include "Commands/CommandRegistry.h"
#include "Commands/MainThreadDispatch.h"
#include "Commands/PathConfinement.h"

#include "AppController.h"
#include <nlohmann/json.hpp> // fan-in Phase 2: AppController.h closed the transitive json door (json_fwd); this TU uses nlohmann::json directly.
#include "ConfigManager.h"
#include "MemoryTelemetry.h"
#include "SmatchetGridUiSupport.h"
#include "SmatchetImageTextureCache.h"
#include "SmatchetUiSession.h"
#include "TrackerFieldSchema.h"
#include "UiPerfMonitor.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <iterator>
#include <memory>
#include <numeric>
#include <string>
#include <utility>
#include <vector>

#include <ghc/filesystem.hpp>
namespace fs = ghc::filesystem;

namespace smatchet {
namespace cmd {

using builtin_detail::MakeCommand;
using builtin_detail::PInt;
using builtin_detail::PString;

namespace {

void RegisterPerfSnapshotCommand(CommandRegistry& reg) {
    Command c = MakeCommand("perf.snapshot", "Per-scope UI perf rows from the last drawn frame.",
                            [](const nlohmann::json&, const CommandContext&) {
                                std::vector<UiPerfRow> rows =
                                    UiPerfMonitor::Instance().GetLastFrameRows(/*includeP99=*/true);
                                nlohmann::json arr = nlohmann::json::array();
                                for (const UiPerfRow& r : rows) {
                                    nlohmann::json one;
                                    one["name"] = r.name;
                                    one["lastTotalMs"] = r.lastTotalMs;
                                    one["avgPerCallMs"] = r.avgPerCallMs;
                                    one["maxMs"] = r.maxMs;
                                    one["calls"] = r.calls;
                                    one["lifetimeHits"] = r.lifetimeHits;
                                    one["emaAvgMs"] = r.emaAvgMs;
                                    one["p99Ms"] = r.p99Ms;
                                    arr.push_back(std::move(one));
                                }
                                nlohmann::json out;
                                out["rows"] = std::move(arr);
                                return CommandResult::Success(std::move(out));
                            });
    c.Description = "Returns array of UI perf rows ({name, lastTotalMs, avgPerCallMs, maxMs, calls, lifetimeHits, "
                    "emaAvgMs, p99Ms}).";
    c.DeveloperOnly = true;
    reg.Register(std::move(c));
}

void RegisterPerfMemoryCommand(CommandRegistry& reg, AppController& app) {
    // perf.memory — pull-based memory-pressure snapshot (S3 of
    // docs/plans/shipped/memory-budget-and-lifetime-hardening.md). Each gauge reads its
    // source under that source's existing lock at snapshot time; no push wiring in hot paths.
    Command c = MakeCommand(
        "perf.memory", "Pull-based memory snapshot: RSS, dispatcher queue, icon-cache occupancy, tickets.",
        [&app](const nlohmann::json&, const CommandContext&) {
            smatchet::memtel::MemorySnapshot s;
            s.RssBytes = smatchet::memtel::ProcessRssBytes();
            s.DispatcherQueueLen = app.mainThreadDispatcher.QueueLen();
            s.DispatcherLastDrainTasks = app.mainThreadDispatcher.LastDrainTaskCount();
            s.DispatcherLastDrainDeferred = app.mainThreadDispatcher.LastDrainDeferredCount();
            s.IconCacheEntries = SmatchetImageTextureCache::IconCacheEntryCount();
            s.IconCacheApproxBytes = SmatchetImageTextureCache::IconCacheApproxBytes();
            if (auto tickets = app.GetActiveTicketsSnapshot()) {
                s.ActiveTicketCount = tickets->size();
            }
            s.PendingThumbnailUploads = smatchet::memtel::PendingThumbnailUploads().load(std::memory_order_relaxed);
            s.PlanCacheApproxBytes = smatchet::memtel::PlanCacheApproxBytes().load(std::memory_order_relaxed);
            nlohmann::json out;
            out["rssBytes"] = s.RssBytes;
            out["dispatcherQueueLen"] = s.DispatcherQueueLen;
            out["dispatcherLastDrainTasks"] = s.DispatcherLastDrainTasks;
            out["dispatcherLastDrainDeferred"] = s.DispatcherLastDrainDeferred;
            out["iconCacheEntries"] = s.IconCacheEntries;
            out["iconCacheApproxBytes"] = s.IconCacheApproxBytes;
            out["activeTicketCount"] = s.ActiveTicketCount;
            out["pendingThumbnailUploads"] = s.PendingThumbnailUploads;
            out["planCacheApproxBytes"] = s.PlanCacheApproxBytes;
            return CommandResult::Success(std::move(out));
        });
    c.Description = "Returns {rssBytes, dispatcherQueueLen, dispatcherLastDrainTasks, dispatcherLastDrainDeferred, "
                    "iconCacheEntries, iconCacheApproxBytes, activeTicketCount, pendingThumbnailUploads, "
                    "planCacheApproxBytes}. Gauges, not invariants.";
    c.DeveloperOnly = true;
    reg.Register(std::move(c));
}

void RegisterPerfFrameCountCommand(CommandRegistry& reg) {
    Command c = MakeCommand("perf.frame_count", "Total count of profiled scope entries in the last frame.",
                            [](const nlohmann::json&, const CommandContext&) {
                                std::vector<UiPerfRow> rows = UiPerfMonitor::Instance().GetLastFrameRows();
                                nlohmann::json out;
                                out["scopeCount"] = rows.size();
                                const std::uint64_t totalCalls = std::accumulate(
                                    rows.begin(), rows.end(), static_cast<std::uint64_t>(0),
                                    [](std::uint64_t acc, const UiPerfRow& r) { return acc + r.calls; });
                                out["totalCalls"] = totalCalls;
                                return CommandResult::Success(std::move(out));
                            });
    c.DeveloperOnly = true;
    c.ResultIsAnswer = true;
    reg.Register(std::move(c));
}

void RegisterPerfDumpCommand(CommandRegistry& reg) {
    Command c = MakeCommand(
        "perf.dump", "Write perf snapshot to a JSON file and return {file, count}.",
        [](const nlohmann::json& args, const CommandContext&) {
            const std::string& userDataDir = ConfigManager::GetUserDataDirectory();
            std::string outPath = args.value("outPath", std::string());
            if (outPath.empty()) {
                std::time_t t = std::time(nullptr);
                char ts[64] = {};
                if (const std::tm* lt = std::localtime(&t))
                    std::strftime(ts, sizeof(ts), "%Y%m%d-%H%M%S", lt);
                outPath = (fs::path(userDataDir) / "perf" / (std::string("perf-snapshot-") + ts + ".json")).string();
            } else {
                // SECURITY: a caller-supplied outPath is untrusted (CLI/Lua/MCP). Confine it
                // under a dedicated <userData>/perf/ subdir — not the user-data root, which
                // holds smatchet_config.json and other state — so perf.dump cannot write or
                // clobber an arbitrary file.
                std::string resolved, confineErr;
                if (!smatchet::cmd::ConfinePathUnderSubdir(userDataDir, "perf", outPath, resolved, confineErr)) {
                    return CommandResult::Failure(ErrorCode::ValidationError,
                                                  "perf.dump outPath rejected: " + confineErr);
                }
                outPath = resolved;
            }
            std::vector<UiPerfRow> rows = UiPerfMonitor::Instance().GetLastFrameRows(/*includeP99=*/true);
            nlohmann::json doc = nlohmann::json::array();
            std::transform(rows.begin(), rows.end(), std::back_inserter(doc), [](const UiPerfRow& r) {
                return nlohmann::json{{"name", r.name},
                                      {"lastTotalMs", r.lastTotalMs},
                                      {"avgPerCallMs", r.avgPerCallMs},
                                      {"maxMs", r.maxMs},
                                      {"calls", r.calls},
                                      {"emaAvgMs", r.emaAvgMs},
                                      {"p99Ms", r.p99Ms}};
            });
            // Serialise before opening the file so a throw (bad_alloc, JSON error)
            // cannot leak an open FILE* handle.
            const std::string s = doc.dump(2);
            std::error_code ec;
            fs::path outFs(outPath);
            fs::create_directories(outFs.parent_path(), ec);
            std::FILE* f = std::fopen(outPath.c_str(), "wb");
            if (!f) {
                return CommandResult::Failure(ErrorCode::HandlerError,
                                              "Could not write perf dump to '" + outPath + "'.");
            }
            std::fwrite(s.data(), 1, s.size(), f);
            std::fclose(f);
            nlohmann::json out;
            out["file"] = outPath;
            out["count"] = static_cast<int>(rows.size());
            return CommandResult::Success(std::move(out));
        });
    c.Params = {
        PString("outPath", "Output file path, confined under <userData>/perf/ (default: perf-snapshot-<ts>.json).")};
    c.DeveloperOnly = true;
    reg.Register(std::move(c));
}

void RegisterPerfResetCommand(CommandRegistry& reg) {
    Command c = MakeCommand("perf.reset", "Clear all accumulated UI perf measurements (use before a benchmark run).",
                            [](const nlohmann::json&, const CommandContext&) {
                                UiPerfMonitor::Instance().Reset();
                                return CommandResult::Success({{"reset", true}});
                            });
    c.DeveloperOnly = true;
    reg.Register(std::move(c));
}

void RegisterPerfTogglePanelCommand(CommandRegistry& reg, AppController& app) {
    Command c =
        MakeCommand("perf.toggle_panel", "Show or hide the Performance Monitor panel (persists to config).",
                    [&app](const nlohmann::json& args, const CommandContext& ctx) -> CommandResult {
                        const bool hasOpen = args.contains("open");
                        const bool wantOpen = args.value("open", false);
                        // On the UI thread the frame that follows saves the changed flag through the
                        // settings worker, as for every other window (#3096). Not before the first frame: it
                        // reads the flag from the file, so the file must hold the change.
                        const bool frameSavesIt = builtin_detail::LeavesUiThread(ctx) && g_ui.cfgInitialized;
                        if (ctx.DryRun) {
                            const bool current =
                                frameSavesIt ? g_ui.showPerformance : ConfigManager::Load().ShowPerformanceWindow;
                            const bool newOpen = hasOpen ? wantOpen : !current;
                            return CommandResult::Success({{"wouldDo", {{"showPerformance", newOpen}}}});
                        }
                        // Flip the live flag on the UI thread, which owns it. Anywhere else the file is then
                        // written here, on the handler's own thread.
                        try {
                            const bool newOpen = RunOnUiThread<bool>(app, [hasOpen, wantOpen]() -> bool {
                                const bool v = hasOpen ? wantOpen : !g_ui.showPerformance;
                                g_ui.showPerformance = v;
                                return v;
                            });
                            if (!frameSavesIt && !ConfigManager::UpdateConfigJson([newOpen](nlohmann::json& cfgJson) {
                                    cfgJson["show_performance_window"] = newOpen;
                                })) {
                                return CommandResult::Failure(ErrorCode::HandlerError,
                                                              "perf.toggle_panel: the panel was toggled but "
                                                              "the settings file could not be written");
                            }
                            return CommandResult::Success({{"showPerformance", newOpen}});
                        } catch (const std::exception& e) {
                            return CommandResult::Failure(ErrorCode::HandlerError,
                                                          std::string("perf.toggle_panel failed: ") + e.what());
                        }
                    });
    c.DryRunSupported = true;
    c.Params = {
        {[] {
            ParamSpec p;
            p.Name = "open";
            p.Type = ParamType::Bool;
            p.Description = "true=show, false=hide, omit=toggle current state.";
            return p;
        }()},
    };
    reg.Register(std::move(c));
}

// What one debug.grid.edit-burst call asked for.
struct GridEditBurstRequest {
    int Count = 0;
    std::string FieldId;
    std::string IssueId;
    std::string NewValue;
};

// The timings gathered so far. One thread touches it at a time: a UI-thread pass, then the caller, in turn.
struct GridEditBurstRun {
    std::vector<double> SamplesMs;
    double WallMs = 0.0;
};

// How long one UI-thread pass may spend on edits before it gives the frame back (the dispatcher drains 4 ms a frame).
constexpr std::int64_t kEditBurstPassBudgetUs = 2000;
// A caller on the UI thread cannot give the frame back between edits, so its whole burst stops here, one edit
// past it at most (Pillar 2: 100 ms).
constexpr std::int64_t kEditBurstInlineBudgetUs = 50000;

std::atomic<std::int64_t>& EditBurstPassBudgetOverrideUs() {
    static std::atomic<std::int64_t> overrideUs{-1};
    return overrideUs;
}

std::chrono::microseconds EditBurstBudget(std::int64_t defaultUs) {
    const std::int64_t overrideUs = EditBurstPassBudgetOverrideUs().load(std::memory_order_relaxed);
    return std::chrono::microseconds(overrideUs >= 0 ? (std::min)(overrideUs, defaultUs) : defaultUs); // only shorter
}

// True for an edit this command put in the pipeline: its own issue, a pane, and no tracker to go to. An edit without a
// pane is never its own: the pipeline would bind that one to the focused tracker.
bool IsBurstEdit(const PendingFieldEdit& edit, const GridEditBurstRequest& request) {
    return edit.IssueId == request.IssueId && !edit.Target.PaneId.empty() && !edit.Target.Backend &&
           edit.Target.BackendKey.empty();
}

// One UI-thread pass: runs edits until `request.Count` are timed or `budget` is spent, and always at least one.
// False, with nothing run, when the grid holds somebody else's edit: the pump below would send it, and a held edit
// (a tracker error banner holds them) is the user's to release.
bool RunGridEditBurstPass(AppController& app, const GridEditBurstRequest& request, std::chrono::microseconds budget,
                          GridEditBurstRun& run) {
    if (std::any_of(g_ui.queuedFieldEdits.begin(), g_ui.queuedFieldEdits.end(),
                    [&request](const PendingFieldEdit& edit) { return !IsBurstEdit(edit, request); })) {
        return false;
    }
    TrackerField field;
    if (const std::shared_ptr<const TrackerField> meta = app.FindFieldSnapshotById(request.FieldId)) {
        field = *meta;
    } else {
        field.Id = request.FieldId;
        field.Name = request.FieldId;
        field.Type = "string";
    }

    // The same input shape as the SmatchetActiveProjectGridUi caller: a fresh one-edit batch per iteration.
    PendingFieldEdit oneEdit;
    oneEdit.IssueId = request.IssueId;
    oneEdit.Field = field;
    oneEdit.Values = std::vector<std::string>{request.NewValue};
    // The commit runs its real UI-thread and worker path in the focused pane, but with no tracker and no queue to go
    // to: a measurement never changes a ticket (#3095). An empty pane id would bind the edit to the focused tracker.
    oneEdit.Target = app.LatchPendingActionTarget();
    oneEdit.Target.Backend.reset();
    oneEdit.Target.BackendKey.clear();
    if (oneEdit.Target.PaneId.empty()) {
        oneEdit.Target.PaneId = "edit-burst";
    }

    const std::size_t wanted = static_cast<std::size_t>(request.Count);
    const auto passStart = std::chrono::steady_clock::now();
    const auto deadline = passStart + budget;
    auto now = passStart;
    do {
        std::vector<PendingFieldEdit> pendingEdits;
        pendingEdits.push_back(oneEdit);
        const auto t0 = std::chrono::steady_clock::now();
        ProcessGridFieldEdits(app, g_ui, pendingEdits, /*readOnlyMode=*/false);
        now = std::chrono::steady_clock::now();
        run.SamplesMs.push_back(std::chrono::duration<double, std::milli>(now - t0).count());
    } while (run.SamplesMs.size() < wanted && now < deadline);
    // The passes only: the frames drawn between them are not the edits' cost.
    run.WallMs += std::chrono::duration<double, std::milli>(now - passStart).count();
    return true;
}

// Stats: mean, p50, p95, p99, max of the timed edits.
CommandResult GridEditBurstAnswer(const GridEditBurstRequest& request, const GridEditBurstRun& run) {
    std::vector<double> sorted = run.SamplesMs;
    std::sort(sorted.begin(), sorted.end());
    const auto pct = [&sorted](double q) -> double {
        if (sorted.empty()) {
            return 0.0;
        }
        const size_t n = sorted.size();
        const double idxD = q * static_cast<double>(n - 1);
        const double capD = static_cast<double>(n - 1);
        const size_t idx = static_cast<size_t>(idxD < capD ? idxD : capD);
        return sorted[idx];
    };
    const double mean =
        sorted.empty() ? 0.0 : std::accumulate(sorted.begin(), sorted.end(), 0.0) / static_cast<double>(sorted.size());

    nlohmann::json out;
    out["field"] = request.FieldId;
    out["issue"] = request.IssueId;
    out["iterations"] = static_cast<int>(sorted.size());
    if (sorted.size() < static_cast<std::size_t>(request.Count)) { // only a caller on the UI thread is cut short
        out["truncated"] = true;
        out["requested"] = request.Count;
    }
    out["wall_clock_ms"] = run.WallMs;
    out["per_event_mean_ms"] = mean;
    out["per_event_p50_ms"] = pct(0.50);
    out["per_event_p95_ms"] = pct(0.95);
    out["per_event_p99_ms"] = pct(0.99);
    out["per_event_max_ms"] = sorted.empty() ? 0.0 : sorted.back();
    out["target_mean_ms"] = 6.94;
    out["target_p99_ms"] = 10.0;
    out["ok_mean"] = mean <= 6.94;
    out["ok_p99"] = pct(0.99) <= 10.0;
    return CommandResult::Success(std::move(out));
}

// The UI thread never runs the burst in one piece. From a worker (MCP, the command line's spawned instance) each
// pass is its own posted task, so frames are drawn between passes; a caller already on the UI thread gets one
// bounded pass and an answer that says how far it got.
CommandResult RunGridEditBurst(AppController& app, const GridEditBurstRequest& request) {
    const std::shared_ptr<GridEditBurstRun> run = std::make_shared<GridEditBurstRun>();
    run->SamplesMs.reserve(static_cast<std::size_t>(request.Count));
    const bool onUiThread = app.IsOnUiThread();
    const std::int64_t budgetUs = onUiThread ? kEditBurstInlineBudgetUs : kEditBurstPassBudgetUs;
    do {
        const CommandResult pass = RunOnUiThreadAsCommandResult(app, [&app, request, run, budgetUs]() {
            if (!RunGridEditBurstPass(app, request, EditBurstBudget(budgetUs), *run)) {
                return CommandResult::Failure(ErrorCode::HandlerError,
                                              "debug.grid.edit-burst: the grid has edits waiting to be sent.",
                                              "Run it again once they are sent or discarded.");
            }
            return CommandResult::Success(nlohmann::json::object());
        });
        if (!pass.Ok) {
            return pass; // edits of the user's are waiting, the window is closing, or the pass threw
        }
    } while (!onUiThread && run->SamplesMs.size() < static_cast<std::size_t>(request.Count));
    return GridEditBurstAnswer(request, *run);
}

} // namespace

void SetGridEditBurstPassBudgetForTests(std::int64_t microseconds) {
    EditBurstPassBudgetOverrideUs().store(microseconds, std::memory_order_relaxed);
}

namespace {

void RegisterDebugGridEditBurstCommand(CommandRegistry& reg, AppController& app) {
    // debug.grid.edit-burst — headless harness that exercises the grid cell
    // commit pipeline `count` times and reports per-invocation wall-clock
    // statistics. Used by `scripts/dev/test-grid-edit-perf-postfix.sh` to
    // assert the UI thread never blocks for an HTTP roundtrip on edit.
    // The edits run on the UI thread (RunGridEditBurst), a few milliseconds
    // of them per frame, because ProcessGridFieldEdits mutates the singleton
    // UiDrawSession (g_ui) which is UI-thread owned. Per-iteration timing is
    // therefore a true measure of UI-thread cost — the same code path the user pays.
    // The edits carry no tracker and no queue, so each worker stops at
    // "no tracker backend" in every session, a connected one included; the
    // check is about UI-thread cost, not the HTTP transport.
    Command c = MakeCommand("debug.grid.edit-burst",
                            "Drive N synthetic cell commits through ProcessGridFieldEdits and report wall-clock stats.",
                            [&app](const nlohmann::json& args, const CommandContext& /*ctx*/) {
                                GridEditBurstRequest request;
                                request.Count =
                                    (std::max)(1, (std::min)(static_cast<int>(args.value("count", 200)), 100000));
                                request.FieldId = args.value("field", std::string("summary"));
                                // Never a real ticket by default: the failed commits leave "burst-edit" as the rejected
                                // text of its cell, and the editor would offer that text again.
                                request.IssueId = args.value("issue", std::string());
                                if (request.IssueId.empty()) {
                                    request.IssueId = "SMATCHET-PERF-1";
                                }
                                request.NewValue = args.value("value", std::string("burst-edit"));
                                return RunGridEditBurst(app, request);
                            });
    std::vector<ParamSpec> params;
    params.push_back(
        PInt("count",
             "Number of synthetic edits to drive. Clamped to [1, 100000]; a caller on the UI thread gets as "
             "many as fit in 50 ms, and the answer then says truncated.",
             200));
    params.push_back(PString("field", "Tracker field id (default 'summary').", false));
    params.push_back(PString("issue", "Issue id (default: SMATCHET-PERF-1, which no tracker holds).", false));
    params.push_back(PString("value", "New value to write (default 'burst-edit').", false));
    c.Params = std::move(params);
    c.Destructive = false; // Nothing is sent to a tracker or saved in the offline queue.
    c.Idempotent = false;
    c.DeveloperOnly = true;
    c.LocalUserOnly = true; // it keeps the UI thread busy for as long as the caller likes
    reg.Register(std::move(c));
}

} // namespace

void RegisterPerfCommands(CommandRegistry& reg, AppController& app) {
    RegisterPerfSnapshotCommand(reg);
    RegisterPerfMemoryCommand(reg, app);
    RegisterPerfFrameCountCommand(reg);
    RegisterPerfDumpCommand(reg);
    RegisterPerfResetCommand(reg);
    RegisterPerfTogglePanelCommand(reg, app);
    RegisterDebugGridEditBurstCommand(reg, app);
}

} // namespace cmd
} // namespace smatchet
