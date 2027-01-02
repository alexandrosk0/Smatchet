// ticket.* — ticket mutations (set_field, set_fields, set_field_bulk, add_comment,
// add_worklog, transition, create).

#include "BuiltinCommands_Internal.h"

#include "Commands/BulkJobLog.h"
#include "Commands/Command.h"
#include "Commands/CommandRegistry.h"
#include "Commands/IAppThreading.h"
#include "Commands/MainThreadDispatch.h" // RunOnUiThread
#include "Commands/SerialWorkLane.h"

// fan-in Phase 5: depend on the narrow IAppTicketMutations facet, not the full AppController.h.
// The facet forward-declares the rank-3 Tracker payload types; this TU includes their full
// definitions (below) since it constructs/derefs them and reads IssueCreateResult from the future.
#include "Interfaces/IAppTicketMutations.h"
#include <nlohmann/json.hpp> // this TU constructs nlohmann::json directly.
#include "Config/CacheBackendKeyPure.h"
#include "ConfigManager.h"
#include "IssueDraft.h"
#include "LocalCacheManager.h"
#include "Logger.h"
#include "SmatchetLocalization.h"
#include "IssueCreatePipeline.h" // IssueCreateResult (returned by CreateIssueAsync().get())
#include "TrackerFieldSchema.h"
#include "Tracker/TrackerFieldValueUtils.h"
#include "PendingActionTypes.h"
#include "OfflineFieldConflictPolicy.h"      // SameFieldValue
#include "Tracker/TrackerFieldPayloadPure.h" // FieldUsesAdfDocument
#include "Ui/BulkFieldEditPure.h"
#include "Ui/GridPastePure.h" // CanRestore
#include "Ui/PendingActionSubmitAsync.h"
#include "Ui/SmatchetToast.h"

