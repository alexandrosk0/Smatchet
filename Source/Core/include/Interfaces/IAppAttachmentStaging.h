#ifndef SMATCHET_INTERFACES_IAPP_ATTACHMENT_STAGING_H
#define SMATCHET_INTERFACES_IAPP_ATTACHMENT_STAGING_H

// Narrow facet for staging the files a user attaches to a new issue or a comment (plan
// input-ux-w3-attachments-drop-paste, contract 10). AppController implements it; a draft or comment surface
// depends on this instead of the full AppController.h.
//
// Every call returns at once on the UI thread: copying, hashing and reading the clipboard run on a worker, and the
// surface polls its ticket each frame. A staged file belongs to the draft or composer until it is submitted; after a
// submit the surface only forgets its ids and never calls DiscardStaged (contract 7, "Who owns a staged file").

#include "AttachmentStagingPure.h"
#include "ClipboardImagePure.h"

#include <cstdint>
#include <string>
#include <vector>

/// One file staged, resolved, or refused.
struct StagedAttachmentEvent {
    std::string StagedId;
    std::string AbsPath; ///< the staged copy; empty when !Ok
    std::string FileName;
    std::uint64_t SizeBytes = 0;
    std::string Sha256; ///< of the staged copy; a draft keeps it so a later upload can check the copy
    bool Ok = false;
    std::string Error; ///< user-readable, never a source path
};

class IAppAttachmentStaging {
  public:
    virtual ~IAppAttachmentStaging() = default;

    /// Copy each file into the staging store. `StageOrigin::Picker` lets a network (UNC) path through, so only the
    /// native file-picker path passes it; a drop passes Drop. No disk access on the calling thread.
    virtual std::uint64_t StageFilesAsync(const std::vector<std::string>& sourcePathsUtf8,
                                          smatchet::staging::StageOrigin origin) = 0;
    /// Read the copied files or the image on the clipboard on a worker and stage them. A clipboard with nothing to
    /// attach finishes with no event.
    virtual std::uint64_t StageClipboardAsync() = 0;
    /// True once `ticket` is done; `out` then gets one event per file (or one error). A finished ticket is reported
    /// once; an unknown ticket reads as done with no events.
    virtual bool PollStaged(std::uint64_t ticket, std::vector<StagedAttachmentEvent>& out) = 0;
    /// Check on a worker that each staged copy is still there (restoring a saved comment's files). An event carries
    /// the id, path and size only: the chip keeps the name and hash it saved.
    virtual std::uint64_t ResolveStagedAsync(const std::vector<std::string>& stagedIds) = 0;
    /// Delete staged copies the user removed from a draft or composer that was never submitted. A copy a queued or
    /// failed row still names is kept. Runs on a worker.
    virtual void DiscardStaged(const std::vector<std::string>& stagedIds) = 0;
    /// Which formats the clipboard offers; format checks only, no data is read.
    virtual smatchet::ClipboardAttachmentProbe ProbeClipboard() const = 0;
    /// Whether the focused pane's tracker takes attachments.
    virtual bool FocusedBackendSupportsAttachments() const = 0;
};

#endif // SMATCHET_INTERFACES_IAPP_ATTACHMENT_STAGING_H
