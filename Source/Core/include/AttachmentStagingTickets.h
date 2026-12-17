#pragma once

// The tickets behind IAppAttachmentStaging (plan input-ux-w3-attachments-drop-paste, contract 10, slice S5). The UI
// thread starts a ticket and polls it each frame; the copy, the hash and the clipboard read run on a worker the
// owner launches. Kept apart from AppController so the bookkeeping and the clipboard mapping are unit-tested.

#include "AttachmentStagingStore.h"
#include "ClipboardAttachmentSource.h"
#include "Interfaces/IAppAttachmentStaging.h"

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace smatchet {
namespace staging {

/// The worker-side calls a ticket makes. AppController implements it over its staging store and clipboard source.
class IStagingTicketBackend {
  public:
    virtual ~IStagingTicketBackend() = default;
    virtual StageResult StageFromPath(const std::string& srcUtf8, StageOrigin origin) = 0;
    virtual StageResult StageFromBytes(const std::vector<unsigned char>& bytes, const std::string& fileName,
                                       StageOrigin origin) = 0;
    virtual bool Resolve(const std::string& stagedId, std::string& outAbsPath, std::uint64_t& outSizeBytes) = 0;
    /// Deletes the copy unless a queued or failed row still names it.
    virtual void RemoveIfUnreferenced(const std::string& stagedId) = 0;
    virtual ClipboardReadResult ReadClipboard(const ClipboardReadLimits& limits) = 0;
};

/// The clipboard limits from the tunables: the file count and the per-file size of an upload, and the image caps.
ClipboardReadLimits ClipboardLimitsFromTunables();

class AttachmentStagingTickets {
  public:
    /// Runs a task on a worker. Once the app is closing it may drop the task (a ticket then stays pending, which no
    /// one polls any more) or throw (the ticket finishes at once with an error).
    using Launcher = std::function<void(std::function<void()>)>;

    /// `backend` must outlive every task this launches (the owner joins its workers first).
    AttachmentStagingTickets(IStagingTicketBackend& backend, Launcher launch);

    /// At most `maxFiles` are staged; each one past it is reported as refused.
    std::uint64_t StageFiles(const std::vector<std::string>& sourcePathsUtf8, StageOrigin origin, std::size_t maxFiles);
    std::uint64_t StageClipboard(const ClipboardReadLimits& limits);
    std::uint64_t Resolve(const std::vector<std::string>& stagedIds);
    void Discard(const std::vector<std::string>& stagedIds);
    bool Poll(std::uint64_t ticket, std::vector<StagedAttachmentEvent>& out);

  private:
    struct Ticket {
        bool Done = false;
        std::vector<StagedAttachmentEvent> Events;
    };
    struct State {
        std::mutex Mutex;
        std::uint64_t NextTicket = 1;
        std::map<std::uint64_t, Ticket> Tickets;
    };
    std::uint64_t Start(std::function<std::vector<StagedAttachmentEvent>()> work);

    IStagingTicketBackend& backend_;
    Launcher launch_;
    std::shared_ptr<State> state_;
};

} // namespace staging
} // namespace smatchet