#include <algorithm>
#include <cmath>
#include <chrono>
#include <climits>
#include <cstdint>
#include <exception>
#include <functional>
#include <future>
#include <iterator>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace smatchet {
namespace cmd {

using builtin_detail::BlockingCommand;
using builtin_detail::LeavesUiThread;
using builtin_detail::MakeCommand;
using builtin_detail::OutcomeToast;
using builtin_detail::PString;
using builtin_detail::RunOffUiThread;

namespace {

const char* const kWaitsForKeyMessage =
    "not sent: the account of the API key has changed or is not known yet; it waits in the offline queue";
const char* const kWaitsForSiteMessage = "not sent: the settings name another site than this ticket's; it waits in "
                                         "the offline queue until those settings are back";

// Why a queued write waits for a change of the settings and not for the tracker; null when it does not. The
// arguments are the two flags of its result.
const char* HeldMessage(bool heldForAccount, bool heldForSite) {
    if (heldForSite) {
        return kWaitsForSiteMessage;
    }
    return heldForAccount ? kWaitsForKeyMessage : nullptr;
}

// Success data of a field edit, comment or worklog: {"ok": true}, plus "queued": true and the queue row
// id as "offlineId" when the tracker was unreachable and the write was saved to send on reconnect
// (offline queues, Quality Pillar 6), and "needsReview": true when it is NOT resent on its own — a
// worklog whose send may have landed waits for the user to check the issue. A "message" says when it waits for
// its account or its site and not for the tracker.
nlohmann::json PendingActionSuccessData(const PendingActionSubmitResult& result) {
    nlohmann::json data = {{"ok", true}};
    if (result.K == PendingActionSubmitResult::Kind::Queued) {
        data["queued"] = true;
        data["offlineId"] = result.QueueId;
        if (result.NeedsReview) {
            data["needsReview"] = true;
        }
        if (const char* const held = HeldMessage(result.HeldForAccount, result.HeldForSite)) {
            data["message"] = held;
        }
    }
    return data;
}

const char* const kPaneChangedMessage =
    "The focused pane or its tracker changed before this started, so nothing was written. Run it again in that pane.";

// The pane a write that needs nothing else of the pane goes to: the one the user confirmed it for, else the focused.
PendingActionTarget WriteTarget(const IAppTicketMutations& app, const CommandContext& ctx) {
    return ctx.ConfirmedTarget ? *ctx.ConfirmedTarget : app.LatchPendingActionTarget();
}

// False when `now` is not the pane, or not the tracker, the user confirmed the command for. For a command that also
// reads the focused pane's fields or issues: those would be another tracker's, so it is refused and not redirected.
// Checked after those reads and before the first send.
bool IsConfirmedPane(const CommandContext& ctx, const PendingActionTarget& now) {
    const PendingActionTarget* confirmed = ctx.ConfirmedTarget.get();
    return confirmed == nullptr ||
           (confirmed->PaneId == now.PaneId && confirmed->BackendKey == now.BackendKey &&
            confirmed->BackendGeneration == now.BackendGeneration && confirmed->QueuedAccount == now.QueuedAccount);
}

CommandResult PaneChangedResult() { return CommandResult::Failure(ErrorCode::ValidationError, kPaneChangedMessage); }

// A field the focused pane's catalog does not have: missing, or looked up in another pane than the confirmed one.
CommandResult FieldNotFoundResult(const IAppTicketMutations& app, const CommandContext& ctx,
                                  const std::string& message) {
    return IsConfirmedPane(ctx, app.LatchPendingActionTarget())
               ? CommandResult::Failure(ErrorCode::NotFound, message, "Run fields.refresh_catalog first.")
               : PaneChangedResult();
}

std::string PendingActionError(const PendingActionSubmitResult& result) {
    return result.Error.empty() ? std::string("the tracker did not accept it.") : result.Error;
}

// The lane the single-ticket writes share, so a script's edits reach the tracker in the order it made them.
using LanePtr = std::shared_ptr<SerialWorkLane>;

const char* const kReadOnlyRefusal = "Read-only mode is enabled in Preferences.";

// Sends one field edit from the thread that does the waiting. The connectivity is read now, not at dispatch: the
// tracker may have dropped since, and a stale "online" would wait out the HTTP retry window before it queues. Quitting
// joins this thread, so from then on an edit goes to the offline queue with no network request and replays on the next
// start (Pillar 6, #2697).
PendingActionSubmitResult SendFieldEdit(IAppTicketMutations& app, PendingActionTarget target, const std::string& id,
                                        const TrackerField& field, const std::vector<std::string>& values) {
    target.Connectivity = app.GetLastTrackerConnectivityState();
    return app.IsShuttingDown() ? app.QueueFieldEditWithoutSending(target, id, field, values)
                                : app.SubmitFieldEditOrQueue(target, id, field, values);
}

// The target of a comment or worklog, by the same rule: an offline connectivity makes the submit queue it at once.
PendingActionTarget TargetForSend(const IAppTicketMutations& app, PendingActionTarget target) {
    target.Connectivity =
        app.IsShuttingDown() ? TrackerConnectivityState::TransportDown : app.GetLastTrackerConnectivityState();
    return target;
}

// The toast of a queued write or create; a "message" in `data` says that it waits for the settings.
OutcomeToast QueuedToast(const std::string& subject, const nlohmann::json& data) {
    std::string text = SmatchetLocalization::Format("toast.lua_queued", "Queued: %s", subject.c_str());
    const std::string message = data.value("message", std::string());
    const bool waitsForSettings = !message.empty();
    if (waitsForSettings) {
        const bool heldForSite = message == kWaitsForSiteMessage;
        text += '\n';
        text += smatchet::ui::WaitsForSettingsText(!heldForSite, heldForSite);
    }
    return {SmatchetLocalization::T("toast.queued_offline", "Queued Offline"), std::move(text),
            waitsForSettings ? ToastType::Warning : ToastType::Info};
}

// The toast of a ticket write that ran in the background, from its success data (PendingActionSuccessData).
OutcomeToast TicketWriteToast(const std::string& id, const nlohmann::json& data) {
    if (data.value("needsReview", false)) {
        return {SmatchetLocalization::T("toast.queued_offline", "Queued Offline"),
                SmatchetLocalization::Format("cmdpalette.ticket_review",
                                             "%s: the tracker may have received it. Check the issue, then the Offline "
                                             "Queue panel.",
                                             id.c_str()),
                ToastType::Warning};
    }
    if (data.value("queued", false)) {
        return QueuedToast(id, data);
    }
    return {SmatchetLocalization::T("toast.tracker", "Tracker"),
            SmatchetLocalization::Format("cmdpalette.ticket_saved", "Saved: %s", id.c_str()), ToastType::Success};
}

// Runs a ticket write that waits for the tracker (RunOffUiThread). Read-only mode is refused before the hand-off, so
// the palette still shows it inline and keeps the typed arguments.
CommandResult RunTicketWrite(const CommandContext& ctx, const LanePtr& lane, const char* name, const std::string& id,
                             std::function<CommandResult()> work, std::function<void()> onUnrun) {
    if (LeavesUiThread(ctx) && ConfigManager::Load().ReadOnlyMode) {
        return CommandResult::Failure(ErrorCode::BackendError, kReadOnlyRefusal);
    }
    BlockingCommand command;
    command.Name = name;
    command.Title = SmatchetLocalization::T("toast.tracker", "Tracker");
    command.Work = std::move(work);
    command.Describe = [id](const nlohmann::json& data) { return TicketWriteToast(id, data); };
    command.OnUnrun = std::move(onUnrun);
    command.Lane = lane;
    command.Started["id"] = id;
    return RunOffUiThread(ctx, std::move(command));
}

// One field edit: ticket.set_field and ticket.transition. The target is latched here, on the dispatching thread.
CommandResult RunSingleFieldEdit(IAppTicketMutations& app, const CommandContext& ctx, const LanePtr& lane,
                                 const char* name, const std::string& id,
                                 const std::shared_ptr<const TrackerField>& field, const std::string& value,
                                 const char* failurePrefix, const char* failureHint) {
    IAppTicketMutations* const appPtr = &app;
    const PendingActionTarget target = app.LatchPendingActionTarget();
    if (!IsConfirmedPane(ctx, target)) {
        return PaneChangedResult();
    }
    const std::vector<std::string> values = {value};
    const std::string prefix = failurePrefix;
    const std::string hint = failureHint;
    return RunTicketWrite(
        ctx, lane, name, id,
        [appPtr, target, id, field, values, prefix, hint]() {
            const PendingActionSubmitResult r = SendFieldEdit(*appPtr, target, id, *field, values);
            if (r.K == PendingActionSubmitResult::Kind::Failed) {
                return CommandResult::Failure(ErrorCode::BackendError, prefix + PendingActionError(r), hint);
            }
            return CommandResult::Success(PendingActionSuccessData(r));
        },
        [appPtr, target, id, field, values]() {
            UnrunFieldEditJob job;
            job.Target = target;
            job.Field = field;
            job.Rows.push_back(UnrunFieldEditRow{id, values});
            appPtr->StashUnrunFieldEdits(std::move(job));
        });
}

// A comment or a worklog. `submit` sends it to the target it is given, or queues it when that target is offline; the
// shutdown calls the same function for a write whose task never ran.
CommandResult RunCollaborationWrite(IAppTicketMutations& app, const CommandContext& ctx, const LanePtr& lane,
                                    const char* name, const std::string& id, const char* failurePrefix,
                                    const nlohmann::json& extraData,
                                    std::function<PendingActionSubmitResult(const PendingActionTarget&)> submit) {
    IAppTicketMutations* const appPtr = &app;
    const PendingActionTarget target = WriteTarget(app, ctx);
    const std::string prefix = failurePrefix;
    const std::string what = std::string(name) + " on " + id;
    return RunTicketWrite(
        ctx, lane, name, id,
        [appPtr, target, prefix, extraData, submit]() {
            const PendingActionSubmitResult r = submit(TargetForSend(*appPtr, target));
            if (r.K == PendingActionSubmitResult::Kind::Failed) {
                return CommandResult::Failure(ErrorCode::BackendError, prefix + PendingActionError(r));
            }
            nlohmann::json data = PendingActionSuccessData(r);
            data.update(extraData);
            return CommandResult::Success(std::move(data));
        },
        [appPtr, target, submit, what]() {
            UnrunWrite write;
            write.What = what;
            write.QueueOffline = [target, submit]() {
                PendingActionTarget offline = target;
                offline.Connectivity = TrackerConnectivityState::TransportDown; // queue, send nothing
                return submit(offline).K == PendingActionSubmitResult::Kind::Queued;
            };
            appPtr->StashUnrunWrite(std::move(write));
        });
}

static void RegisterSetFieldCommand(CommandRegistry& reg, IAppTicketMutations& app, const LanePtr& lane) {
    Command c =
        MakeCommand("ticket.set_field", "Update a single field on a ticket.",
                    [&app, lane](const nlohmann::json& args, const CommandContext& ctx) {
                        const std::string id = args.value("id", std::string());
                        const std::string field = args.value("field", std::string());
                        const std::string value = args.value("value", std::string());
                        if (ctx.DryRun) {
                            // Read current value for the diff preview.
                            auto snap = app.GetActiveTicketsSnapshot();
                            std::string from;
                            if (snap) {
                                auto it = std::find_if(snap->begin(), snap->end(),
                                                       [&id](const CachedTicket& t) { return t.id == id; });
                                if (it != snap->end()) {
                                    auto fit = it->fieldValues.find(field);
                                    if (fit != it->fieldValues.end())
                                        from = fit->second;
                                }
                            }
                            return CommandResult::Success(
                                {{"wouldDo", {{"ticket", id}, {"field", field}, {"from", from}, {"to", value}}}});
                        }
                        const std::shared_ptr<const TrackerField> fieldMeta = app.FindFieldSnapshotById(field);
                        if (!fieldMeta) {
                            return FieldNotFoundResult(app, ctx, "Field '" + field + "' not found in catalog.");
                        }
                        return RunSingleFieldEdit(app, ctx, lane, "ticket.set_field", id, fieldMeta, value,
                                                  "Field edit failed: ", "Check tracker connectivity.");
                    });
    c.Destructive = true;
    c.Idempotent = false;
    c.DryRunSupported = true;
    c.Params = {
        PString("id", "Ticket id (e.g. 'PROJ-1').", true),
        PString("field", "Field id (e.g. 'status', 'priority').", true),
        PString("value", "New field value (raw string).", true),
    };
    reg.Register(std::move(c));
}

static void RegisterAddCommentCommand(CommandRegistry& reg, IAppTicketMutations& app, const LanePtr& lane) {
    Command c = MakeCommand("ticket.add_comment", "Post a plain-text comment on a ticket.",
                            [&app, lane](const nlohmann::json& args, const CommandContext& ctx) {
                                const std::string id = args.value("id", std::string());
                                const std::string body = args.value("body", std::string());
                                IAppTicketMutations* const appPtr = &app;
                                return RunCollaborationWrite(app, ctx, lane, "ticket.add_comment", id,
                                                             "Comment failed: ", nlohmann::json::object(),
                                                             [appPtr, id, body](const PendingActionTarget& target) {
                                                                 return appPtr->SubmitOrQueueComment(target, id, body);
                                                             });
                            });
    c.Destructive = true;
    c.Idempotent = false;
    c.Params = {
        PString("id", "Ticket id.", true),
        PString("body", "Comment body (plain text).", true),
    };
    reg.Register(std::move(c));
}

static void RegisterAddWorklogCommand(CommandRegistry& reg, IAppTicketMutations& app, const LanePtr& lane) {
    Command c = MakeCommand(
        "ticket.add_worklog", "Log time worked on a ticket.",
        [&app, lane](const nlohmann::json& args, const CommandContext& ctx) {
            const int seconds = args.value("seconds", 0);
            // Reject a non-positive duration HERE, not at the tracker. The registry's
            // Required check only catches an omitted `seconds`; 0 (the value.value()
            // default, and what a caller sending `"seconds": 0` means) and a negative
            // both used to reach the tracker as timeSpent="0s" / "-30s" and come back
            // as an opaque backend rejection the caller cannot act on (#2054).
            if (seconds <= 0) {
                return CommandResult::Failure(ErrorCode::ValidationError,
                                              "Argument 'seconds' for 'ticket.add_worklog' must be > 0.",
                                              "Pass --seconds=<positive integer>.");
            }
            const std::string id = args.value("id", std::string());
            const std::string comment = args.value("comment", std::string());
            const std::string started = args.value("started", std::string());
            const std::string timeSpent = builtin_detail::FormatWorklogTimeSpent(seconds);
            IAppTicketMutations* const appPtr = &app;
            return RunCollaborationWrite(
                app, ctx, lane, "ticket.add_worklog", id, "Worklog failed: ", {{"timeSpent", timeSpent}},
                [appPtr, id, timeSpent, comment, started](const PendingActionTarget& target) {
                    return appPtr->SubmitOrQueueWorklog(target, id, timeSpent, "", "auto", comment, started);
                });
        });
    // Destructive-from-automation (CLI/MCP/Lua) audit logging is centralized in
    // CommandRegistry::Dispatch (snapshot.Destructive && IsAutomationSource) — handlers do not log
    // it per-command (that would double-log).
    c.Destructive = true;
    c.Idempotent = false;
    {
        ParamSpec ps;
        ps.Name = "seconds";
        ps.Type = ParamType::Int;
        ps.Required = true;
        ps.Description = "Time worked in seconds (e.g. 3600 = 1 hour).";
        // Declare the bound as well as checking it in the handler (#2054). ValidateAndResolveArgs
        // enforces MinInt centrally — which also publishes the bound in the command schema that
        // `--help` and the MCP tool list render, so a caller sees "minimum 1" instead of discovering
        // it by having the tracker reject a timeSpent of "0s". The handler guard stays as the net
        // for any path that resolves args without the validator (the BuiltinCommands_Debug
        // `lines` param sets the same belt-and-braces precedent).
        ps.MinInt = std::make_shared<long long>(1);
        ps.MaxInt = std::make_shared<long long>(INT_MAX); // the handler reads an int
        c.Params.push_back(std::move(ps));
    }
    c.Params.push_back(PString("id", "Ticket id.", true));
    c.Params.push_back(PString("started", "ISO 8601 start timestamp (optional; uses now if empty)."));
    c.Params.push_back(PString("comment", "Worklog description."));
    reg.Register(std::move(c));
}

static void RegisterTransitionCommand(CommandRegistry& reg, IAppTicketMutations& app, const LanePtr& lane) {
    Command c =
        MakeCommand("ticket.transition", "Transition a ticket to a new status.",
                    [&app, lane](const nlohmann::json& args, const CommandContext& ctx) {
                        const std::string id = args.value("id", std::string());
                        const std::string toStatus = args.value("toStatus", std::string());
                        if (ctx.DryRun) {
                            return CommandResult::Success({{"wouldDo", {{"ticket", id}, {"toStatus", toStatus}}}});
                        }
                        const std::shared_ptr<const TrackerField> statusField = app.FindFieldSnapshotById("status");
                        if (!statusField) {
                            return FieldNotFoundResult(app, ctx, "Status field not found in catalog.");
                        }
                        return RunSingleFieldEdit(app, ctx, lane, "ticket.transition", id, statusField, toStatus,
                                                  "Transition failed: ", "");
                    });
    c.Destructive = true;
    c.Idempotent = false;
    c.DryRunSupported = true;
    c.Params = {
        PString("id", "Ticket id.", true),
        PString("toStatus", "Target status value.", true),
    };
    reg.Register(std::move(c));
}

// ticket.set_fields: one entry of `fields`, its metadata looked up before the first write.
struct FieldsEntry {
    std::string FieldId;
    std::shared_ptr<const TrackerField> Field; ///< null: not in the catalog, so not sent
    std::string Value;
};

// Writes the entries in order and reports each. Fails when no entry was saved or queued; its details then hold what
// the success data would.
CommandResult RunSetFields(IAppTicketMutations& app, const PendingActionTarget& target, const std::string& id,
                           const std::vector<FieldsEntry>& entries) {
    nlohmann::json results = nlohmann::json::object();
    int saved = 0;
    int queued = 0;
    int failed = 0;
    bool allUnknown = true;
    std::string failures;
    for (const FieldsEntry& entry : entries) {
        nlohmann::json row;
        std::string error;
        if (!entry.Field) {
            error = "field not found";
        } else {
            allUnknown = false;
            const PendingActionSubmitResult r = SendFieldEdit(app, target, id, *entry.Field, {entry.Value});
            if (r.K == PendingActionSubmitResult::Kind::Failed) {
                error = PendingActionError(r);
            } else {
                row = PendingActionSuccessData(r);
                ++(r.K == PendingActionSubmitResult::Kind::Queued ? queued : saved);
            }
        }
        if (!error.empty()) {
            row["ok"] = false;
            ++failed;
            failures += (failures.empty() ? "" : "; ") + entry.FieldId + ": " + error;
        }
        row["error"] = error;
        results[entry.FieldId] = std::move(row);
    }
    nlohmann::json data = {{"results", results}, {"saved", saved}, {"queued", queued}, {"failed", failed}};
    if (failed > 0 && saved + queued == 0) {
        CommandResult r = CommandResult::Failure(allUnknown ? ErrorCode::NotFound : ErrorCode::BackendError,
                                                 "No field of " + id + " was saved: " + failures,
                                                 allUnknown ? "Run fields.refresh_catalog first." : "");
        r.Error.Details = std::make_shared<nlohmann::json>(std::move(data));
        return r;
    }
    if (failed > 0) {
        data["failures"] = failures;
    }
    return CommandResult::Success(std::move(data));
}

OutcomeToast SetFieldsToast(const std::string& id, const nlohmann::json& data) {
    if (data.value("failed", 0) == 0) {
        nlohmann::json shown = nlohmann::json::object();
        shown["queued"] = data.value("queued", 0) > 0;
        for (const nlohmann::json& row : data.value("results", nlohmann::json::object())) {
            if (row.contains("message")) {
                shown["message"] = row["message"]; // waits for the settings
            }
        }
        return TicketWriteToast(id, shown);
    }
    return {SmatchetLocalization::T("toast.tracker", "Tracker"),
            SmatchetLocalization::Format("cmdpalette.ticket_partly_saved", "%s: some fields were not saved: %s",
                                         id.c_str(), data.value("failures", std::string()).c_str()),
            ToastType::Warning};
}

// Would be written as the text "null": null itself, or a number that JSON has no form for (a Lua 0/0).
bool DumpsAsNull(const nlohmann::json& v) {
    return v.is_null() || (v.is_number_float() && !std::isfinite(v.get<double>()));
}

CommandResult StartSetFields(IAppTicketMutations& app, const CommandContext& ctx, const LanePtr& lane,
                             const std::string& id, const nlohmann::json& fieldsMap) {
    // Every field is resolved before the latch and the first write: the lookup reads the focused pane's catalog, and
    // focus can move to another tracker during a round trip.
    std::vector<FieldsEntry> entries;
    entries.reserve(fieldsMap.size());
    bool anyKnown = false;
    for (const auto& kv : fieldsMap.items()) {
        FieldsEntry entry;
        entry.FieldId = kv.key();
        entry.Field = app.FindFieldSnapshotById(kv.key());
        entry.Value = kv.value().is_string() ? kv.value().get<std::string>() : kv.value().dump();
        anyKnown = anyKnown || entry.Field != nullptr;
        entries.push_back(std::move(entry));
    }
    const PendingActionTarget target = app.LatchPendingActionTarget();
    if (!IsConfirmedPane(ctx, target)) {
        return PaneChangedResult();
    }
    if (!anyKnown) {
        return RunSetFields(app, target, id, entries); // sends nothing: every entry fails here
    }
    if (LeavesUiThread(ctx) && ConfigManager::Load().ReadOnlyMode) {
        return CommandResult::Failure(ErrorCode::BackendError, kReadOnlyRefusal);
    }
    IAppTicketMutations* const appPtr = &app;
    const auto shared = std::make_shared<const std::vector<FieldsEntry>>(std::move(entries));
    BlockingCommand command;
    command.Name = "ticket.set_fields";
    command.Title = SmatchetLocalization::T("toast.tracker", "Tracker");
    command.Work = [appPtr, target, id, shared]() { return RunSetFields(*appPtr, target, id, *shared); };
    command.Describe = [id](const nlohmann::json& data) { return SetFieldsToast(id, data); };
    command.OnUnrun = [appPtr, target, id, shared]() {
        for (const FieldsEntry& entry : *shared) {
            if (entry.Field) {
                UnrunFieldEditJob job;
                job.Target = target;
                job.Field = entry.Field;
                job.Rows.push_back(UnrunFieldEditRow{id, {entry.Value}});
                appPtr->StashUnrunFieldEdits(std::move(job));
            }
        }
    };
    command.Lane = lane;
    command.Started["id"] = id;
    return RunOffUiThread(ctx, std::move(command));
}

static void RegisterSetFieldsCommand(CommandRegistry& reg, IAppTicketMutations& app, const LanePtr& lane) {
    Command c =
        MakeCommand("ticket.set_fields", "Update multiple fields on a ticket in one call.",
                    [&app, lane](const nlohmann::json& args, const CommandContext& ctx) {
                        const std::string id = args.value("id", std::string());
                        const nlohmann::json fieldsMap = args.value("fields", nlohmann::json::object());
                        if (!fieldsMap.is_object()) {
                            return CommandResult::Failure(ErrorCode::ValidationError,
                                                          "'fields' must be a JSON object of {fieldId: value}.");
                        }
                        for (const auto& kv : fieldsMap.items()) {
                            if (DumpsAsNull(kv.value())) {
                                return CommandResult::Failure(ErrorCode::ValidationError,
                                                              "The value for field '" + kv.key() +
                                                                  "' cannot be read. Nothing was written.");
                            }
                        }
                        if (ctx.DryRun) {
                            return CommandResult::Success({{"wouldDo", {{"ticket", id}, {"fields", fieldsMap}}}});
                        }
                        return StartSetFields(app, ctx, lane, id, fieldsMap);
                    });
    c.Description =
        "Writes each entry of `fields`. Returns {results:{fieldId:{ok, error, queued?, offlineId?}}, saved, "
        "queued, failed}, plus `failures` (text) when some failed. When no field was saved or queued the "
        "command fails and the same data is in error.details. On the UI thread (the command palette, a Lua "
        "ticket action) it returns {started:true, id} and shows the outcome as a toast.";
    c.Destructive = true;
    c.Idempotent = false;
    c.DryRunSupported = true;
    c.Params = {
        PString("id", "Ticket id.", true),
        {[] {
            ParamSpec p;
            p.Name = "fields";
            p.Type = ParamType::Json;
            p.Required = true;
            p.Description = "JSON object: {fieldId: value, ...}";
            return p;
        }()},
    };
    reg.Register(std::move(c));
}

// ticket.set_field_bulk — one field, one value, N tickets (docs/plans/bulk-edit-rows.md). SubmitFieldEditBatch may
// send tickets together, but every row is still saved or queued offline and audited exactly like ticket.set_field.
constexpr std::size_t kMaxBulkTickets = 500;

namespace bulk = smatchet::grid::bulk;

struct BulkCommandArgs {
    std::vector<std::string> Ids;
    std::string FieldId;
    std::vector<std::string> Picked;
    std::string ModeName = "replace";
    bulk::BulkMode Mode = bulk::BulkMode::Replace;
};

struct BulkCommandRow {
    std::string Id;
    std::vector<std::string> Values; ///< what this ticket gets written
    std::string From;                ///< the cached display value before the edit ("" when not cached)
    std::string Skip;                ///< non-empty: not sent, and why
    std::vector<std::string> Before; ///< the values that would put `From` back
    bool Restorable = false;         ///< `From` is known and can be written back
    std::string Base;                ///< revert only: the value the reverted job left (its conflict base)
    bool HasBase = false;
};

// Reads and validates the arguments. Returns "" on success, else the message for a validation error.
std::string ParseBulkArgs(const nlohmann::json& args, BulkCommandArgs& out) {
    const nlohmann::json idsJson = args.value("ids", nlohmann::json::array());
    if (!idsJson.is_array() || idsJson.empty()) {
        return "'ids' must be a non-empty JSON array of ticket ids.";
    }
    if (idsJson.size() > kMaxBulkTickets) {
        return "'ids' holds more than " + std::to_string(kMaxBulkTickets) + " tickets; split the call.";
    }
    for (const nlohmann::json& v : idsJson) {
        if (!v.is_string() || v.get<std::string>().empty()) {
            return "Every entry of 'ids' must be a non-empty string.";
        }
        if (std::find(out.Ids.begin(), out.Ids.end(), v.get<std::string>()) == out.Ids.end()) {
            out.Ids.push_back(v.get<std::string>());
        }
    }
    out.FieldId = args.value("field", std::string());
    const nlohmann::json valuesJson = args.value("values", nlohmann::json());
    if (valuesJson.is_array()) {
        for (const nlohmann::json& v : valuesJson) {
            if (DumpsAsNull(v) || v.is_structured()) {
                return "Every entry of 'values' must be a string, a number or a boolean.";
            }
            out.Picked.push_back(v.is_string() ? v.get<std::string>() : v.dump());
        }
    } else if (args.contains("value")) {
        out.Picked.push_back(args.value("value", std::string()));
    } else {
        return "Pass 'value' or a 'values' array.";
    }
    out.ModeName = args.value("mode", std::string("replace"));
    if (out.ModeName == "add") {
        out.Mode = bulk::BulkMode::Add;
    } else if (out.ModeName == "remove") {
        out.Mode = bulk::BulkMode::Remove;
    } else if (out.ModeName != "replace") {
        return "'mode' must be replace, add or remove.";
    }
    return std::string();
}

// The picked values as option ids (labels stay as typed).
std::vector<std::string> PickedIds(const TrackerField& field, bulk::BulkFieldKind kind, const BulkCommandArgs& a) {
    std::vector<std::string> ids;
    ids.reserve(a.Picked.size());
    for (const std::string& p : a.Picked) {
        ids.push_back(kind == bulk::BulkFieldKind::Labels ? p : TrackerFieldValueUtils::ResolveOptionId(field, p));
    }
    return ids;
}

// Plans one row from its cached ticket (null: not cached): the before-value for the diff and, for add / remove, the
// merged set this ticket gets. A row whose current value is unknown or cannot be merged is skipped with its reason.
BulkCommandRow PlanBulkRow(const TrackerField& field, bulk::BulkFieldKind kind, const BulkCommandArgs& a,
                           const std::vector<std::string>& pickedIds, const std::string& id,
                           const CachedTicket* ticket) {
    BulkCommandRow row;
    row.Id = id;
    // A sync fetches the view's columns only, so a field the view does not show is absent from the ticket: unknown,
    // which is not the same as empty. Merging into an assumed empty set would replace the real values (#3083).
    const bool loaded = ticket != nullptr && ticket->fieldValues.count(a.FieldId) != 0;
    row.From = loaded ? ticket->GetFieldValue(a.FieldId) : std::string();
    const std::vector<std::string> before =
        loaded ? bulk::BeforeValuesFor(field, kind, row.From) : std::vector<std::string>();
    // A blank value is put back by clearing; anything else only when the editor can write what is shown. Rich text
    // never: the ticket shows it flattened, so writing that back would lose its formatting.
    row.Restorable = loaded && !TrackerFieldPayloadPure::FieldUsesAdfDocument(field) &&
                     (row.From.empty() || smatchet::grid::paste::CanRestore(field, row.From));
    if (row.Restorable) {
        row.Before = kind == bulk::BulkFieldKind::Unsupported ? std::vector<std::string>{row.From} : before;
    }
    if (a.Mode == bulk::BulkMode::Replace) {
        row.Values = a.Picked;
    } else if (ticket == nullptr) {
        row.Skip = "not in the cached tickets, so add / remove has no current value to merge with";
    } else if (!loaded) {
        row.Skip = "the current view does not load this field, so add / remove has no current value to merge with; add "
                   "the column to the view and sync";
    } else if (kind == bulk::BulkFieldKind::MultiChoice && !bulk::AllEntriesResolve(field, before)) {
        row.Skip = "current value is not in the option list, so it cannot be merged";
    } else {
        row.Values = bulk::NewValuesForRow(kind, a.Mode, before, pickedIds);
    }
    // Writing what the ticket already holds is N tracker updates, audit entries and notifications for nothing.
    if (row.Skip.empty() && loaded && kind != bulk::BulkFieldKind::Unsupported &&
        bulk::IsRowUnchanged(kind, before, bulk::NewValuesForRow(kind, a.Mode, before, pickedIds))) {
        row.Skip = "already has this value";
    }
    return row;
}

// Plans every row from the target pane's cached tickets (memory only).
std::vector<BulkCommandRow> PlanBulkRows(IAppTicketMutations& app, const PendingActionTarget& target,
                                         const TrackerField& field, const BulkCommandArgs& a) {
    const bulk::BulkFieldKind kind = bulk::ClassifyBulkField(field);
    // SMATCHET_DEVIATION(rule=duplication; reason=command plans via IAppTicketMutations while the grid plans via AppController and the pane target; owner=grid-engine; revisit=2027-05-15)
    const std::shared_ptr<const std::vector<CachedTicket>> snap = app.TicketsSnapshotForScript(target);
    std::unordered_map<std::string, const CachedTicket*> byId;
    if (snap) {
        byId.reserve(snap->size());
        for (const CachedTicket& t : *snap) {
            byId.emplace(t.id, &t);
        }
    }
    const std::vector<std::string> pickedIds = PickedIds(field, kind, a);
    std::vector<BulkCommandRow> rows;
    rows.reserve(a.Ids.size());
    for (const std::string& id : a.Ids) {
        const auto it = byId.find(id);
        rows.push_back(PlanBulkRow(field, kind, a, pickedIds, id, it != byId.end() ? it->second : nullptr));
    }
    return rows;
}

// Copies ticket `id` as the target's pane has it now, with the edits its grid does not show yet. False when that pane
// no longer holds it.
bool TicketNow(const IAppTicketMutations& app, const PendingActionTarget& target, const std::string& id,
               CachedTicket& out) {
    const std::shared_ptr<const std::vector<CachedTicket>> snap = app.TicketsSnapshotForTarget(target);
    if (!snap) {
        return false;
    }
    const auto it =
        std::find_if(snap->begin(), snap->end(), [&id](const CachedTicket& ticket) { return ticket.id == id; });
    if (it == snap->end()) {
        return false;
    }
    out = *it;
    app.AddUnappliedFieldEdits(target, out);
    return true;
}

// Plans a row again right before it is written.
using RefreshRowFn = std::function<BulkCommandRow(const BulkCommandRow&)>;

// `refresh`, or one that keeps the plan when `target`'s rows are hidden from the caller: planning them again would put
// a value the caller may not see into the write and its result. Asked once, as the command starts: a job started
// before the settings named another user goes on with its own rows, and at a quit they are queued, not skipped.
RefreshRowFn RefreshUnlessHidden(const IAppTicketMutations& app, const PendingActionTarget& target,
                                 RefreshRowFn refresh) {
    if (!app.RowsHiddenFromScript(target)) {
        return refresh;
    }
    return [](const BulkCommandRow& planned) { return planned; };
}

// Plans a row again from the ticket as it is now. The job may have waited or run for minutes since it was planned, and
// an add / remove writes the whole set: a label a sync brought in meanwhile must be part of the merge (#3104). A row
// skipped as unchanged is written after all when an earlier write changed the ticket. A ticket that left the pane
// meanwhile keeps its plan.
BulkCommandRow RefreshBulkRow(const IAppTicketMutations& app, const PendingActionTarget& target,
                              const TrackerField& field, const BulkCommandArgs& a, const BulkCommandRow& planned) {
    CachedTicket ticket;
    if (!TicketNow(app, target, planned.Id, ticket)) {
        return planned;
    }
    const bulk::BulkFieldKind kind = bulk::ClassifyBulkField(field);
    return PlanBulkRow(field, kind, a, PickedIds(field, kind, a), planned.Id, &ticket);
}

nlohmann::json BulkDryRunData(const BulkCommandArgs& a, const std::vector<BulkCommandRow>& rows) {
    nlohmann::json would = nlohmann::json::array();
    for (const BulkCommandRow& row : rows) {
        nlohmann::json entry = {{"id", row.Id}, {"from", row.From}, {"to", row.Values}};
        if (!row.Skip.empty()) {
            entry["skip"] = row.Skip;
        }
        would.push_back(std::move(entry));
    }
    return {{"wouldDo", {{"field", a.FieldId}, {"mode", a.ModeName}, {"rows", would}}}};
}

struct BulkRunTotals {
    nlohmann::json Rows = nlohmann::json::array();
    bulk::BulkSummary Summary;
    std::vector<BulkJobRow> Written; ///< the rows saved or queued, for ticket.revert_bulk
};

BulkJobRow WrittenRow(const BulkCommandRow& row, const PendingActionSubmitResult& result) {
    BulkJobRow written;
    written.Id = row.Id;
    written.Before = row.Before;
    written.BeforeDisplay = row.From;
    written.After = row.Values;
    written.Wrote = result.AppliedDisplay;
    written.HasWrote = result.HasAppliedDisplay;
    written.Restorable = row.Restorable;
    return written;
}

// Writes the rows of one job and keeps their results by row index.
class BulkRowSender {
  public:
    BulkRowSender(IAppTicketMutations& app, const PendingActionTarget& target, const TrackerField& field,
                  std::vector<BulkCommandRow>& rows)
        : app_(app), target_(target), field_(field), rows_(rows), results_(rows.size()) {}

