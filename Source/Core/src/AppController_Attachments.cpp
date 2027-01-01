#include "AppController.h"

#include "AppControllerImpl.h"
#include "AttachmentAppUpdateService.h"
#include "AttachmentStagingTickets.h"
#include "ClipboardAttachmentSource.h"
#include "Config/TunableLimits.h"
#include "ITrackerBackend.h"
#include "ITrackerIssueMutations.h"
#include "LuaAutomationHost.h" // AppControllerImpl.h holds a unique_ptr<LuaAutomationHost>

#include <atomic>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <utility>
#include <vector>

// AppController attachment surface — thin delegators forwarding into AttachmentAppUpdateService
// (AppController god-object decomposition Phase 4). The full implementation (download path,
// host-handler selection, temp-file helpers) moved verbatim into AttachmentAppUpdateService.cpp; the
// public signatures are preserved so the UI / command / grid call sites compile unchanged.

void AppController::ShowAttachmentCollection(const std::vector<AttachmentDescriptor>& attachments) {
    attachmentAppUpdate_->ShowAttachmentCollection(attachments);
}

AttachmentOpenOutcome AppController::OpenAttachment(const std::string& url, const std::string& filename,
                                                    const std::string& mimeType) {
    return attachmentAppUpdate_->OpenAttachment(url, filename, mimeType);
}

bool AppController::OpenAttachmentInSystemViewer(const std::string& url, const std::string& filename,
                                                 const std::string& mimeType, std::string* outError,
                                                 bool* outFellBackToUrl, std::string* outRevealMessage) {
    return attachmentAppUpdate_->OpenAttachmentInSystemViewer(url, filename, mimeType, outError, outFellBackToUrl,
                                                              outRevealMessage);
}

bool AppController::DownloadAttachmentForPreview(const std::string& url, const std::string& filename,
                                                 const std::string& mimeType, std::string* outError) {
    return attachmentAppUpdate_->DownloadAttachmentForPreview(url, filename, mimeType, outError);
}

// ---- IAppAttachmentStaging: tickets over the staging store (plan input-ux-w3-attachments-drop-paste, S5) ----------

namespace {

// The worker-side half of the tickets, over this app's staging store and clipboard source.
class AppStagingTicketBackend final : public smatchet::staging::IStagingTicketBackend {
  public:
    AppStagingTicketBackend(AppController::Impl& impl, const std::atomic<bool>* cancel)
        : impl_(impl), cancel_(cancel) {}

    smatchet::staging::StageResult StageFromPath(const std::string& srcUtf8,
                                                 smatchet::staging::StageOrigin origin) override {
        if (!impl_.attachmentStaging_) {
            return NotReady();
        }
        return impl_.attachmentStaging_->StageFromPath(srcUtf8, origin, cancel_);
    }
    smatchet::staging::StageResult StageFromBytes(const std::vector<unsigned char>& bytes, const std::string& fileName,
                                                  smatchet::staging::StageOrigin origin) override {
        if (!impl_.attachmentStaging_) {
            return NotReady();
        }
        return impl_.attachmentStaging_->StageFromBytes(bytes, fileName, origin);
    }
    bool Resolve(const std::string& stagedId, std::string& outAbsPath, std::uint64_t& outSizeBytes) override {
        std::shared_future<void> hold;
        {
            std::lock_guard<std::mutex> lock(impl_.resolveHoldMutex_);
            hold = impl_.resolveHold_;
        }
        if (hold.valid()) {
            hold.wait(); // tests only, on the staging worker
        }
        return impl_.attachmentStaging_ && impl_.attachmentStaging_->Resolve(stagedId, outAbsPath, outSizeBytes);
    }
    void RemoveIfUnreferenced(const std::string& stagedId) override {
        if (!impl_.attachmentStaging_) {
            return;
        }
        // When the queues cannot be read the sweep removes it, once nothing names it.
        impl_.stagedLeases_.DeleteUnused(
            {stagedId}, [this](std::set<std::string>& named) { return impl_.CollectStagedReferences(named); },
            [this](const std::string& id) { impl_.attachmentStaging_->Remove(id); });
    }
    smatchet::ClipboardReadResult ReadClipboard(const smatchet::ClipboardReadLimits& limits) override {
        std::shared_ptr<smatchet::IClipboardAttachmentSource> source;
        {
            std::lock_guard<std::mutex> lock(impl_.clipboardSourceMutex_);
            source = impl_.clipboardSource_;
        }
        return source ? source->Read(limits) : smatchet::ClipboardReadResult();
    }

