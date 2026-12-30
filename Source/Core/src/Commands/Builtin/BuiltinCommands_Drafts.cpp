// draft.* — the unsent text the app keeps (DraftStore.h): save one for the Create issue window, list what is kept.
//
// Both are open to an MCP client and to Lua, so neither may cost the user anything: draft.save never replaces a kept
// draft, drops no other one for it and notes that the text is a command's; draft.list says which drafts there are,
// never what they hold.

#include "BuiltinCommands_Internal.h"

#include "Commands/Command.h"
#include "Commands/CommandRegistry.h"
#include "DraftStore.h"
#include "Logger.h"
#include "QuickCreateDraftKeys.h"

#include <nlohmann/json.hpp>

#include <cstddef>
#include <string>
#include <utility>
#include <vector>

namespace smatchet {
namespace cmd {

using builtin_detail::MakeCommand;
using builtin_detail::PaginateJsonArray;
using builtin_detail::PInt;
using builtin_detail::PString;

namespace {

// The window's field is a NUL-terminated buffer: longer text, or text with a NUL inside, would come back cut.
bool FitsField(const std::string& text, std::size_t bufBytes) {
    return text.size() < bufBytes && text.find('\0') == std::string::npos;
}

CommandResult NotReady() {
    return CommandResult::Failure(ErrorCode::HandlerError,
                                  "Drafts are not available: the app is still starting, it runs without a UI, or its "
                                  "drafts file could not be read yet.",
                                  "Try again once the app's window is up.");
}

CommandResult SaveDraft(const nlohmann::json& args, const CommandContext& ctx) {
    const std::string summary = args.value("summary", std::string());
    const std::string description = args.value("description", std::string());
    if (summary.empty() && description.empty()) {
        return CommandResult::Failure(ErrorCode::ValidationError, "Give a summary, a description or both.");
    }
    if (!FitsField(summary, drafts::kQuickCreateSummaryBufBytes)) {
        return CommandResult::Failure(ErrorCode::ValidationError,
                                      "The summary is longer than " +
                                          std::to_string(drafts::kQuickCreateSummaryBufBytes - 1) +
                                          " bytes or holds a NUL character.");
    }
    if (!FitsField(description, drafts::kQuickCreateDescriptionBufBytes)) {
        return CommandResult::Failure(ErrorCode::ValidationError,
                                      "The description is longer than " +
                                          std::to_string(drafts::kQuickCreateDescriptionBufBytes - 1) +
                                          " bytes or holds a NUL character.");
    }
    // The note makes the window say that a command wrote the text. The other two are cleared: they would describe an
    // earlier draft.
    switch (drafts::PutIfNone(
        drafts::kQuickCreateScope,
        {{drafts::kQuickCreateSummarySurface, summary}, {drafts::kQuickCreateDescriptionSurface, description}},
        {{drafts::kQuickCreateSavedByCommandSurface, "1"},
         {drafts::kQuickCreateMaybeCreatedSurface, std::string()},
         {drafts::kQuickCreateMentionSiteSurface, std::string()}})) {
    case drafts::PutIfNoneResult::Stored:
        LOG_INFO("draft.save: kept an unsent issue from %s (%zu + %zu bytes)", CommandSourceString(ctx.Source),
                 summary.size(), description.size());
        return CommandResult::Success({{"saved", true}});
    case drafts::PutIfNoneResult::AlreadyKept:
        return CommandResult::Failure(ErrorCode::HandlerError,
                                      "The Create issue window already keeps a draft; it was not changed.",
                                      "Create or clear that issue in the window first.");
    case drafts::PutIfNoneResult::NotReady:
        return NotReady();
    case drafts::PutIfNoneResult::Full:
        return CommandResult::Failure(ErrorCode::HandlerError,
                                      "The app keeps as many drafts as it can; none was dropped for this one.",
                                      "Send or discard some of the unsent texts draft.list shows.");
    case drafts::PutIfNoneResult::Rejected:
        break;
    }
    return CommandResult::Failure(ErrorCode::HandlerError, "The draft is too large to keep.");
}

CommandResult ListDrafts(const nlohmann::json& args, const CommandContext&) {
    std::vector<drafts::DraftInfo> kept;
    if (!drafts::List(kept)) {
        return NotReady();
    }
    nlohmann::json items = nlohmann::json::array();
    for (const drafts::DraftInfo& info : kept) {
        nlohmann::json one = nlohmann::json::object();
        one["surface"] = info.Surface;
        one["scope"] = info.Scope;
        one["textBytes"] = info.TextBytes;
        one["updatedUnixMs"] = info.UpdatedUnixMs;
        items.push_back(std::move(one));
    }
    return CommandResult::Success(PaginateJsonArray(items, args.value("limit", 50), args.value("offset", 0)));
}

} // namespace

void RegisterDraftCommands(CommandRegistry& reg) {
    {
        Command c = MakeCommand("draft.save",
                                "Keep an unsent issue for the Create issue window, which shows it at once or when next "
                                "opened. Nothing is sent to the tracker. Fails when the window already keeps a draft "
                                "or the app keeps as many as it can.",
                                SaveDraft);
        c.Description = "Returns {saved: true}. The window says that a command saved the text. It is kept on disk like "
                        "text typed in the window, until the "
                        "issue is created or the user clears it.\n"
                        "Example: draft.save --summary=\"Crash on start\" --description=\"Steps: ...\"";
        c.Params = {
            PString("summary", "The issue's summary, up to 1023 bytes. At least one of the two texts is needed."),
            PString("description", "The issue's description, up to 65535 bytes."),
        };
        c.Idempotent = false; // a second call finds the first one's draft and fails
        reg.Register(std::move(c));
    }
    {
        Command c = MakeCommand("draft.list",
                                "List the unsent texts the app keeps: which text box, what it is about, size and "
                                "time. The texts themselves are never returned.",
                                ListDrafts);
        c.Description = "Returns a page {items: [{surface, scope, textBytes, updatedUnixMs}], ...}. Some entries are "
                        "notes about another one, such as quickcreate.saved_by_command.";
        c.Params = {
            PInt("limit", "Max items.", 50),
            PInt("offset", "Pagination offset.", 0),
        };
        reg.Register(std::move(c));
    }
}

} // namespace cmd
} // namespace smatchet