    // Plans each row again (`refresh`) and writes it. Neighbours that get the same values go out together.
    std::vector<PendingActionSubmitResult> Run(const RefreshRowFn& refresh) {
        for (std::size_t i = 0; i < rows_.size(); ++i) {
            BulkCommandRow row = refresh(rows_[i]);
            if (!group_.empty() && row.Skip.empty() && (row.HasBase || rows_[group_.front()].Values != row.Values)) {
                Flush();
                row = refresh(rows_[i]); // that request took a while
            }
            rows_[i] = std::move(row);
            if (!rows_[i].Skip.empty()) {
                continue; // writes nothing, so it does not split a group
            }
            if (rows_[i].HasBase) {
                SendWithBase(i);
                continue;
            }
            group_.push_back(i);
            ids_.push_back(rows_[i].Id);
            if (group_.size() >= GroupLimit()) {
                Flush();
            }
        }
        Flush();
        return std::move(results_);
    }

  private:
    // What one request takes, so that no row is planned long before it is sent (#3104). At most 1: no bulk request.
    std::size_t GroupLimit() const {
        return app_.FieldEditBulkChunkSize(target_, field_, rows_[group_.front()].Values);
    }

    void Store(std::size_t i, PendingActionSubmitResult&& result) {
        trackerLost_ = trackerLost_ || result.QueuedAfterNetworkFailure;
        results_[i] = std::move(result);
    }

