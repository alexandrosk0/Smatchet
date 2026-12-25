// The staged-attachment chip strip shared by the new-issue draft row and the comments window (plan
// input-ux-w3-attachments-drop-paste, item 28). A chip shows a file's name, size and state: preparing while its
// copy is made, ready, or failed with the reason; each has a remove button reachable with Tab.
//
// The ready files are the caller's own list (a draft's StagedAttachments), so a draft restored with files shows them
// as it is. This strip adds what that list cannot hold: the tickets still preparing, the files that failed, and each
// chip's label, built once when the file is staged rather than every frame.
//
// UI thread only. Every disk access runs on a worker behind IAppAttachmentStaging.

#pragma once

#include "AttachmentStagingPure.h"
#include "StagedCopyLeases.h"
#include "Tracker/IssueDraft.h"

#include <cstdint>
#include <map>
#include <string>
#include <vector>

class IAppAttachmentStaging;

namespace smatchet {
namespace ui {

struct AttachmentChipStrip {
    struct Preparing {
        std::uint64_t Ticket = 0;
        std::string Label;
    };
    struct Failed {
        std::string Label;
        std::string Error;
    };
    std::vector<Preparing> Pending;
    std::vector<Failed> Failures;
    /// Tickets whose files arrive after the user discarded the surface: each is discarded as it lands.
    std::vector<std::uint64_t> Orphaned;
    /// Chip label by staged id (or by path for a file with none), built once.
    std::map<std::string, std::string> Labels;
    /// After a failed create: keeps the draft's staged copies from being deleted by the replay of another row that
    /// shares them (IssueCreateResult::StagedLease). Ends for one file with its chip, and for all with the strip.
    staging::StagedCopyLeases::Lease Hold;
};

/// Starts copying `paths` into the store: one preparing chip until the copies land. `StageOrigin::Picker` only from
/// the native file picker.
void StageChipFiles(IAppAttachmentStaging& staging, AttachmentChipStrip& strip, const std::vector<std::string>& paths,
                    staging::StageOrigin origin);
/// Starts reading the clipboard's files or image into the store: one preparing chip until it is read.
void StageChipClipboard(IAppAttachmentStaging& staging, AttachmentChipStrip& strip);
/// Call once a frame: a finished ticket's staged files join `files`, its refusals become failed chips, and an orphaned
/// ticket's files are discarded.
void PollChips(IAppAttachmentStaging& staging, AttachmentChipStrip& strip, std::vector<StagedAttachment>& files);
bool AnyChipPreparing(const AttachmentChipStrip& strip);
/// The height DrawChipStrip takes when it draws: the strip and the spacing after it.
float ChipStripHeight();
/// Draws the strip under the current cursor. A removed ready file is discarded (DiscardStaged); a removed failed chip
/// is only forgotten. Returns true when anything is drawn.
bool DrawChipStrip(const char* id, IAppAttachmentStaging& staging, AttachmentChipStrip& strip,
                   std::vector<StagedAttachment>& files, bool disabled);
/// Polls each ticket in `tickets` (files being prepared that nothing will show any more): the copies of one that has
/// landed are discarded and it leaves the list.
void DrainOrphanTickets(IAppAttachmentStaging& staging, std::vector<std::uint64_t>& tickets);
/// The surface handed its files off (submitted or queued): forget them and never discard them.
void ForgetChips(AttachmentChipStrip& strip);
/// The surface was discarded before any hand-off: discard every staged file in `files` and every file still being
/// prepared, then forget them. `files` is cleared.
void DiscardChips(IAppAttachmentStaging& staging, AttachmentChipStrip& strip, std::vector<StagedAttachment>& files);
/// Ctrl+V or Shift+Insert was pressed this frame with copied files or an image, and no text, on the clipboard (text
/// wins: ImGui pastes it). Call right after the text field that has the caret. On a tracker that takes no attachments
/// it says so with a toast and returns false.
bool FilePastePressed(const IAppAttachmentStaging& staging, bool attachmentsSupported);
/// A drop or paste on a surface whose tracker takes no attachments: say so, so the file is not lost silently.
void ToastAttachmentsUnsupported();
/// A drop while the surface is sending: say to try again once it is done.
void ToastAttachmentsWaitForSend();
/// "name (12 KB)", the name shortened in the middle past 36 bytes.
std::string ChipLabel(const std::string& fileName, std::uint64_t sizeBytes);

} // namespace ui
} // namespace smatchet
