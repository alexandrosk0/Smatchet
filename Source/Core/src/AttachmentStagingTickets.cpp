#include "AttachmentStagingTickets.h"

#include "AttachmentCachePure.h"
#include "AttachmentStagingPure.h"
#include "Config/TunableLimits.h"
#include "Logger.h"

#include <ctime>
#include <exception>
#include <utility>

namespace smatchet {
namespace staging {

namespace {

constexpr std::uint64_t kBytesPerMiB = 1024ULL * 1024ULL;
constexpr std::uint64_t kPixelsPerMegapixel = 1000000ULL;

// The file name in a path, for a message about a file that was not staged. Never the whole path.
std::string DisplayName(const std::string& pathUtf8) {
    const std::size_t slash = pathUtf8.find_last_of("/\\");
    const std::string base = slash == std::string::npos ? pathUtf8 : pathUtf8.substr(slash + 1);
    return smatchet::attachments::SanitizeFileName(base);
}

StagedAttachmentEvent EventFrom(const StageResult& staged, const std::string& sourceName) {
    StagedAttachmentEvent event;
    event.Ok = staged.Ok;
    event.StagedId = staged.StagedId;
    event.AbsPath = staged.AbsPath;
    event.FileName = staged.Ok ? staged.FileName : sourceName;
    event.SizeBytes = staged.SizeBytes;
    event.Sha256 = staged.Sha256;
    event.Error = staged.Error;
    return event;
}

StagedAttachmentEvent Refused(const std::string& fileName, const std::string& error) {
    StagedAttachmentEvent event;
    event.FileName = fileName;
    event.Error = error;
    return event;
}

std::vector<StagedAttachmentEvent> StageClipboardNow(IStagingTicketBackend& backend,
                                                     const ClipboardReadLimits& limits) {
    std::vector<StagedAttachmentEvent> events;
    const ClipboardReadResult read = backend.ReadClipboard(limits);
    switch (read.K) {
    case ClipboardReadResult::Kind::None:
        break;
    case ClipboardReadResult::Kind::Error:
        events.push_back(Refused(std::string(), read.Error));
        break;
    case ClipboardReadResult::Kind::Image: {
        const std::string name = PastedImageFileName(static_cast<std::int64_t>(std::time(nullptr)));
        events.push_back(EventFrom(backend.StageFromBytes(read.PngBytes, name, StageOrigin::Paste), name));
        break;
    }
    case ClipboardReadResult::Kind::Files:
        for (const std::string& path : read.FilePaths) {
            events.push_back(EventFrom(backend.StageFromPath(path, StageOrigin::Paste), DisplayName(path)));
        }
        if (read.SkippedFiles > 0) {
            events.push_back(Refused(std::string(), std::to_string(read.SkippedFiles) +
                                                        " copied file(s) were left out: the path is too long "
                                                        "or not valid."));
        }
        break;
    }
    return events;
}

} // namespace

ClipboardReadLimits ClipboardLimitsFromTunables() {
    const smatchet::limits::LimitsConfig t = smatchet::limits::Get();
    ClipboardReadLimits limits;
    limits.MaxFiles = static_cast<std::size_t>(t.AttachmentUploadMaxFiles);
    limits.MaxImageBytes = static_cast<std::uint64_t>(t.AttachmentUploadMaxMiB) * kBytesPerMiB;
    limits.MaxImageSide = clipboard::kMaxDibSide;
    limits.MaxImagePixels = static_cast<std::uint64_t>(t.ClipboardImageMaxMegapixels) * kPixelsPerMegapixel;
    return limits;
}

AttachmentStagingTickets::AttachmentStagingTickets(IStagingTicketBackend& backend, Launcher launch)
    : backend_(backend), launch_(std::move(launch)), state_(std::make_shared<State>()) {}

std::uint64_t AttachmentStagingTickets::Start(std::function<std::vector<StagedAttachmentEvent>()> work) {
    std::uint64_t ticket = 0;
    {
        std::lock_guard<std::mutex> lock(state_->Mutex);
        ticket = state_->NextTicket++;
        state_->Tickets[ticket] = Ticket();
    }
    const std::shared_ptr<State> state = state_;
    const auto finish = [state, ticket](std::vector<StagedAttachmentEvent> events) {
        std::lock_guard<std::mutex> lock(state->Mutex);
        Ticket& entry = state->Tickets[ticket];
        entry.Events = std::move(events);
        entry.Done = true;
    };
    try {
        launch_([work, finish]() {
            std::vector<StagedAttachmentEvent> events;
            try {
                events = work();
            } catch (const std::exception& ex) {
                LOG_ERROR("AttachmentStagingTickets: staging failed: %s", ex.what());
                events.push_back(Refused(std::string(), "The file could not be prepared."));
            }
            finish(std::move(events));
        });
    } catch (const std::exception& ex) {
        LOG_WARN("AttachmentStagingTickets: no worker for staging: %s", ex.what());
        finish({Refused(std::string(), "Attachments cannot be prepared right now.")});
    }
    return ticket;
}

std::uint64_t AttachmentStagingTickets::StageFiles(const std::vector<std::string>& sourcePathsUtf8, StageOrigin origin,
                                                   std::size_t maxFiles) {
    IStagingTicketBackend& backend = backend_;
    return Start([&backend, sourcePathsUtf8, origin, maxFiles]() {
        std::vector<StagedAttachmentEvent> events;
        for (std::size_t i = 0; i < sourcePathsUtf8.size(); ++i) {
            const std::string name = DisplayName(sourcePathsUtf8[i]);
            if (i >= maxFiles) {
                events.push_back(
                    Refused(name, "More than " + std::to_string(maxFiles) + " files; this one was not attached."));
                continue;
            }
            events.push_back(EventFrom(backend.StageFromPath(sourcePathsUtf8[i], origin), name));
        }
        return events;
    });
}

std::uint64_t AttachmentStagingTickets::StageClipboard(const ClipboardReadLimits& limits) {
    IStagingTicketBackend& backend = backend_;
    return Start([&backend, limits]() { return StageClipboardNow(backend, limits); });
}

std::uint64_t AttachmentStagingTickets::Resolve(const std::vector<std::string>& stagedIds) {
    IStagingTicketBackend& backend = backend_;
    return Start([&backend, stagedIds]() {
        std::vector<StagedAttachmentEvent> events;
        for (const std::string& id : stagedIds) {
            StagedAttachmentEvent event;
            event.StagedId = id;
            event.Ok = backend.Resolve(id, event.AbsPath, event.SizeBytes);
            if (!event.Ok) {
                event.AbsPath.clear();
                event.Error = "The file is no longer available.";
            }
            events.push_back(std::move(event));
        }
        return events;
    });
}

void AttachmentStagingTickets::Discard(const std::vector<std::string>& stagedIds) {
    if (stagedIds.empty()) {
        return;
    }
    IStagingTicketBackend& backend = backend_;
    try {
        launch_([&backend, stagedIds]() {
            for (const std::string& id : stagedIds) {
                backend.RemoveIfUnreferenced(id);
            }
        });
    } catch (const std::exception& ex) {
        // The startup sweep removes the copies once nothing names them.
        LOG_WARN("AttachmentStagingTickets: discarding %zu staged file(s) left to the sweep: %s", stagedIds.size(),
                 ex.what());
    }
}

bool AttachmentStagingTickets::Poll(std::uint64_t ticket, std::vector<StagedAttachmentEvent>& out) {
    std::lock_guard<std::mutex> lock(state_->Mutex);
    const auto it = state_->Tickets.find(ticket);
    if (it == state_->Tickets.end()) {
        out.clear();
        return true;
    }
    if (!it->second.Done) {
        return false;
    }
    out = std::move(it->second.Events);
    state_->Tickets.erase(it);
    return true;
}

} // namespace staging
} // namespace smatchet