    // After a send failed on the network the rest of the job is queued untried: every further try would wait out the
    // HTTP retry window.
    bool TrackerLost() const { return trackerLost_ && !app_.IsShuttingDown(); }

    PendingActionTarget OfflineTarget() const {
        PendingActionTarget offline = target_;
        offline.Connectivity = TrackerConnectivityState::TransportDown;
        return offline;
    }

    void Flush() {
        if (group_.empty()) {
            return;
        }
        const std::vector<std::string>& values = rows_[group_.front()].Values;
        if (TrackerLost()) {
            const PendingActionTarget offline = OfflineTarget();
            for (const std::size_t i : group_) {
                Store(i, app_.SubmitFieldEditOrQueue(offline, rows_[i].Id, field_, values));
            }
        } else if (GroupLimit() <= 1) {
            for (const std::size_t i : group_) {
                Store(i, SendFieldEdit(app_, target_, rows_[i].Id, field_, values));
            }
        } else {
            app_.SubmitFieldEditBatch(
                target_, field_, values, ids_,
                [this](std::size_t k, PendingActionSubmitResult&& result) { Store(group_.at(k), std::move(result)); });
        }
        group_.clear();
        ids_.clear();
    }

    // A revert writes against the value the reverted job left. The connectivity and the quit are read as in
    // SendFieldEdit.
    void SendWithBase(std::size_t i) {
        PendingActionTarget rowTarget = TrackerLost() ? OfflineTarget() : target_;
        if (!TrackerLost()) {
            rowTarget.Connectivity = app_.GetLastTrackerConnectivityState();
        }
        const BulkCommandRow& row = rows_[i];
        Store(i, app_.SubmitFieldEditWithBase(rowTarget, row.Id, field_, row.Values, row.Base, app_.IsShuttingDown()));
    }

