// attach.* — open / preview-download a ticket attachment.

#include "BuiltinCommands_Internal.h"

#include "Commands/Command.h"
#include "Commands/CommandRegistry.h"
#include "ExternalUrlPolicyPure.h"

// fan-in Phase 5: depend on the narrow IAppAttachments facet, not the full AppController.h.
#include "Interfaces/IAppAttachments.h"
#include <nlohmann/json.hpp> // this TU constructs nlohmann::json directly.

#include "SmatchetLocalization.h"
#include "Ui/ToastHistoryPure.h" // ToastType

#include <string>
#include <utility>

namespace smatchet {
namespace cmd {

using builtin_detail::BlockingCommand;
using builtin_detail::MakeCommand;
using builtin_detail::OutcomeToast;
using builtin_detail::PString;
using builtin_detail::RunOffUiThread;

namespace {

// Success when the link policy allows `url`. The open would refuse it anyway, but a caller off the UI thread
// would only find that in the log.
CommandResult CheckAttachmentLink(const std::string& url) {
    std::string launchUrl;
    const urlpolicy::ExternalUrlCheck check = urlpolicy::PrepareExternalUrlForLaunch(url, launchUrl);
    if (check.verdict == urlpolicy::ExternalUrlVerdict::Allowed) {
        return CommandResult::Success({});
    }
    const std::string reason = urlpolicy::ExternalUrlVerdictName(check.verdict);
    return CommandResult::Failure(ErrorCode::ValidationError, "The attachment link was not opened: " + reason + ".",
                                  "Pass a complete https:// or http:// URL.");
}

// `opened` is false when the file is only shown in its folder; `outcome` names what the user sees.
CommandResult OpenedResult(AttachmentOpenOutcome outcome) {
    switch (outcome) {
    case AttachmentOpenOutcome::OpenedInViewer:
        return CommandResult::Success({{"opened", true}, {"outcome", "viewer"}});
    case AttachmentOpenOutcome::OpenedInBrowser:
        return CommandResult::Success({{"opened", true}, {"outcome", "browser"}});
    case AttachmentOpenOutcome::ShownInFolder:
        return CommandResult::Success({{"opened", false}, {"outcome", "folder"}});
    case AttachmentOpenOutcome::NotOpened:
        break;
    }
    return CommandResult::Failure(ErrorCode::HandlerError, "The attachment could not be opened. See the log.");
}

} // namespace

// Downloads from the tracker, off the UI thread.
static CommandResult StartPreviewDownload(IAppAttachments& app, const CommandContext& ctx, const nlohmann::json& args) {
    const std::string url = args.value("url", std::string());
    const std::string filename = args.value("filename", std::string());
    const std::string mime = args.value("mimeType", std::string());
    IAppAttachments* const appPtr = &app;
    BlockingCommand command;
    command.Name = "attach.download_preview";
    command.Title = SmatchetLocalization::T("cmdpalette.preview_title", "Attachment preview");
    command.Work = [appPtr, url, filename, mime]() {
        std::string err;
        if (!appPtr->DownloadAttachmentForPreview(url, filename, mime, &err)) {
            return CommandResult::Failure(ErrorCode::HandlerError, "Download failed: " + err);
        }
        return CommandResult::Success({{"ok", true}});
    };
    command.Describe = [filename, title = command.Title](const nlohmann::json&) {
        return OutcomeToast{title,
                            SmatchetLocalization::Format("cmdpalette.preview_done", "Downloaded %s", filename.c_str()),
                            ToastType::Success};
    };
    return RunOffUiThread(ctx, std::move(command));
}

void RegisterAttachCommands(CommandRegistry& reg, IAppAttachments& app) {
    {
        Command c = MakeCommand("attach.open", "Open a ticket attachment (downloads then launches viewer).",
                                [&app](const nlohmann::json& args, const CommandContext&) {
                                    const std::string url = args.value("url", std::string());
                                    const std::string filename = args.value("filename", std::string());
                                    const std::string mime = args.value("mimeType", std::string());
                                    CommandResult link = CheckAttachmentLink(url);
                                    if (!link.Ok) {
                                        return link;
                                    }
                                    return OpenedResult(app.OpenAttachment(url, filename, mime));
                                });
        c.Destructive = true;
        c.Params = {
            PString("url", "Attachment URL.", true),
            PString("filename", "Filename for download.", true),
            PString("mimeType", "MIME type (e.g. 'image/png')."),
        };
        reg.Register(std::move(c));
    }

    {
        Command c = MakeCommand("attach.download_preview", "Download an attachment to a local temp file for preview.",
                                [&app](const nlohmann::json& args, const CommandContext& ctx) {
                                    return StartPreviewDownload(app, ctx, args);
                                });
        c.Idempotent = false;
        c.Params = {
            PString("url", "Attachment URL.", true),
            PString("filename", "Local filename.", true),
            PString("mimeType", "MIME type."),
        };
        reg.Register(std::move(c));
    }
}

} // namespace cmd
} // namespace smatchet