  private:
    static smatchet::staging::StageResult NotReady() {
        smatchet::staging::StageResult r;
        r.Error = "Attachments cannot be prepared right now.";
        return r;
    }
    AppController::Impl& impl_;
    const std::atomic<bool>* cancel_;
};

} // namespace

void AppController::InitAttachmentStagingTickets_() {
    if (impl_->stagingTickets_) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(impl_->clipboardSourceMutex_);
        if (!impl_->clipboardSource_) {
            impl_->clipboardSource_ = smatchet::MakePlatformClipboardAttachmentSource();
        }
    }
    impl_->stagingTicketBackend_ = std::make_unique<AppStagingTicketBackend>(*impl_, backgroundTasks_.ShutdownFlag());
    impl_->stagingTickets_ = std::make_unique<smatchet::staging::AttachmentStagingTickets>(
        *impl_->stagingTicketBackend_, [this](std::function<void()> task) { LaunchBackgroundTask(std::move(task)); });
}

std::uint64_t AppController::StageFilesAsync(const std::vector<std::string>& sourcePathsUtf8,
                                             smatchet::staging::StageOrigin origin) {
    if (!impl_->stagingTickets_) {
        return 0; // PollStaged reads an unknown ticket as done with nothing staged
    }
    const auto maxFiles = static_cast<std::size_t>(smatchet::limits::Get().AttachmentUploadMaxFiles);
    return impl_->stagingTickets_->StageFiles(sourcePathsUtf8, origin, maxFiles);
}

std::uint64_t AppController::StageClipboardAsync() {
    return impl_->stagingTickets_
               ? impl_->stagingTickets_->StageClipboard(smatchet::staging::ClipboardLimitsFromTunables())
               : 0;
}

bool AppController::PollStaged(std::uint64_t ticket, std::vector<StagedAttachmentEvent>& out) {
    if (!impl_->stagingTickets_) {
        out.clear();
        return true;
    }
    return impl_->stagingTickets_->Poll(ticket, out);
}

std::uint64_t AppController::ResolveStagedAsync(const std::vector<std::string>& stagedIds) {
    return impl_->stagingTickets_ ? impl_->stagingTickets_->Resolve(stagedIds) : 0;
}

void AppController::DiscardStaged(const std::vector<std::string>& stagedIds) {
    if (impl_->stagingTickets_) {
        impl_->stagingTickets_->Discard(stagedIds);
    }
}

smatchet::ClipboardAttachmentProbe AppController::ProbeClipboard() const {
    std::shared_ptr<smatchet::IClipboardAttachmentSource> source;
    {
        std::lock_guard<std::mutex> lock(impl_->clipboardSourceMutex_);
        source = impl_->clipboardSource_;
    }
    return source ? source->Probe() : smatchet::ClipboardAttachmentProbe();
}

bool AppController::FocusedBackendSupportsAttachments() const {
    const std::shared_ptr<ITrackerBackend> backend = std::atomic_load(&focusedContext().Backend);
    ITrackerIssueMutations* const mutations = backend ? backend->Mutations() : nullptr;
    return mutations != nullptr && mutations->SupportsAttachments();
}

void AppController::SetClipboardAttachmentSourceForTests(std::unique_ptr<smatchet::IClipboardAttachmentSource> source) {
    std::lock_guard<std::mutex> lock(impl_->clipboardSourceMutex_);
    impl_->clipboardSource_ = std::move(source);
}

void AppController::HoldStagedResolveForTests(std::shared_future<void> gate) {
    std::lock_guard<std::mutex> lock(impl_->resolveHoldMutex_);
    impl_->resolveHold_ = std::move(gate);
}