    IAppTicketMutations& app_;
    const PendingActionTarget& target_;
    const TrackerField& field_;
    std::vector<BulkCommandRow>& rows_;
    std::vector<PendingActionSubmitResult> results_; ///< by row index
    std::vector<std::size_t> group_;                 ///< the rows that go out next, together
    std::vector<std::string> ids_;                   ///< their issues
    bool trackerLost_ = false;                       ///< a send of this job failed on the network
};

BulkRunTotals RunBulkRows(IAppTicketMutations& app, const PendingActionTarget& target, const TrackerField& field,
                          std::vector<BulkCommandRow> rows, const RefreshRowFn& refresh) {
    BulkRunTotals t;
    const std::vector<PendingActionSubmitResult> results = BulkRowSender(app, target, field, rows).Run(refresh);
    for (std::size_t i = 0; i < rows.size(); ++i) {
        const BulkCommandRow& row = rows[i];
        const PendingActionSubmitResult& r = results[i];
        nlohmann::json entry = {{"id", row.Id}};
        if (!row.Skip.empty()) {
            entry["state"] = "skipped";
            entry["message"] = row.Skip;
            ++t.Summary.Skipped;
        } else if (r.K == PendingActionSubmitResult::Kind::Failed) {
            entry["state"] = r.Unconfirmed ? "unconfirmed" : "failed";
            entry["message"] = PendingActionError(r);
            ++(r.Unconfirmed ? t.Summary.Unconfirmed : t.Summary.Failed);
        } else {
            t.Written.push_back(WrittenRow(row, r));
            if (r.K == PendingActionSubmitResult::Kind::Queued) {
                entry["state"] = "queued";
                entry["offlineId"] = r.QueueId;
                if (const char* const held = HeldMessage(r.HeldForAccount, r.HeldForSite)) {
                    entry["message"] = held;
                }
                ++t.Summary.Queued;
            } else {
                entry["state"] = "saved";
                ++t.Summary.Saved;
            }
        }
        t.Rows.push_back(std::move(entry));
    }
    LOG_INFO("ticket bulk edit: field=%s saved=%d queued=%d failed=%d unconfirmed=%d skipped=%d", field.Id.c_str(),
             t.Summary.Saved, t.Summary.Queued, t.Summary.Failed, t.Summary.Unconfirmed, t.Summary.Skipped);
    return t;
}

nlohmann::json BulkResultData(const BulkRunTotals& t) {
    return {{"rows", t.Rows},
            {"saved", t.Summary.Saved},
            {"queued", t.Summary.Queued},
            {"failed", t.Summary.Failed},
            {"unconfirmed", t.Summary.Unconfirmed},
            {"skipped", t.Summary.Skipped}};
}

bulk::BulkSummary BulkSummaryFromData(const nlohmann::json& data) {
    bulk::BulkSummary summary;
    summary.Saved = data.value("saved", 0);
    summary.Queued = data.value("queued", 0);
    summary.Failed = data.value("failed", 0);
    summary.Unconfirmed = data.value("unconfirmed", 0);
    summary.Skipped = data.value("skipped", 0);
    return summary;
}

OutcomeToast BulkTotalsToast(const TrackerField& field, const nlohmann::json& data) {
    const bulk::BulkSummary summary = BulkSummaryFromData(data);
    const std::string name = field.Name.empty() ? field.Id : field.Name;
    // The caller of a background job never sees its result, so the toast carries the id ticket.revert_bulk takes.
    std::string message = bulk::BulkSummaryText(summary);
    const std::uint64_t jobId = data.value("jobId", std::uint64_t{0});
    if (jobId != 0) {
        message += '\n';
        message += SmatchetLocalization::Format("grid.bulk.job_id", "Job id: %s", std::to_string(jobId).c_str());
    }
    return {SmatchetLocalization::Format("grid.bulk.done_title", "Bulk edit: %s", name.c_str()), message,
            bulk::BulkSummaryToastType(summary)};
}

// The rows of a bulk job whose task the quit destroyed before it ran, for the shutdown to queue (#2700). A row
// planning skipped is not an edit, so it is left out.
UnrunFieldEditJob UnrunBulkJob(const PendingActionTarget& target, const std::shared_ptr<const TrackerField>& field,
                               const std::vector<BulkCommandRow>& rows) {
    UnrunFieldEditJob job;
    job.Target = target;
    job.Field = field;
    for (const BulkCommandRow& row : rows) {
        if (row.Skip.empty()) {
            job.Rows.push_back(UnrunFieldEditRow{row.Id, row.Values});
        }
    }
    return job;
}

using BulkWrittenFn = std::function<void(const std::vector<BulkJobRow>&)>;

// A planned bulk job, ticket.set_field_bulk or ticket.revert_bulk. Everything by value, so the worker reads no state
// of the dispatching thread.
struct BulkRun {
    std::string Name; ///< the command id
    PendingActionTarget Target;
    std::shared_ptr<const TrackerField> Field; ///< never null
    std::vector<BulkCommandRow> Rows;
    RefreshRowFn Refresh;
    std::shared_ptr<BulkJobLog> Jobs;
    BulkWrittenFn OnWritten; ///< optional: hears which rows were saved or queued, on the thread that ran them
};

CommandResult RunBulk(IAppTicketMutations& app, const BulkRun& run, std::uint64_t jobId) {
    BulkRunTotals totals = RunBulkRows(app, run.Target, *run.Field, run.Rows, run.Refresh);
    nlohmann::json data = BulkResultData(totals);
    if (run.OnWritten) {
        run.OnWritten(totals.Written);
    }
    if (run.Jobs->Finish(jobId, std::move(totals.Written))) {
        data["jobId"] = jobId; // nothing kept: no id that ticket.revert_bulk would not find
    }
    return CommandResult::Success(std::move(data));
}

// Runs the rows here, or on a worker when dispatched on the UI thread (RunOffUiThread), as a job ticket.revert_bulk can
// take back. If the app starts quitting before the worker runs the task, every row goes to the shutdown, which queues
// them offline once the workers are joined (#2700, Pillar 6), instead of dropping them unseen.
CommandResult StartBulk(IAppTicketMutations& app, const CommandContext& ctx, const LanePtr& lane, BulkRun planned) {
    if (!ctx.Threading) {
        // A context without the threading facet cannot say which thread it is on, and N tracker round-trips on the UI
        // thread would freeze the frame (Pillar 2): refuse instead of guessing.
        return CommandResult::Failure(ErrorCode::HandlerError,
                                      "A bulk edit needs a threading context (palette, CLI, MCP or Lua).");
    }
    IAppTicketMutations* const appPtr = &app;
    const auto run = std::make_shared<const BulkRun>(std::move(planned));
    const std::uint64_t jobId = run->Jobs->Open(run->Target.BackendKey, run->Target.QueuedAccount, run->Field->Id);
    BlockingCommand command;
    command.Name = run->Name;
    command.Title =
        SmatchetLocalization::Format("grid.bulk.done_title", "Bulk edit: %s",
                                     (run->Field->Name.empty() ? run->Field->Id : run->Field->Name).c_str());
    command.Work = [appPtr, run, jobId]() { return RunBulk(*appPtr, *run, jobId); };
    command.Describe = [run](const nlohmann::json& data) { return BulkTotalsToast(*run->Field, data); };
    command.Lane = lane; // after the writes started before it, whose result the rows are planned on
    command.OnUnrun = [appPtr, run, jobId]() {
        run->Jobs->Finish(jobId, std::vector<BulkJobRow>()); // nothing written: nothing to revert
        UnrunFieldEditJob job = UnrunBulkJob(run->Target, run->Field, run->Rows);
        job.Replan = [run]() {
            std::vector<BulkCommandRow> now;
            now.reserve(run->Rows.size());
            std::transform(run->Rows.begin(), run->Rows.end(), std::back_inserter(now), run->Refresh);
            const auto skipped =
                std::count_if(now.begin(), now.end(), [](const BulkCommandRow& row) { return !row.Skip.empty(); });
            if (skipped > 0) { // no toast or result can say it any more
                LOG_WARN("%s: %lld row(s) skipped at quit, not queued", run->Name.c_str(),
                         static_cast<long long>(skipped));
            }
            return UnrunBulkJob(run->Target, run->Field, now).Rows;
        };
        appPtr->StashUnrunFieldEdits(std::move(job));
    };
    command.Started["rowCount"] = static_cast<int>(run->Rows.size());
    command.Started["field"] = run->Field->Id;
    command.Started["jobId"] = jobId;
    CommandResult result = RunOffUiThread(ctx, std::move(command));
    if (!result.Ok) {
        run->Jobs->Finish(jobId, std::vector<BulkJobRow>()); // it could not start
    }
    return result;
}

// Checks the `mode` / `values` pair against the field before any row is planned: add / remove needs a multi-value
// field and at least one value, and every picked option of a closed list must exist. Empty string = valid.
std::string ValidateBulkMode(const TrackerField& field, const BulkCommandArgs& a) {
    if (a.Mode == bulk::BulkMode::Replace) {
        return std::string();
    }
    const bulk::BulkFieldKind kind = bulk::ClassifyBulkField(field);
    if (!bulk::IsMultiValueKind(kind)) {
        return "'mode' add / remove needs a multi-value field (labels, components, multi-select); '" + a.FieldId +
               "' holds one value.";
    }
    if (a.Picked.empty()) {
        return "'mode' add / remove needs at least one value in 'values'.";
    }
    if (kind == bulk::BulkFieldKind::MultiChoice) {
        std::vector<std::string> pickedIds;
        for (const std::string& p : a.Picked) {
            pickedIds.push_back(TrackerFieldValueUtils::ResolveOptionId(field, p));
        }
        if (!bulk::AllEntriesResolve(field, pickedIds)) {
            return "A value of 'values' is not in the option list of '" + a.FieldId +
                   "'. Check the spelling, or load the field's options first.";
        }
    }
    return std::string();
}

static void RegisterSetFieldBulkCommand(CommandRegistry& reg, IAppTicketMutations& app, const LanePtr& lane,
                                        const std::shared_ptr<BulkJobLog>& jobs) {
    Command c =
        MakeCommand("ticket.set_field_bulk", "Set one field to the same value on several tickets.",
                    [&app, lane, jobs](const nlohmann::json& args, const CommandContext& ctx) {
                        BulkCommandArgs a;
                        const std::string argError = ParseBulkArgs(args, a);
                        if (!argError.empty()) {
                            return CommandResult::Failure(ErrorCode::ValidationError, argError);
                        }
                        // Held for the whole handler: the rows below read this field across many tracker round-trips,
                        // and the handle keeps its catalog generation alive while a worker replaces the catalog.
                        const std::shared_ptr<const TrackerField> fieldMeta = app.FindFieldSnapshotById(a.FieldId);
                        if (!fieldMeta) {
                            return FieldNotFoundResult(app, ctx, "Field '" + a.FieldId + "' not found in catalog.");
                        }
                        const std::string modeError = ValidateBulkMode(*fieldMeta, a);
                        if (!modeError.empty()) {
                            return CommandResult::Failure(ErrorCode::ValidationError, modeError);
                        }
                        // One latch for the whole call, taken right before planning (which reads the active tickets):
                        // every row is written to that pane's tracker even if focus moves while a background run is in
                        // flight.
                        const PendingActionTarget target = app.LatchPendingActionTarget();
                        if (!IsConfirmedPane(ctx, target)) {
                            return PaneChangedResult();
                        }
                        std::vector<BulkCommandRow> rows = PlanBulkRows(app, target, *fieldMeta, a);
                        if (ctx.DryRun) {
                            return CommandResult::Success(BulkDryRunData(a, rows));
                        }
                        IAppTicketMutations* const appPtr = &app;
                        BulkRun run;
                        run.Name = "ticket.set_field_bulk";
                        run.Target = target;
                        run.Field = fieldMeta;
                        run.Rows = std::move(rows);
                        run.Refresh = RefreshUnlessHidden(
                            app, target, [appPtr, target, fieldMeta, a](const BulkCommandRow& planned) {
                                return RefreshBulkRow(*appPtr, target, *fieldMeta, a, planned);
                            });
                        run.Jobs = jobs;
                        return StartBulk(app, ctx, lane, std::move(run));
                    });
    c.Destructive = true;
    c.Idempotent = false;
    c.DryRunSupported = true;
    c.Description =
        "Writes `field` on every ticket in `ids` (each is saved, or queued offline, and audited like ticket.set_field; "
        "on Linear up to 50 tickets, and on Jira Cloud up to 200, go out in one request). `mode` add / remove merges "
        "`values` into the current set of a "
        "multi-value field (labels, components, multi-select); replace (default) writes `value` / `values` as is. "
        "Returns {rows:[{id, state: saved|queued|failed|unconfirmed|skipped, message?, offlineId?}], saved, "
        "queued, failed, unconfirmed, skipped, jobId (when a row was written)}; an unconfirmed ticket was sent but the "
        "tracker's answer is missing: check it after the next sync (ticket.revert_bulk does not cover it); when "
        "dispatched on the UI thread (the command palette, a Lua "
        "ticket action) it returns "
        "{started:true, rowCount:N, jobId} at once, saves in the background and shows the totals as a toast. If the "
        "app "
        "starts closing before or during the job, the rows not sent yet are queued offline without a request and "
        "sent on the next start. --dry-run returns {wouldDo:{rows:[{id, from, to, skip?}]}}. Example: "
        "ticket.set_field_bulk --ids='[\"PROJ-1\",\"PROJ-2\"]' --field=assignee --value=<accountId> --yes";
    c.Params = {
        {[] {
            ParamSpec p;
            p.Name = "ids";
            p.Type = ParamType::Json;
            p.JsonArray = true;
            p.Required = true;
            p.Description = "JSON array of ticket ids, e.g. [\"PROJ-1\",\"PROJ-2\"] (at most 500).";
            return p;
        }()},
        PString("field", "Field id (e.g. 'assignee', 'priority', 'labels').", true),
        PString("value", "New value (raw string, as ticket.set_field takes it). Use 'values' for several."),
        {[] {
            ParamSpec p;
            p.Name = "values";
            p.Type = ParamType::Json;
            p.JsonArray = true;
            p.Description = "JSON array of values for a multi-value field, e.g. [\"ui\",\"backend\"].";
            return p;
        }()},
        {[] {
            ParamSpec p;
            p.Name = "mode";
            p.Type = ParamType::String;
            p.Default = std::make_shared<nlohmann::json>("replace");
            p.Enum = {"replace", "add", "remove"};
            p.Description = "replace (default), or add / remove for a multi-value field.";
            return p;
        }()},
    };
    reg.Register(std::move(c));
}

// `shown` is the same value as `other`. A multi value is compared as a set: a tracker may return its own order.
bool SameShownValue(const TrackerField& field, const std::string& shown, const std::string& other) {
    const bulk::BulkFieldKind kind = bulk::ClassifyBulkField(field);
    if (bulk::IsMultiValueKind(kind)) {
        return bulk::IsRowUnchanged(kind, bulk::BeforeValuesFor(field, kind, shown),
                                    bulk::BeforeValuesFor(field, kind, other));
    }
    return OfflineFieldConflictPolicy::SameFieldValue(shown, other);
}

// The row that puts one row of a job back: its previous value, written against the value the job left. A row whose
// previous value is unknown, that is not loaded (null `ticket`, so a later change would go unseen), or that shows
// something else by now, is skipped with its reason.
BulkCommandRow PlanRevertRow(const TrackerField& field, const BulkJobRow& written, const CachedTicket* ticket) {
    BulkCommandRow row;
    row.Id = written.Id;
    row.From = ticket != nullptr ? ticket->GetFieldValue(field.Id) : written.Wrote;
    if (!written.Restorable) {
        row.Skip = "its previous value is unknown or cannot be written back";
    } else if (ticket == nullptr) {
        row.Skip = "not loaded in the focused view, so a later change could not be seen";
    } else if (written.HasWrote && !SameShownValue(field, row.From, written.Wrote) &&
               !SameShownValue(field, row.From, written.BeforeDisplay)) {
        // Still showing the previous value is not a change: the job's own edit may be waiting in the queue.
        row.Skip = "changed since the job wrote it, or the tracker now shows it in another form";
    } else {
        row.Values = written.Before;
        row.Before = written.After;
        row.Restorable = written.HasWrote;
        row.From = written.HasWrote ? written.Wrote : row.From;
        row.HasBase = written.HasWrote;
        row.Base = written.Wrote;
    }
    return row;
}

std::vector<BulkCommandRow> PlanRevertRows(const IAppTicketMutations& app, const PendingActionTarget& target,
                                           const TrackerField& field, const BulkJobRecord& job) {
    const std::shared_ptr<const std::vector<CachedTicket>> snap = app.TicketsSnapshotForScript(target);
    std::unordered_map<std::string, const CachedTicket*> byId;
    if (snap) {
        for (const CachedTicket& t : *snap) {
            byId.emplace(t.id, &t);
        }
    }
    std::vector<BulkCommandRow> rows;
    rows.reserve(job.Rows.size());
    for (const BulkJobRow& written : job.Rows) {
        const auto it = byId.find(written.Id);
        rows.push_back(PlanRevertRow(field, written, it != byId.end() ? it->second : nullptr));
    }
    return rows;
}

// Plans a revert's row again right before it is written: the job may have waited behind another write to the same
// ticket, and putting the old value back over that write would lose it unseen. A ticket that left the pane meanwhile
// is skipped like any that is not loaded, and stays revertible.
BulkCommandRow RefreshRevertRow(const IAppTicketMutations& app, const PendingActionTarget& target,
                                const TrackerField& field, const BulkJobRecord& job, const BulkCommandRow& planned) {
    const auto written = std::find_if(job.Rows.begin(), job.Rows.end(),
                                      [&planned](const BulkJobRow& row) { return row.Id == planned.Id; });
    CachedTicket ticket;
    if (written == job.Rows.end()) {
        return planned;
    }
    return PlanRevertRow(field, *written, TicketNow(app, target, planned.Id, ticket) ? &ticket : nullptr);
}

static void RegisterRevertBulkCommand(CommandRegistry& reg, IAppTicketMutations& app, const LanePtr& lane,
                                      const std::shared_ptr<BulkJobLog>& jobs) {
    Command c = MakeCommand(
        "ticket.revert_bulk", "Put back the values a bulk edit replaced.",
        [&app, lane, jobs](const nlohmann::json& args, const CommandContext& ctx) {
            const std::uint64_t jobId = static_cast<std::uint64_t>(std::max(0LL, args.value("jobId", 0LL)));
            BulkJobRecord job;
            const BulkJobLog::Lookup found = jobs->Read(jobId, job);
            if (found == BulkJobLog::Lookup::Running) {
                return CommandResult::Failure(ErrorCode::ValidationError, "That bulk edit is still running.");
            }
            if (found == BulkJobLog::Lookup::Unknown) {
                return CommandResult::Failure(ErrorCode::NotFound, "No bulk edit with that jobId to revert.",
                                              "Only the newest jobs of this run are kept, and each reverts once.");
            }
            const std::shared_ptr<const TrackerField> fieldMeta = app.FindFieldSnapshotById(job.FieldId);
            if (!fieldMeta) {
                return FieldNotFoundResult(app, ctx, "Field '" + job.FieldId + "' not found in catalog.");
            }
            const PendingActionTarget target = app.LatchPendingActionTarget();
            if (!IsConfirmedPane(ctx, target)) {
                return PaneChangedResult();
            }
            const TrackerConfig cfg = ConfigManager::Load();
            if (target.BackendKey != job.BackendKey &&
                !smatchet::cache_keys::IsSameLinearSiteIdentified(cfg, job.BackendKey, target.BackendKey)) {
                return CommandResult::Failure(ErrorCode::ValidationError,
                                              "That bulk edit ran on another tracker than the focused pane shows.",
                                              "Focus a pane on that tracker, then run it again.");
            }
            if (!smatchet::cache_keys::SameQueuedAccount(
                    cfg, target.QueuedAccount, job.Account)) { // two Linear workspaces can have the same issue keys
                return CommandResult::Failure(ErrorCode::ValidationError,
                                              "That bulk edit was made with another account of this tracker.",
                                              "Switch back to that account in Preferences, then run it again.");
            }
            if (ctx.DryRun) {
                BulkCommandArgs a;
                a.FieldId = job.FieldId;
                a.ModeName = "revert";
                return CommandResult::Success(BulkDryRunData(a, PlanRevertRows(app, target, *fieldMeta, job)));
            }
            if (!jobs->Claim(jobId, job)) {
                return CommandResult::Failure(ErrorCode::NotFound, "That bulk edit was reverted already.");
            }
            IAppTicketMutations* const appPtr = &app;
            const auto reverted = std::make_shared<const BulkJobRecord>(job);
            BulkRun run;
            run.Name = "ticket.revert_bulk";
            run.Target = target;
            run.Field = fieldMeta;
            run.Rows = PlanRevertRows(app, target, *fieldMeta, job);
            run.Refresh =
                RefreshUnlessHidden(app, target, [appPtr, target, fieldMeta, reverted](const BulkCommandRow& planned) {
                    return RefreshRevertRow(*appPtr, target, *fieldMeta, *reverted, planned);
                });
            run.Jobs = jobs;
            // Rows the revert cannot write (refused, failed or skipped) stay revertible under the same jobId.
            run.OnWritten = [jobs, reverted](const std::vector<BulkJobRow>& written) {
                jobs->RestoreUnwritten(*reverted, written);
            };
            CommandResult result = StartBulk(app, ctx, lane, std::move(run));
            if (!result.Ok) {
                jobs->Restore(std::move(job)); // nothing ran: it can be reverted again
            }
            return result;
        });
    c.Destructive = true;
    c.Idempotent = false;
    c.DryRunSupported = true;
    c.Description =
        "Writes back the values that the ticket.set_field_bulk job `jobId` replaced (add / remove jobs get their "
        "previous set back). Rows whose previous value is unknown (rich text included), that are not loaded, or that "
        "changed since, are skipped with a reason. Rows not written stay under `jobId` to revert again. "
        "Returns the same shape as ticket.set_field_bulk, with a new jobId when it wrote a row, so a revert can be "
        "reverted. Jobs are "
        "kept in memory: the newest 50 of this run. --dry-run returns {wouldDo:{rows}}. "
        "Example: ticket.revert_bulk --jobId=3 --yes";
    c.Params = {
        {[] {
            ParamSpec p;
            p.Name = "jobId";
            p.Type = ParamType::Int;
            p.Required = true;
            p.Description = "The jobId ticket.set_field_bulk returned.";
            return p;
        }()},
    };
    reg.Register(std::move(c));
}

// The outcome of an offline-queue create: the queue row id (> 0), or 0 and why.
struct QueuedCreateOutcome {
    std::int64_t QueueId = 0;
    std::string Refusal;
};

// `backendKey` is the cache namespace latched where the user acted; empty means the focused pane's, read at insert.
QueuedCreateOutcome QueueCreate(IAppTicketMutations& app, const IssueDraft& draft, const std::string& backendKey) {
    QueuedCreateOutcome out;
    out.QueueId = app.QueueCreateOffline(draft, backendKey, out.Refusal);
    if (out.QueueId > 0) {
        LOG_INFO("ticket.create: queued offline create id=%lld project=%s namespace=%s",
                 static_cast<long long>(out.QueueId), draft.ProjectKey.c_str(),
                 backendKey.empty() ? "(focused at insert)" : backendKey.c_str());
    } else {
        LOG_WARN("ticket.create: the offline queue refused the create for project=%s namespace=%s: %s",
                 draft.ProjectKey.c_str(), backendKey.empty() ? "(focused at insert)" : backendKey.c_str(),
                 out.Refusal.empty() ? "(no reason given)" : out.Refusal.c_str());
    }
    return out;
}

std::string QueueRefusalText(const QueuedCreateOutcome& q) {
    return q.Refusal.empty() ? std::string("Failed to queue offline create.") : q.Refusal;
}

CommandResult QueuedCreateResult(const QueuedCreateOutcome& q) {
    if (q.QueueId <= 0) {
        return CommandResult::Failure(ErrorCode::HandlerError, QueueRefusalText(q));
    }
    return CommandResult::Success({{"queued", true}, {"offlineId", static_cast<long long>(q.QueueId)}});
}

// Waits for the live create. A create that never started (the app quit, or no worker could) sent nothing: it goes to
// the offline queue here, under the namespace latched at dispatch. One whose worker threw breaks its promise instead:
// it may have reached the tracker, so it is reported, never resent. Never throws.
IssueCreateResult WaitCreateResult(IAppTicketMutations& app, const std::shared_future<IssueCreateResult>& fut,
                                   const IssueDraft& draft, const std::string& backendKey) {
    IssueCreateResult r;
    try {
        r = fut.get();
    } catch (const std::exception& e) {
        LOG_WARN("ticket.create: the create for project=%s was abandoned before it finished: %s",
                 draft.ProjectKey.c_str(), e.what());
        r = IssueCreateResult();
        r.Error = "the create was abandoned before it finished.";
        r.ReplayMayDuplicate = true;
    }
    if (r.NotStarted) {
        const QueuedCreateOutcome q = QueueCreate(app, draft, backendKey);
        r.QueuedOfflineId = q.QueueId;
        if (q.QueueId <= 0) {
            r.Error += " " + QueueRefusalText(q);
        }
    }
    if (r.Ok) {
        LOG_INFO("ticket.create: created %s in project=%s", r.IssueKey.c_str(), draft.ProjectKey.c_str());
    } else if (r.QueuedOfflineId > 0) {
        LOG_INFO("ticket.create: the create for project=%s waits in the offline queue, id=%lld",
                 draft.ProjectKey.c_str(), static_cast<long long>(r.QueuedOfflineId));
    } else {
        LOG_WARN("ticket.create: the create failed for project=%s: %s", draft.ProjectKey.c_str(), r.Error.c_str());
    }
    return r;
}

bool HasSettled(const std::shared_future<IssueCreateResult>& fut) {
    return fut.valid() && fut.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
}

// True when the create's own task never ran, so nothing was sent. One that has settled with an error did run.
bool NeverStarted(const std::shared_future<IssueCreateResult>& fut) {
    if (!HasSettled(fut)) {
        return false;
    }
    try {
        return fut.get().NotStarted;
    } catch (const std::exception& e) {
        LOG_DEBUG("ticket.create: the create settled with an error: %s", e.what());
        return false; // WaitCreateResult reports it
    }
}

// True when the create has settled already with an answer for the caller: refused up front. A create that never started
// has settled too, but still has to be queued, which is the worker's (or the shutdown's) to do.
bool SettledUpFront(const std::shared_future<IssueCreateResult>& fut) { return HasSettled(fut) && !NeverStarted(fut); }

CommandResult LiveCreateResult(const IssueCreateResult& r) {
    if (r.Ok) {
        return CommandResult::Success({{"ok", true}, {"issueKey", r.IssueKey}});
    }
    if (r.QueuedOfflineId > 0) {
        QueuedCreateOutcome q;
        q.QueueId = r.QueuedOfflineId;
        CommandResult queued = QueuedCreateResult(q);
        if (const char* const held = HeldMessage(r.HeldForAccount, r.HeldForSite)) {
            (*queued.Data)["message"] = held;
        }
        return queued;
    }
    if (IsAmbiguousCreateFailure(r)) {
        // A timeout or 5xx after the request went out: a caller that simply tries again makes a duplicate (#3105).
        CommandResult out =
            CommandResult::Failure(ErrorCode::BackendError, "Create failed: " + r.Error, kAmbiguousCreateHint);
        out.Error.Details = std::make_shared<nlohmann::json>(nlohmann::json{{"mayHaveBeenCreated", true}});
        return out;
    }
    return CommandResult::Failure(ErrorCode::BackendError, "Create failed: " + r.Error);
}

OutcomeToast CreateToast(const std::string& summary, const nlohmann::json& data) {
    if (data.value("queued", false)) {
        return QueuedToast(summary, data);
    }
    return {SmatchetLocalization::T("toast.new_issue", "New issue"),
            SmatchetLocalization::Format("quickcreate.created", "Created %s",
                                         data.value("issueKey", std::string()).c_str()),
            ToastType::Success};
}

// Starts the live create. With a confirmed pane, that pane is checked in the same step on the UI thread, where focus
// moves: CreateOrQueueIssueAsync reads the focused pane. Not valid when another pane has the focus by now.
std::shared_future<IssueCreateResult> StartLiveCreate(IAppTicketMutations& app, const CommandContext& ctx,
                                                      const IssueDraft& draft) {
    using Started = std::shared_future<IssueCreateResult>;
    if (!ctx.ConfirmedTarget) {
        return app.CreateOrQueueIssueAsync(draft).share();
    }
    const std::shared_ptr<const PendingActionTarget> confirmed = ctx.ConfirmedTarget;
    IAppTicketMutations* const appPtr = &app;
    // By value: a task the dispatcher drops at shutdown can outlive this frame.
    const auto start = [appPtr, confirmed, draft]() {
        CommandContext check;
        check.ConfirmedTarget = confirmed;
        return IsConfirmedPane(check, appPtr->LatchPendingActionTarget())
                   ? appPtr->CreateOrQueueIssueAsync(draft).share()
                   : Started();
    };
    return ctx.Threading != nullptr ? RunOnUiThread<Started>(*ctx.Threading, start) : start();
}

// Creates or queues here, or on a worker when dispatched on the UI thread (RunOffUiThread): neither the tracker round
// trip nor the SQLite insert may run there. A refusal known before any work (read-only mode, no tracker, the cache
// being recreated) is returned inline. The live create is STARTED here: CreateOrQueueIssueAsync reads the focused
// tracker, the field catalog and the cache namespace before it launches its own worker; only the wait for it moves. The
// namespace is latched here for the same reason: a script that dispatches ticket.create then pane.next would otherwise
// stamp a queued create with the next pane's tracker, which replay (an exact key match) would send it to or never send
// it at all.
CommandResult StartCreate(IAppTicketMutations& app, const CommandContext& ctx, IssueDraft draft,
                          const std::string& summary, bool offline) {
    IAppTicketMutations* const appPtr = &app;
    const PendingActionTarget target = WriteTarget(app, ctx);
    const std::string backendKey = target.BackendKey;
    // The account too: a draft queued later replays only for the account it was submitted with.
    draft.QueuedAccount = target.QueuedAccount;
    BlockingCommand command;
    command.Name = offline ? "ticket.create --offline" : "ticket.create";
    command.Title = SmatchetLocalization::T("toast.new_issue", "New issue");
    command.Describe = [summary](const nlohmann::json& data) { return CreateToast(summary, data); };
    command.Started["offline"] = offline;
    command.Started["projectKey"] = draft.ProjectKey;
    UnrunWrite unrun;
    unrun.What = command.Name + " in project " + draft.ProjectKey;
    std::shared_future<IssueCreateResult> liveCreate;
    if (offline) {
        if (LeavesUiThread(ctx)) {
            const std::string refusal = app.OfflineCreateRefusal();
            if (!refusal.empty()) {
                LOG_WARN("ticket.create: the offline queue refused the create for project=%s before queueing: %s",
                         draft.ProjectKey.c_str(), refusal.c_str());
                return CommandResult::Failure(ErrorCode::HandlerError, refusal);
            }
        }
        command.Work = [appPtr, draft, backendKey]() {
            return QueuedCreateResult(QueueCreate(*appPtr, draft, backendKey));
        };
        unrun.QueueOffline = [appPtr, draft, backendKey]() {
            return QueueCreate(*appPtr, draft, backendKey).QueueId > 0;
        };
    } else {
        const std::shared_future<IssueCreateResult> fut = StartLiveCreate(app, ctx, draft);
        liveCreate = fut;
        if (ctx.ConfirmedTarget && !fut.valid()) {
            return PaneChangedResult();
        }
        if (SettledUpFront(fut)) {
            return LiveCreateResult(WaitCreateResult(app, fut, draft, backendKey));
        }
        command.Work = [appPtr, fut, draft, backendKey]() {
            return LiveCreateResult(WaitCreateResult(*appPtr, fut, draft, backendKey));
        };
        // Every worker is joined when the shutdown calls this, so the create has settled and nothing waits here.
        unrun.QueueOffline = [appPtr, fut, draft, backendKey]() {
            const IssueCreateResult r = WaitCreateResult(*appPtr, fut, draft, backendKey);
            return r.Ok || r.QueuedOfflineId > 0;
        };
    }
    command.OnUnrun = [appPtr, unrun]() { appPtr->StashUnrunWrite(unrun); };
    CommandResult result = RunOffUiThread(ctx, std::move(command));
    if (!result.Ok && !offline && LeavesUiThread(ctx) && !NeverStarted(liveCreate)) {
        // Only the wait could not start; the create itself is running or has just ended, so "could not start" would
        // invite a duplicate.
        result.Error.Message = "The create was sent, but its result cannot be shown (" + result.Error.Message + ")";
        result.Error.Hint = kAmbiguousCreateHint;
        result.Error.Details = std::make_shared<nlohmann::json>(nlohmann::json{{"mayHaveBeenCreated", true}});
    }
    return result;
}

static void RegisterCreateCommand(CommandRegistry& reg, IAppTicketMutations& app) {
    Command c = MakeCommand("ticket.create", "Create a new ticket (live or queued offline).",
                            [&app](const nlohmann::json& args, const CommandContext& ctx) {
                                const bool offline = args.value("offline", false);
                                const std::string projectKey = args.value("projectKey", std::string());
                                const std::string issueTypeName = args.value("issueType", std::string("Task"));
                                const std::string summary = args.value("summary", std::string());
                                if (ctx.DryRun) {
                                    return CommandResult::Success({{"wouldDo",
                                                                    {{"projectKey", projectKey},
                                                                     {"issueType", issueTypeName},
                                                                     {"summary", summary},
                                                                     {"offline", offline}}}});
                                }
                                IssueDraft draft;
                                draft.ProjectKey = projectKey;
                                draft.IssueTypeName = issueTypeName;
                                draft.FieldValues["summary"] = summary;
                                return StartCreate(app, ctx, draft, summary, offline);
                            });
    c.Destructive = true;
    c.Idempotent = false;
    c.DryRunSupported = true;
    c.AsyncSafe = false;
    c.Description =
        "Creates the ticket on the tracker and returns {ok:true, issueKey}. With offline=true, or when the tracker "
        "cannot be reached, it is saved to the offline queue (sent on reconnect) and the result is {queued:true, "
        "offlineId}. A failure with error.details.mayHaveBeenCreated:true (a timeout after the request went out) may "
        "have created the ticket: check the tracker before trying again. When dispatched on the UI thread "
        "(the command palette, a Lua ticket action) it returns {started:true, offline, projectKey} at once, creates "
        "or queues in the background and shows the new key, or the error, as a toast; a refusal known up front "
        "(read-only mode, no tracker, the cache unavailable) is still returned as the error. --dry-run returns "
        "{wouldDo:{projectKey, issueType, summary, offline}}. Example: "
        "ticket.create --projectKey=PROJ --summary=\"Fix auth bug\" --yes";
    c.Params = {
        PString("projectKey", "Tracker project key (e.g. 'PROJ').", true),
        PString("summary", "Issue summary.", true),
        PString("issueType", "Issue type display name (default: Task)."),
        {[] {
            ParamSpec p;
            p.Name = "offline";
            p.Type = ParamType::Bool;
            p.Default = std::make_shared<nlohmann::json>(false);
            p.Description = "Queue offline rather than creating live.";
            return p;
        }()},
    };
    reg.Register(std::move(c));
}

} // namespace

void RegisterTicketMutationCommands(CommandRegistry& reg, IAppTicketMutations& app) {
    const LanePtr shared = app.TicketWriteLane();
    const LanePtr lane = shared ? shared : std::make_shared<SerialWorkLane>();
    RegisterSetFieldCommand(reg, app, lane);
    RegisterAddCommentCommand(reg, app, lane);
    RegisterAddWorklogCommand(reg, app, lane);
    RegisterTransitionCommand(reg, app, lane);
    RegisterSetFieldsCommand(reg, app, lane);
    const auto bulkJobs = std::make_shared<BulkJobLog>();
    RegisterSetFieldBulkCommand(reg, app, lane, bulkJobs);
    RegisterRevertBulkCommand(reg, app, lane, bulkJobs);
    RegisterCreateCommand(reg, app);
}

} // namespace cmd
} // namespace smatchet
