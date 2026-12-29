// offline.* — pending creates / field edits queue inspection + replay + prune.

#include "BuiltinCommands_Internal.h"

#include "Commands/Command.h"
#include "Commands/CommandRegistry.h"

// fan-in Phase 5: depend on the narrow IAppOfflineQueue facet, not the full AppController.h
// (drops this TU off the AppController.h fan-in count). CachedTicketTypes.h provides the
// pending/dead record element types iterated below; Sync/OfflineQueueTypes.h completes the
// delete-summary return types (`.Deleted`) the facet forward-declares.
#include "Interfaces/IAppOfflineQueue.h"
#include "CachedTicketTypes.h"
#include "SmatchetLocalization.h"
#include "Sync/OfflineQueueTypes.h"
#include "Tracker/IssueDraft.h"
#include "Ui/ToastHistoryPure.h"
#include <nlohmann/json.hpp> // this TU constructs nlohmann::json directly.

#include <algorithm>
#include <cstdint>
#include <functional>
#include <iterator>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace smatchet {
namespace cmd {

using builtin_detail::BlockingCommand;
using builtin_detail::MakeCommand;
using builtin_detail::OutcomeToast;
using builtin_detail::PaginateJsonArray;
using builtin_detail::PInt;
using builtin_detail::RunOffUiThread;

namespace {

std::string QueueToastTitle() { return SmatchetLocalization::T("cmdpalette.offline_title", "Offline queue"); }

OutcomeToast PendingToast(const nlohmann::json& data) {
    return {QueueToastTitle(),
            SmatchetLocalization::Format("cmdpalette.offline_pending", "Queued: %d new issues, %d field edits.",
                                         data["creates"].value("total", 0), data["fieldEdits"].value("total", 0)),
            ToastType::Info};
}

// OfflineReplayStart::Reason in the user's language; its Message is the English text of the wire.
std::string ReplayRefusal(const std::string& reason, const std::string& message) {
    const auto text = [&reason](const char* id, const char* key, const char* english) {
        return reason == id ? std::string(SmatchetLocalization::T(key, english)) : std::string();
    };
    const std::string candidates[] = {
        text("nothing-queued", "cmdpalette.replay_nothing", "Nothing is queued."),
        text("no-tracker", "cmdpalette.replay_no_tracker", "No tracker is connected."),
        text("read-only", "cmdpalette.replay_read_only", "Read-only mode is enabled in Preferences."),
        text("token-withheld", "cmdpalette.replay_token",
             "The tracker site changed: enter its token in Preferences first."),
        text("held-rows", "cmdpalette.replay_held",
             "The queued changes belong to another tracker or account, wait for your review in the Offline Queue "
             "panel, or are open as a new-issue draft."),
        text("tracker-offline", "cmdpalette.replay_offline",
             "The tracker cannot be reached. The changes are sent once it answers."),
        text("cache-unavailable", "cmdpalette.replay_no_cache", "The local database is not open."),
    };
    for (const std::string& candidate : candidates) {
        if (!candidate.empty()) {
            return candidate;
        }
    }
    return message; // no-frame-loop: a process that shows no toast
}

OutcomeToast ReplayToast(const nlohmann::json& result) {
    const nlohmann::json& data = result.contains("wouldDo") ? result["wouldDo"] : result;
    if (data.contains("message")) {
        return {QueueToastTitle(),
                ReplayRefusal(data.value("reason", std::string()), data.value("message", std::string())),
                ToastType::Warning};
    }
    return {QueueToastTitle(),
            SmatchetLocalization::Format(
                "cmdpalette.offline_replay", "To send: %d new issues, %d field edits, %d other changes.",
                data.value("pendingCreates", 0), data.value("pendingFieldEdits", 0), data.value("pendingActions", 0)),
            ToastType::Info};
}

OutcomeToast PruneToast(const nlohmann::json& result) {
    const bool preview = result.contains("wouldDo");
    const nlohmann::json& data = preview ? result["wouldDo"] : result;
    return {QueueToastTitle(),
            preview ? SmatchetLocalization::Format("cmdpalette.offline_prune_preview",
                                                   "Would delete %d failed new issues and %d failed field edits.",
                                                   data.value("deadCreates", 0), data.value("deadFieldEdits", 0))
                    : SmatchetLocalization::Format("cmdpalette.offline_pruned",
                                                   "Deleted %d failed new issues and %d failed field edits.",
                                                   data.value("deletedCreates", 0), data.value("deletedFieldEdits", 0)),
            ToastType::Info};
}

// Every offline.* command reads or writes the database, which a sync can hold for a while, so none may do it on the
// UI thread (#2985).
CommandResult RunQueueWork(const CommandContext& ctx, const char* name, std::function<CommandResult()> work,
                           std::function<OutcomeToast(const nlohmann::json&)> describe) {
    BlockingCommand command;
    command.Name = name;
    command.Title = QueueToastTitle();
    command.Work = std::move(work);
    command.Describe = std::move(describe);
    return RunOffUiThread(ctx, std::move(command));
}

CommandResult ListPending(const IAppOfflineQueue& app, int limit, int offset) {
    nlohmann::json creates = nlohmann::json::array();
    for (const PendingCreate& pc : app.GetPendingCreates()) {
        nlohmann::json one;
        one["id"] = static_cast<long long>(pc.Id);
        one["attempts"] = pc.Attempts;
        one["payload"] = IssueDraftHelpers::WithoutQueuedAccount(pc.Payload);
        creates.push_back(std::move(one));
    }
    nlohmann::json edits = nlohmann::json::array();
    for (const PendingFieldEditRecord& fe : app.GetPendingFieldEdits()) {
        nlohmann::json one;
        one["id"] = static_cast<long long>(fe.Id);
        one["ticketId"] = fe.IssueKey;
        one["fieldId"] = fe.FieldId;
        one["attempts"] = fe.Attempts;
        edits.push_back(std::move(one));
    }
    nlohmann::json out;
    out["creates"] = PaginateJsonArray(creates, limit, offset);
    out["fieldEdits"] = PaginateJsonArray(edits, limit, offset);
    return CommandResult::Success(std::move(out));
}

CommandResult ReplayNow(IAppOfflineQueue& app, bool dryRun) {
    const OfflineReplayStart start = app.ReplayOfflineQueuesNow(dryRun);
    nlohmann::json out;
    out["pendingCreates"] = start.Creates;
    out["pendingFieldEdits"] = start.FieldEdits;
    out["pendingActions"] = start.Actions;
    if (!start.Started) {
        out["reason"] = start.Reason;
        out["message"] = start.Message;
    }
    if (dryRun) {
        nlohmann::json wrapped;
        wrapped["wouldDo"] = std::move(out);
        return CommandResult::Success(std::move(wrapped));
    }
    out["triggered"] = start.Started;
    return CommandResult::Success(std::move(out));
}

CommandResult PruneDead(IAppOfflineQueue& app, bool dryRun) {
    const std::vector<DeadPendingCreate> deadCreates = app.GetDeadPendingCreates();
    const std::vector<DeadPendingFieldEdit> deadEdits = app.GetDeadPendingFieldEdits();
    if (dryRun) {
        return CommandResult::Success({{"wouldDo",
                                        {{"deadCreates", static_cast<int>(deadCreates.size())},
                                         {"deadFieldEdits", static_cast<int>(deadEdits.size())}}}});
    }
    std::vector<std::int64_t> createIds;
    std::vector<std::int64_t> editIds;
    createIds.reserve(deadCreates.size());
    editIds.reserve(deadEdits.size());
    std::transform(deadCreates.begin(), deadCreates.end(), std::back_inserter(createIds),
                   [](const DeadPendingCreate& d) { return d.DeadId; });
    std::transform(deadEdits.begin(), deadEdits.end(), std::back_inserter(editIds),
                   [](const DeadPendingFieldEdit& d) { return d.DeadId; });
    const DeadLetterDeleteSummary creates = app.DeleteDeadPendingCreates(createIds);
    const DeadFieldEditDeleteSummary edits = app.DeleteDeadPendingFieldEdits(editIds);
    nlohmann::json out;
    out["deletedCreates"] = creates.Deleted;
    out["deletedFieldEdits"] = edits.Deleted;
    if (creates.Failed + edits.Failed > 0) {
        CommandResult failed = CommandResult::Failure(ErrorCode::HandlerError, "Some failed changes were not deleted.",
                                                      "The log has the database error.");
        out["failed"] = creates.Failed + edits.Failed;
        failed.Error.Details = std::make_shared<nlohmann::json>(std::move(out));
        return failed;
    }
    return CommandResult::Success(std::move(out));
}

} // namespace

void RegisterOfflineCommands(CommandRegistry& reg, IAppOfflineQueue& app) {
    IAppOfflineQueue* const queue = &app;
    {
        Command c =
            MakeCommand("offline.list_pending", "List pending (queued) offline creates and field edits.",
                        [queue](const nlohmann::json& args, const CommandContext& ctx) {
                            const int limit = args.value("limit", 50);
                            const int offset = args.value("offset", 0);
                            return RunQueueWork(
                                ctx, "offline.list_pending",
                                [queue, limit, offset]() { return ListPending(*queue, limit, offset); }, PendingToast);
                        });
        c.Params = {
            PInt("limit", "Max items per category.", 50),
            PInt("offset", "Pagination offset.", 0),
        };
        reg.Register(std::move(c));
    }

    {
        Command c = MakeCommand(
            "offline.replay_now",
            "Send every change queued for the current tracker now (issues, field edits, comments, worklogs) and say "
            "whether a replay started.",
            [queue](const nlohmann::json&, const CommandContext& ctx) {
                const bool dryRun = ctx.DryRun;
                return RunQueueWork(
                    ctx, "offline.replay_now", [queue, dryRun]() { return ReplayNow(*queue, dryRun); }, ReplayToast);
            });
        c.Description = "Returns {triggered, pendingCreates, pendingFieldEdits, pendingActions}. The replay runs in "
                        "the background. When nothing starts, triggered is false and `reason` (cache-unavailable, "
                        "no-tracker, read-only, token-withheld, nothing-queued, held-rows, no-frame-loop, "
                        "tracker-offline) and `message` say why.";
        c.Destructive = true;
        c.Idempotent = false;
        c.DryRunSupported = true;
        reg.Register(std::move(c));
    }

    {
        Command c = MakeCommand(
            "offline.prune_dead", "Permanently delete all dead-letter offline creates and field edits.",
            [queue](const nlohmann::json&, const CommandContext& ctx) {
                const bool dryRun = ctx.DryRun;
                return RunQueueWork(
                    ctx, "offline.prune_dead", [queue, dryRun]() { return PruneDead(*queue, dryRun); }, PruneToast);
            });
        c.Destructive = true;
        c.DryRunSupported = true;
        reg.Register(std::move(c));
    }
}

} // namespace cmd
} // namespace smatchet
