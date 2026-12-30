// ticket.* — ticket mutations (set_field, set_fields, set_field_bulk, add_comment,
// add_worklog, transition, create).

#include "BuiltinCommands_Internal.h"

#include "Commands/BulkJobLog.h"
#include "Commands/Command.h"
#include "Commands/CommandRegistry.h"
#include "Commands/IAppThreading.h"
#include "Commands/MainThreadDispatch.h" // RunOnUiThread

// fan-in Phase 5: depend on the narrow IAppTicketMutations facet, not the full AppController.h.
// The facet forward-declares the rank-3 Tracker payload types; this TU includes their full
// definitions (below) since it constructs/derefs them and reads IssueCreateResult from the future.
#include "Interfaces/IAppTicketMutations.h"
#include <nlohmann/json.hpp> // this TU constructs nlohmann::json directly.
#include "Config/CacheBackendKeyPure.h"
#include "ConfigManager.h"
#include "IssueDraft.h"
#include "LaunchClaim.h"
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
#include "Ui/SmatchetToast.h"

#include <algorithm>
#include <chrono>
#include <climits>
#include <cstdint>
#include <exception>
#include <future>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace smatchet {
namespace cmd {

using builtin_detail::MakeCommand;
using builtin_detail::PString;

namespace {

const char* const kWaitsForKeyMessage =
    "not sent: the account of the API key has changed or is not known yet; it waits in the offline queue";
const char* const kWaitsForSiteMessage = "not sent: the settings name another server than this ticket's; it waits in "
                                         "the offline queue until those settings are back";

// Why a queued write waits for a change of the settings and not for the tracker; null when it does not.
const char* HeldMessage(const PendingActionSubmitResult& result) {
    if (result.HeldForSite) {
        return kWaitsForSiteMessage;
    }
    return result.HeldForAccount ? kWaitsForKeyMessage : nullptr;
}

// Success data of a field edit, comment or worklog: {"ok": true}, plus "queued": true and the queue row
// id as "offlineId" when the tracker was unreachable and the write was saved to send on reconnect
// (offline queues, Quality Pillar 6), and "needsReview": true when it is NOT resent on its own — a
// worklog whose send may have landed waits for the user to check the issue. A "message" says when it waits for
// its API key or its server and not for the tracker.
nlohmann::json PendingActionSuccessData(const PendingActionSubmitResult& result) {
    nlohmann::json data = {{"ok", true}};
    if (result.K == PendingActionSubmitResult::Kind::Queued) {
        data["queued"] = true;
        data["offlineId"] = result.QueueId;
        if (result.NeedsReview) {
            data["needsReview"] = true;
        }
        if (const char* const held = HeldMessage(result)) {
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

static void RegisterSetFieldCommand(CommandRegistry& reg, IAppTicketMutations& app) {
    Command c = MakeCommand(
        "ticket.set_field", "Update a single field on a ticket.",
        [&app](const nlohmann::json& args, const CommandContext& ctx) {
            const std::string id = args.value("id", std::string());
            const std::string field = args.value("field", std::string());
            const std::string value = args.value("value", std::string());
            if (ctx.DryRun) {
                // Read current value for the diff preview.
                auto snap = app.GetActiveTicketsSnapshot();
                std::string from;
                if (snap) {
                    auto it =
                        std::find_if(snap->begin(), snap->end(), [&id](const CachedTicket& t) { return t.id == id; });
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
            const PendingActionTarget target = app.LatchPendingActionTarget();
            if (!IsConfirmedPane(ctx, target)) {
                return PaneChangedResult();
            }
            const PendingActionSubmitResult r = app.SubmitFieldEditOrQueue(target, id, *fieldMeta, {value});
            if (r.K == PendingActionSubmitResult::Kind::Failed) {
                return CommandResult::Failure(ErrorCode::BackendError, "Field edit failed: " + PendingActionError(r),
                                              "Check tracker connectivity.");
            }
            return CommandResult::Success(PendingActionSuccessData(r));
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

static void RegisterAddCommentCommand(CommandRegistry& reg, IAppTicketMutations& app) {
    Command c = MakeCommand("ticket.add_comment", "Post a plain-text comment on a ticket.",
                            [&app](const nlohmann::json& args, const CommandContext& ctx) {
                                const std::string id = args.value("id", std::string());
                                const std::string body = args.value("body", std::string());
                                const PendingActionTarget target = WriteTarget(app, ctx);
                                const PendingActionSubmitResult r = app.SubmitOrQueueComment(target, id, body);
                                if (r.K == PendingActionSubmitResult::Kind::Failed) {
                                    return CommandResult::Failure(ErrorCode::BackendError,
                                                                  "Comment failed: " + PendingActionError(r));
                                }
                                return CommandResult::Success(PendingActionSuccessData(r));
                            });
    c.Destructive = true;
    c.Idempotent = false;
    c.Params = {
        PString("id", "Ticket id.", true),
        PString("body", "Comment body (plain text).", true),
    };
    reg.Register(std::move(c));
}

static void RegisterAddWorklogCommand(CommandRegistry& reg, IAppTicketMutations& app) {
    Command c = MakeCommand(
        "ticket.add_worklog", "Log time worked on a ticket.",
        [&app](const nlohmann::json& args, const CommandContext& ctx) {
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
            const PendingActionTarget target = WriteTarget(app, ctx);
            const PendingActionSubmitResult r =
                app.SubmitOrQueueWorklog(target, id, timeSpent, "", "auto", comment, started);
            if (r.K == PendingActionSubmitResult::Kind::Failed) {
                return CommandResult::Failure(ErrorCode::BackendError, "Worklog failed: " + PendingActionError(r));
            }
            nlohmann::json data = PendingActionSuccessData(r);
            data["timeSpent"] = timeSpent;
            return CommandResult::Success(std::move(data));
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

static void RegisterTransitionCommand(CommandRegistry& reg, IAppTicketMutations& app) {
    Command c = MakeCommand(
        "ticket.transition", "Transition a ticket to a new status.",
        [&app](const nlohmann::json& args, const CommandContext& ctx) {
            const std::string id = args.value("id", std::string());
            const std::string toStatus = args.value("toStatus", std::string());
            if (ctx.DryRun) {
                return CommandResult::Success({{"wouldDo", {{"ticket", id}, {"toStatus", toStatus}}}});
            }
            const std::shared_ptr<const TrackerField> statusField = app.FindFieldSnapshotById("status");
            if (!statusField) {
                return FieldNotFoundResult(app, ctx, "Status field not found in catalog.");
            }
            const PendingActionTarget target = app.LatchPendingActionTarget();
            if (!IsConfirmedPane(ctx, target)) {
                return PaneChangedResult();
            }
            const PendingActionSubmitResult r = app.SubmitFieldEditOrQueue(target, id, *statusField, {toStatus});
            if (r.K == PendingActionSubmitResult::Kind::Failed) {
                return CommandResult::Failure(ErrorCode::BackendError, "Transition failed: " + PendingActionError(r));
            }
            return CommandResult::Success(PendingActionSuccessData(r));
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

static void RegisterSetFieldsCommand(CommandRegistry& reg, IAppTicketMutations& app) {
    Command c =
        MakeCommand("ticket.set_fields", "Update multiple fields on a ticket in one call.",
                    [&app](const nlohmann::json& args, const CommandContext& ctx) {
                        const std::string id = args.value("id", std::string());
                        const nlohmann::json fieldsMap = args.value("fields", nlohmann::json::object());
                        if (!fieldsMap.is_object()) {
                            return CommandResult::Failure(ErrorCode::ValidationError,
                                                          "'fields' must be a JSON object of {fieldId: value}.");
                        }
                        if (ctx.DryRun) {
                            return CommandResult::Success({{"wouldDo", {{"ticket", id}, {"fields", fieldsMap}}}});
                        }
                        // Every field is looked up before the first send: a send takes a tracker round-trip, and the
                        // catalog is the focused pane's, which may be another tracker's by then.
                        std::unordered_map<std::string, std::shared_ptr<const TrackerField>> fieldsById;
                        for (const auto& kv : fieldsMap.items()) {
                            fieldsById[kv.key()] = app.FindFieldSnapshotById(kv.key());
                        }
                        nlohmann::json results = nlohmann::json::object();
                        // One latch for the whole call: every field goes to the same pane's tracker.
                        const PendingActionTarget target = app.LatchPendingActionTarget();
                        if (!IsConfirmedPane(ctx, target)) {
                            return PaneChangedResult();
                        }
                        for (const auto& kv : fieldsMap.items()) {
                            const std::shared_ptr<const TrackerField>& f = fieldsById[kv.key()];
                            if (!f) {
                                results[kv.key()]["ok"] = false;
                                results[kv.key()]["error"] = "field not found";
                                continue;
                            }
                            std::string val =
                                kv.value().is_string() ? kv.value().get<std::string>() : kv.value().dump();
                            const PendingActionSubmitResult r = app.SubmitFieldEditOrQueue(target, id, *f, {val});
                            const bool failed = r.K == PendingActionSubmitResult::Kind::Failed;
                            nlohmann::json entry = failed ? nlohmann::json{{"ok", false}} : PendingActionSuccessData(r);
                            entry["error"] = failed ? PendingActionError(r) : std::string();
                            results[kv.key()] = std::move(entry);
                        }
                        return CommandResult::Success({{"results", results}});
                    });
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

// Plans every row from the cached tickets (memory only): the before-value for the diff and, for add / remove, the
// merged set this ticket gets. A row whose current value cannot be merged is skipped with its reason.
std::vector<BulkCommandRow> PlanBulkRows(IAppTicketMutations& app, const TrackerField& field,
                                         const BulkCommandArgs& a) {
    const bulk::BulkFieldKind kind = bulk::ClassifyBulkField(field);
    // SMATCHET_DEVIATION(rule=duplication; reason=command plans via IAppTicketMutations while the grid plans via AppController and the pane target; owner=grid-engine; revisit=2027-05-15)
    const std::shared_ptr<const std::vector<CachedTicket>> snap = app.GetActiveTicketsSnapshot();
    std::unordered_map<std::string, const CachedTicket*> byId;
    if (snap) {
        byId.reserve(snap->size());
        for (const CachedTicket& t : *snap) {
            byId.emplace(t.id, &t);
        }
    }
    std::vector<std::string> pickedIds;
    for (const std::string& p : a.Picked) {
        pickedIds.push_back(kind == bulk::BulkFieldKind::Labels ? p
                                                                : TrackerFieldValueUtils::ResolveOptionId(field, p));
    }
    std::vector<BulkCommandRow> rows;
    rows.reserve(a.Ids.size());
    for (const std::string& id : a.Ids) {
        BulkCommandRow row;
        row.Id = id;
        const auto it = byId.find(id);
        const CachedTicket* ticket = it != byId.end() ? it->second : nullptr;
        row.From = ticket ? ticket->GetFieldValue(a.FieldId) : std::string();
        // A blank value is put back by clearing; anything else only when the editor can write what is shown. Rich
        // text never: the ticket shows it flattened, so writing that back would lose its formatting. A field the view
        // never fetched is unknown, not blank: taking it for blank would make the revert clear it on the tracker.
        row.Restorable = ticket && ticket->fieldValues.count(a.FieldId) != 0 &&
                         !TrackerFieldPayloadPure::FieldUsesAdfDocument(field) &&
                         (row.From.empty() || smatchet::grid::paste::CanRestore(field, row.From));
        if (row.Restorable) {
            row.Before = kind == bulk::BulkFieldKind::Unsupported ? std::vector<std::string>{row.From}
                                                                  : bulk::BeforeValuesFor(field, kind, row.From);
        }
        if (a.Mode == bulk::BulkMode::Replace) {
            row.Values = a.Picked;
        } else if (!ticket) {
            row.Skip = "not in the cached tickets, so add / remove has no current value to merge with";
        } else {
            const std::vector<std::string> before = bulk::BeforeValuesFor(field, kind, row.From);
            if (kind == bulk::BulkFieldKind::MultiChoice && !bulk::AllEntriesResolve(field, before)) {
                row.Skip = "current value is not in the option list, so it cannot be merged";
            } else {
                row.Values = bulk::NewValuesForRow(kind, a.Mode, before, pickedIds);
            }
        }
        // Writing what the ticket already holds is N tracker updates, audit entries and notifications for nothing.
        if (row.Skip.empty() && ticket && kind != bulk::BulkFieldKind::Unsupported) {
            const std::vector<std::string> before = bulk::BeforeValuesFor(field, kind, row.From);
            if (bulk::IsRowUnchanged(kind, before, bulk::NewValuesForRow(kind, a.Mode, before, pickedIds))) {
                row.Skip = "already has this value";
            }
        }
        rows.push_back(std::move(row));
    }
    return rows;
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

// Writes the rows and returns their results by row index. Neighbours that get the same values go out together.
std::vector<PendingActionSubmitResult> SubmitBulkRows(IAppTicketMutations& app, const PendingActionTarget& target,
                                                      const TrackerField& field,
                                                      const std::vector<BulkCommandRow>& rows) {
    std::vector<PendingActionSubmitResult> results(rows.size());
    std::vector<std::size_t> group;
    std::vector<std::string> ids;
    const auto flush = [&]() {
        if (!group.empty()) {
            app.SubmitFieldEditBatch(
                target, field, rows[group.front()].Values, ids,
                [&](std::size_t k, PendingActionSubmitResult&& result) { results[group.at(k)] = std::move(result); });
        }
        group.clear();
        ids.clear();
    };
    for (std::size_t i = 0; i < rows.size(); ++i) {
        const BulkCommandRow& row = rows[i];
        if (!row.Skip.empty()) {
            continue; // writes nothing, so it does not split a group
        }
        if (row.HasBase || (!group.empty() && rows[group.front()].Values != row.Values)) {
            flush();
        }
        if (row.HasBase) {
            // Read now, not at dispatch: the tracker may have dropped mid-run, and a stale "online" would make every
            // remaining row wait out the HTTP retry window before it queues.
            PendingActionTarget rowTarget = target;
            rowTarget.Connectivity = app.GetLastTrackerConnectivityState();
            // Quitting joins this worker: the rows not sent yet go to the offline queue with no network request, so
            // the quit waits on local writes only and the edits replay on the next start (Pillar 6, #2697).
            results[i] =
                app.SubmitFieldEditWithBase(rowTarget, row.Id, field, row.Values, row.Base, app.IsShuttingDown());
            continue;
        }
        group.push_back(i);
        ids.push_back(row.Id);
    }
    flush();
    return results;
}

BulkRunTotals RunBulkRows(IAppTicketMutations& app, const PendingActionTarget& target, const TrackerField& field,
                          const std::vector<BulkCommandRow>& rows) {
    BulkRunTotals t;
    const std::vector<PendingActionSubmitResult> results = SubmitBulkRows(app, target, field, rows);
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
                if (const char* const held = HeldMessage(r)) {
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

// A background run started from the UI thread has no caller left to return its result to: the outcome reaches the
// user as one toast, pushed on the UI thread (the toast manager is UI-thread state). A completion post, so a
// droppable-task overflow cannot lose it.
void PostOutcomeToast(IMainThreadPoster& poster, const std::string& title, const std::string& message, ToastType type) {
    poster.PostCompletionToMainThread(
        [title, message, type]() { SmatchetToastManager::Instance().Push(title, message, type, 6000); });
}

void PostBulkTotalsToast(IMainThreadPoster& poster, const TrackerField& field, const bulk::BulkSummary& summary,
                         std::uint64_t jobId) {
    const std::string name = field.Name.empty() ? field.Id : field.Name;
    const std::string title = SmatchetLocalization::Format("grid.bulk.done_title", "Bulk edit: %s", name.c_str());
    // The caller of a background job never sees its result, so the toast carries the id ticket.revert_bulk takes
    // (0: nothing was kept to revert).
    std::string message = bulk::BulkSummaryText(summary);
    if (jobId != 0) {
        message += '\n';
        message += SmatchetLocalization::Format("grid.bulk.job_id", "Job id: %s", std::to_string(jobId).c_str());
    }
    PostOutcomeToast(poster, title, message, bulk::BulkSummaryToastType(summary));
}

using BulkWrittenFn = std::function<void(const std::vector<BulkJobRow>&)>;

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

// Runs the rows on a tracked worker and returns at once; the totals come back as a toast. If the app starts quitting
// before the worker runs the task, the task is destroyed unrun: its LaunchClaim then hands every row to the shutdown,
// which queues them offline once the workers are joined (#2700, Pillar 6), instead of dropping them unseen.
CommandResult StartBulkInBackground(IAppTicketMutations& app, IAppThreading& threading,
                                    const PendingActionTarget& target, const TrackerField& fieldMeta,
                                    const std::vector<BulkCommandRow>& rows, const std::shared_ptr<BulkJobLog>& jobs,
                                    std::uint64_t jobId, const BulkWrittenFn& onWritten) {
    IAppTicketMutations* const appPtr = &app;
    IAppThreading* const threadingPtr = &threading;
    const auto field = std::make_shared<const TrackerField>(fieldMeta);
    const auto jobRows = std::make_shared<const std::vector<BulkCommandRow>>(rows);
    const auto claim = std::make_shared<LaunchClaim>([appPtr, target, field, jobRows, jobs, jobId]() {
        jobs->Finish(jobId, std::vector<BulkJobRow>()); // nothing written: nothing to revert
        appPtr->StashUnrunFieldEdits(UnrunBulkJob(target, field, *jobRows));
    });
    try {
        threading.LaunchBackgroundTask([appPtr, threadingPtr, target, field, jobRows, claim, jobs, jobId, onWritten]() {
            if (!claim->TakeForRun()) {
                return;
            }
            BulkRunTotals totals = RunBulkRows(*appPtr, target, *field, *jobRows);
            if (onWritten) {
                onWritten(totals.Written);
            }
            const bool kept = jobs->Finish(jobId, std::move(totals.Written));
            PostBulkTotalsToast(*threadingPtr, *field, totals.Summary, kept ? jobId : 0);
        });
    } catch (const std::exception& ex) {
        // Nothing ran and the user is told so here: the rows are not the shutdown's to queue.
        (void)claim->TakeForRun();
        jobs->Finish(jobId, std::vector<BulkJobRow>());
        return CommandResult::Failure(ErrorCode::HandlerError,
                                      std::string("The bulk edit could not start: ") + ex.what());
    } catch (...) {
        (void)claim->TakeForRun();
        jobs->Finish(jobId, std::vector<BulkJobRow>());
        return CommandResult::Failure(ErrorCode::HandlerError, "The bulk edit could not start.");
    }
    return CommandResult::Success(
        {{"started", true}, {"rowCount", static_cast<int>(rows.size())}, {"field", field->Id}, {"jobId", jobId}});
}

// Runs the planned rows as a job ticket.revert_bulk can take back. N tracker round-trips must never run on the UI
// thread (Pillar 2). The palette dispatches there, and so does a Lua ticket-action script, so the choice is the
// calling THREAD, not the command source: on the UI thread run the rows on a tracked worker and return at once (the
// totals come back as a toast); anywhere else the caller already waits on its own thread. The one-shot in-process CLI
// is "on the UI thread" with no frame loop: it shuts the app down the moment the command returns, so it must run the
// rows inline. A context without the threading facet cannot say which thread it is on: refuse instead of guessing.
// `onWritten` hears which rows were saved or queued, on the thread that ran them.
CommandResult RunBulkJob(IAppTicketMutations& app, const CommandContext& ctx, const PendingActionTarget& target,
                         const TrackerField& field, const std::vector<BulkCommandRow>& rows,
                         const std::shared_ptr<BulkJobLog>& jobs, const BulkWrittenFn& onWritten = BulkWrittenFn()) {
    if (!ctx.Threading) {
        return CommandResult::Failure(ErrorCode::HandlerError,
                                      "A bulk edit needs a threading context (palette, CLI, MCP or Lua).");
    }
    const std::uint64_t jobId = jobs->Open(target.BackendKey, target.QueuedAccount, field.Id);
    if (ctx.Threading->IsOnUiThread() && ctx.Threading->HasFrameLoop()) {
        return StartBulkInBackground(app, *ctx.Threading, target, field, rows, jobs, jobId, onWritten);
    }
    BulkRunTotals totals = RunBulkRows(app, target, field, rows);
    nlohmann::json data = BulkResultData(totals);
    if (onWritten) {
        onWritten(totals.Written);
    }
    if (jobs->Finish(jobId, std::move(totals.Written))) {
        data["jobId"] = jobId; // nothing kept: no id that ticket.revert_bulk would not find
    }
    return CommandResult::Success(std::move(data));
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

static void RegisterSetFieldBulkCommand(CommandRegistry& reg, IAppTicketMutations& app,
                                        const std::shared_ptr<BulkJobLog>& jobs) {
    Command c =
        MakeCommand("ticket.set_field_bulk", "Set one field to the same value on several tickets.",
                    [&app, jobs](const nlohmann::json& args, const CommandContext& ctx) {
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
                        const std::vector<BulkCommandRow> rows = PlanBulkRows(app, *fieldMeta, a);
                        if (ctx.DryRun) {
                            return CommandResult::Success(BulkDryRunData(a, rows));
                        }
                        return RunBulkJob(app, ctx, target, *fieldMeta, rows, jobs);
                    });
    c.Destructive = true;
    c.Idempotent = false;
    c.DryRunSupported = true;
    c.Description =
        "Writes `field` on every ticket in `ids` (each is saved, or queued offline, and audited like ticket.set_field; "
        "on Linear, up to 50 tickets go out in one request). `mode` add / remove merges `values` into the current set "
        "of a "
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

// The rows that put a job back: each row's previous value, written against the value the job left. A row whose
// previous value is unknown, that is not loaded (so a later change would go unseen), or that shows something else by
// now, is skipped with its reason.
std::vector<BulkCommandRow> PlanRevertRows(IAppTicketMutations& app, const TrackerField& field,
                                           const BulkJobRecord& job) {
    const std::shared_ptr<const std::vector<CachedTicket>> snap = app.GetActiveTicketsSnapshot();
    std::unordered_map<std::string, const CachedTicket*> byId;
    if (snap) {
        for (const CachedTicket& t : *snap) {
            byId.emplace(t.id, &t);
        }
    }
    std::vector<BulkCommandRow> rows;
    rows.reserve(job.Rows.size());
    for (const BulkJobRow& written : job.Rows) {
        BulkCommandRow row;
        row.Id = written.Id;
        const auto it = byId.find(written.Id);
        row.From = it != byId.end() ? it->second->GetFieldValue(job.FieldId) : written.Wrote;
        if (!written.Restorable) {
            row.Skip = "its previous value is unknown or cannot be written back";
        } else if (it == byId.end()) {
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
        rows.push_back(std::move(row));
    }
    return rows;
}

static void RegisterRevertBulkCommand(CommandRegistry& reg, IAppTicketMutations& app,
                                      const std::shared_ptr<BulkJobLog>& jobs) {
    Command c = MakeCommand(
        "ticket.revert_bulk", "Put back the values a bulk edit replaced.",
        [&app, jobs](const nlohmann::json& args, const CommandContext& ctx) {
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
                return CommandResult::Success(BulkDryRunData(a, PlanRevertRows(app, *fieldMeta, job)));
            }
            if (!jobs->Claim(jobId, job)) {
                return CommandResult::Failure(ErrorCode::NotFound, "That bulk edit was reverted already.");
            }
            const std::vector<BulkCommandRow> rows = PlanRevertRows(app, *fieldMeta, job);
            // Rows the revert cannot write (refused, failed or skipped) stay revertible under the same jobId.
            const BulkWrittenFn keepRest = [jobs, job](const std::vector<BulkJobRow>& written) {
                jobs->RestoreUnwritten(job, written);
            };
            CommandResult result = RunBulkJob(app, ctx, target, *fieldMeta, rows, jobs, keepRest);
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

// Waits for the live create. A create task destroyed unrun (the app is shutting down) breaks its promise: that is a
// failed create, reported like any other, never an exception out of a background task.
IssueCreateResult WaitCreateResult(const std::shared_future<IssueCreateResult>& fut, const std::string& projectKey) {
    IssueCreateResult r;
    try {
        r = fut.get();
    } catch (const std::future_error& e) {
        LOG_WARN("ticket.create: the create for project=%s was abandoned before it finished: %s", projectKey.c_str(),
                 e.what());
        r = IssueCreateResult();
        r.Error = "the create was abandoned before it finished (the app is shutting down).";
    }
    if (r.Ok) {
        LOG_INFO("ticket.create: created %s in project=%s", r.IssueKey.c_str(), projectKey.c_str());
    } else {
        LOG_WARN("ticket.create: the create failed for project=%s: %s", projectKey.c_str(), r.Error.c_str());
    }
    return r;
}

CommandResult LiveCreateResult(const IssueCreateResult& r) {
    if (!r.Ok) {
        return CommandResult::Failure(ErrorCode::BackendError, "Create failed: " + r.Error);
    }
    return CommandResult::Success({{"ok", true}, {"issueKey", r.IssueKey}});
}

void PostCreateFailureToast(IMainThreadPoster& poster, const std::string& why) {
    PostOutcomeToast(poster, SmatchetLocalization::T("toast.new_issue", "New issue"),
                     SmatchetLocalization::Format("cmdpalette.run_failed", "Could not run: %s", why.c_str()),
                     ToastType::Error);
}

void PostLiveCreateToast(IMainThreadPoster& poster, const IssueCreateResult& r) {
    if (!r.Ok) {
        PostCreateFailureToast(poster, "ticket.create: " + r.Error);
        return;
    }
    PostOutcomeToast(poster, SmatchetLocalization::T("toast.new_issue", "New issue"),
                     SmatchetLocalization::Format("quickcreate.created", "Created %s", r.IssueKey.c_str()),
                     ToastType::Success);
}

void PostQueuedCreateToast(IMainThreadPoster& poster, const QueuedCreateOutcome& q, const std::string& summary) {
    if (q.QueueId <= 0) {
        PostCreateFailureToast(poster, "ticket.create --offline: " + QueueRefusalText(q));
        return;
    }
    PostOutcomeToast(poster, SmatchetLocalization::T("toast.queued_offline", "Queued Offline"),
                     SmatchetLocalization::Format("toast.lua_queued", "Queued: %s", summary.c_str()), ToastType::Info);
}

// Starts the create on a tracked worker and returns at once; the outcome comes back as a toast (Pillar 2: neither
// the tracker round-trip nor the SQLite queue insert may run on the UI thread). A refusal known before any work
// (read-only mode, no tracker, the cache being recreated) is returned here instead, as the error result, so the
// palette shows it inline as it did before the create moved off the UI thread. The live create is STARTED here, on
// the UI thread: CreateIssueAsync reads the focused tracker, the field catalog and the cache namespace before it
// launches its own worker, and those reads belong on the UI thread. Only the wait for it moves to the worker. The
// offline create latches the focused pane's cache namespace and account here for the same reason: the worker runs
// later, and a script that dispatches ticket.create then pane.next would otherwise stamp the create with the next
// pane's tracker, which replay (an exact key match) would send it to or never send it at all.
CommandResult StartCreateInBackground(IAppTicketMutations& app, IAppThreading& threading, const IssueDraft& draft,
                                      const std::string& summary, bool offline) {
    IAppTicketMutations* appPtr = &app;
    IAppThreading* threadingPtr = &threading;
    const std::string projectKey = draft.ProjectKey;
    if (offline) {
        const std::string refusal = app.OfflineCreateRefusal();
        if (!refusal.empty()) {
            LOG_WARN("ticket.create: the offline queue refused the create for project=%s before queueing: %s",
                     projectKey.c_str(), refusal.c_str());
            return CommandResult::Failure(ErrorCode::HandlerError, refusal);
        }
        const PendingActionTarget target = app.LatchPendingActionTarget();
        const std::string& backendKey = target.BackendKey;
        IssueDraft latched = draft;
        latched.QueuedAccount = target.QueuedAccount;
        LOG_TRACE("ticket.create: handing the offline create for project=%s to a worker, namespace latched=%s",
                  projectKey.c_str(), backendKey.empty() ? "(none; focused at insert)" : backendKey.c_str());
        threading.LaunchBackgroundTask([appPtr, threadingPtr, latched, summary, backendKey]() {
            LOG_TRACE("ticket.create: worker queueing the offline create for project=%s namespace=%s",
                      latched.ProjectKey.c_str(), backendKey.c_str());
            const QueuedCreateOutcome q = QueueCreate(*appPtr, latched, backendKey);
            PostQueuedCreateToast(*threadingPtr, q, summary);
            LOG_TRACE("ticket.create: posted the offline-queue outcome toast (id=%lld)",
                      static_cast<long long>(q.QueueId));
        });
    } else {
        LOG_TRACE("ticket.create: starting the live create for project=%s; a worker waits for it", projectKey.c_str());
        const std::shared_future<IssueCreateResult> fut = app.CreateIssueAsync(draft).share();
        // CreateIssueAsync settles its future before returning when it refuses up front; nothing is left to wait
        // for, so the result goes back to the caller now.
        if (fut.valid() && fut.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
            LOG_TRACE("ticket.create: the live create for project=%s settled at once; returning it inline",
                      projectKey.c_str());
            return LiveCreateResult(WaitCreateResult(fut, projectKey));
        }
        threading.LaunchBackgroundTask([threadingPtr, fut, projectKey]() {
            LOG_TRACE("ticket.create: worker waiting for the live create of project=%s", projectKey.c_str());
            const IssueCreateResult r = WaitCreateResult(fut, projectKey);
            PostLiveCreateToast(*threadingPtr, r);
            LOG_TRACE("ticket.create: posted the live-create outcome toast (ok=%d)", r.Ok ? 1 : 0);
        });
    }
    return CommandResult::Success({{"started", true}, {"offline", offline}, {"projectKey", projectKey}});
}

// Checks the pane and starts the create in one step on the UI thread, where focus moves: CreateIssueAsync reads the
// focused pane. Only the wait for the tracker is on this thread.
CommandResult CreateLiveInConfirmedPane(IAppTicketMutations& app, const CommandContext& ctx, const IssueDraft& draft) {
    using Started = std::shared_future<IssueCreateResult>;
    const std::shared_ptr<const PendingActionTarget> confirmed = ctx.ConfirmedTarget;
    IAppTicketMutations* appPtr = &app;
    // By value: a task the dispatcher drops at shutdown can outlive this frame.
    const Started started = RunOnUiThread<Started>(*ctx.Threading, [appPtr, confirmed, draft]() {
        CommandContext check;
        check.ConfirmedTarget = confirmed;
        return IsConfirmedPane(check, appPtr->LatchPendingActionTarget()) ? appPtr->CreateIssueAsync(draft).share()
                                                                          : Started();
    });
    return started.valid() ? LiveCreateResult(WaitCreateResult(started, draft.ProjectKey)) : PaneChangedResult();
}

static void RegisterCreateCommand(CommandRegistry& reg, IAppTicketMutations& app) {
    Command c = MakeCommand(
        "ticket.create", "Create a new ticket (live or queued offline).",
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
            // The choice is the calling THREAD, as for ticket.set_field_bulk: the palette and a Lua ticket action
            // dispatch on the UI thread with a frame loop running, so the create goes to a worker and its outcome
            // comes back as a toast (Pillar 2). Anywhere else the caller already waits on its own thread (MCP, a
            // context without the threading facet), and the one-shot in-process CLI has no frame loop to show a
            // toast and exits once the command returns, so those create inline and get the result.
            const bool onUi = ctx.Threading != nullptr && ctx.Threading->IsOnUiThread();
            const bool frameLoop = ctx.Threading != nullptr && ctx.Threading->HasFrameLoop();
            LOG_TRACE("ticket.create: project=%s type=%s offline=%d summaryLen=%zu threading=%d onUi=%d frameLoop=%d",
                      projectKey.c_str(), issueTypeName.c_str(), offline ? 1 : 0, summary.size(),
                      ctx.Threading != nullptr ? 1 : 0, onUi ? 1 : 0, frameLoop ? 1 : 0);
            if (onUi && frameLoop) {
                return StartCreateInBackground(app, *ctx.Threading, draft, summary, offline);
            }
            if (offline) {
                LOG_TRACE("ticket.create: queueing the offline create inline (the caller waits)");
                // The insert runs now, on the caller's thread: without a confirmed pane, the focused namespace and the
                // account it reads are the dispatch's.
                std::string backendKey;
                if (ctx.ConfirmedTarget) {
                    backendKey = ctx.ConfirmedTarget->BackendKey;
                    draft.QueuedAccount = ctx.ConfirmedTarget->QueuedAccount;
                }
                return QueuedCreateResult(QueueCreate(app, draft, backendKey));
            }
            LOG_TRACE("ticket.create: creating live inline (the caller waits)");
            if (ctx.ConfirmedTarget && ctx.Threading != nullptr) {
                return CreateLiveInConfirmedPane(app, ctx, draft);
            }
            return LiveCreateResult(WaitCreateResult(app.CreateIssueAsync(draft).share(), projectKey));
        });
    c.Destructive = true;
    c.Idempotent = false;
    c.DryRunSupported = true;
    c.AsyncSafe = false;
    c.Description =
        "Creates the ticket on the tracker and returns {ok:true, issueKey}, or with offline=true saves it to the "
        "offline queue (sent on reconnect) and returns {queued:true, offlineId}. When dispatched on the UI thread "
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
    RegisterSetFieldCommand(reg, app);
    RegisterAddCommentCommand(reg, app);
    RegisterAddWorklogCommand(reg, app);
    RegisterTransitionCommand(reg, app);
    RegisterSetFieldsCommand(reg, app);
    const auto bulkJobs = std::make_shared<BulkJobLog>();
    RegisterSetFieldBulkCommand(reg, app, bulkJobs);
    RegisterRevertBulkCommand(reg, app, bulkJobs);
    RegisterCreateCommand(reg, app);
}

} // namespace cmd
} // namespace smatchet
