// users.* — search tracker users, list watchers/voters for an issue.

#include "BuiltinCommands_Internal.h"

#include "Commands/Command.h"
#include "Commands/CommandRegistry.h"

// fan-in Phase 5: depend on the narrow IAppUsers facet, not the full AppController.h.
#include "Interfaces/IAppUsers.h"
#include "ITrackerCollaboration.h"      // TrackerIssueVotes — users.votes reads Result<TrackerIssueVotes>
#include "Tracker/TrackerFieldSchema.h" // TrackerUser (the facet only forward-declares it)
#include <nlohmann/json.hpp>            // this TU constructs nlohmann::json directly.
#include "SmatchetLocalization.h"
#include "Ui/ToastHistoryPure.h" // ToastType

#include <cstddef>
#include <functional>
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
using builtin_detail::PString;
using builtin_detail::RunOffUiThread;

namespace {

// "3: Ann, Bob, Cid" for the toast of a background run; the full list only fits a returned result.
OutcomeToast UsersToast(const nlohmann::json& users, int total) {
    constexpr std::size_t kNamesShown = 5;
    std::string names;
    std::size_t shown = 0;
    for (const nlohmann::json& user : users) {
        if (shown == kNamesShown) {
            names += ", ...";
            break;
        }
        names += (names.empty() ? "" : ", ") + user.value("displayName", std::string());
        ++shown;
    }
    return {SmatchetLocalization::T("toast.tracker", "Tracker"),
            total == 0 ? std::string(SmatchetLocalization::T("cmdpalette.users_none", "Nobody found."))
                       : SmatchetLocalization::Format("cmdpalette.users_found", "%d found: %s", total, names.c_str()),
            ToastType::Info};
}

nlohmann::json UsersToJson(const std::vector<TrackerUser>& users, bool withEmail) {
    nlohmann::json items = nlohmann::json::array();
    for (const TrackerUser& u : users) {
        nlohmann::json one;
        one["id"] = u.AccountId;
        one["displayName"] = u.DisplayName;
        if (withEmail) {
            one["email"] = u.EmailAddress;
        }
        items.push_back(std::move(one));
    }
    return items;
}

// Every users.* command asks the tracker, so none may do it on the UI thread (#3092).
CommandResult RunUsersRead(const CommandContext& ctx, const char* name, std::function<CommandResult()> work,
                           std::function<OutcomeToast(const nlohmann::json&)> describe) {
    BlockingCommand command;
    command.Name = name;
    command.Title = SmatchetLocalization::T("toast.tracker", "Tracker");
    command.Work = std::move(work);
    command.Describe = std::move(describe);
    return RunOffUiThread(ctx, std::move(command));
}

OutcomeToast UserPageToast(const nlohmann::json& page) {
    return UsersToast(page.value("items", nlohmann::json::array()), page.value("total", 0));
}

} // namespace

void RegisterUsersCommands(CommandRegistry& reg, IAppUsers& app) {
    IAppUsers* const appPtr = &app;
    {
        Command c = MakeCommand(
            "users.search", "Search tracker users by display-name substring.",
            [appPtr](const nlohmann::json& args, const CommandContext& ctx) {
                const std::string query = args.value("query", std::string());
                const int limit = args.value("limit", 20);
                return RunUsersRead(
                    ctx, "users.search",
                    [appPtr, query, limit]() {
                        // DR27: a backend failure is a failure, not ok:true with an empty list.
                        const Result<std::vector<TrackerUser>> users = appPtr->SearchUsersByQuery(query);
                        if (!users.has_value()) {
                            return CommandResult::Failure(ErrorCode::BackendError,
                                                          "User search failed: " + users.error());
                        }
                        return CommandResult::Success(PaginateJsonArray(UsersToJson(users.value(), true), limit, 0));
                    },
                    UserPageToast);
            });
        c.Params = {
            PString("query", "Display-name substring.", true),
            PInt("limit", "Max results.", 20),
        };
        reg.Register(std::move(c));
    }

    {
        Command c = MakeCommand(
            "users.watchers", "List watchers for a ticket.",
            [appPtr](const nlohmann::json& args, const CommandContext& ctx) {
                const std::string ticketId = args.value("ticketId", std::string());
                return RunUsersRead(
                    ctx, "users.watchers",
                    [appPtr, ticketId]() {
                        const Result<std::vector<TrackerUser>> watchers = appPtr->FetchIssueWatchers(ticketId);
                        if (!watchers.has_value()) {
                            return CommandResult::Failure(ErrorCode::BackendError,
                                                          "Watchers fetch failed: " + watchers.error());
                        }
                        return CommandResult::Success(PaginateJsonArray(UsersToJson(watchers.value(), false), 500, 0));
                    },
                    UserPageToast);
            });
        c.Params = {PString("ticketId", "Ticket id.", true)};
        reg.Register(std::move(c));
    }

    {
        Command c = MakeCommand("users.votes", "List voters (and vote count) for a ticket.",
                                [appPtr](const nlohmann::json& args, const CommandContext& ctx) {
                                    const std::string ticketId = args.value("ticketId", std::string());
                                    return RunUsersRead(
                                        ctx, "users.votes",
                                        [appPtr, ticketId]() {
                                            const Result<TrackerIssueVotes> votes = appPtr->FetchIssueVotes(ticketId);
                                            if (!votes.has_value()) {
                                                return CommandResult::Failure(ErrorCode::BackendError,
                                                                              "Votes fetch failed: " + votes.error());
                                            }
                                            nlohmann::json out;
                                            out["voteCount"] = votes.value().VoteCount;
                                            out["voters"] = UsersToJson(votes.value().Voters, false);
                                            return CommandResult::Success(std::move(out));
                                        },
                                        [](const nlohmann::json& data) {
                                            return UsersToast(data.value("voters", nlohmann::json::array()),
                                                              data.value("voteCount", 0));
                                        });
                                });
        c.Params = {PString("ticketId", "Ticket id.", true)};
        reg.Register(std::move(c));
    }
}

} // namespace cmd
} // namespace smatchet
