#include "Ui/SmatchetAttachmentChips.h"

#include "AttachmentCachePure.h"
#include "ClipboardImagePure.h"
#include "Interfaces/IAppAttachmentStaging.h"
#include "SmatchetLocalization.h"
#include "SmatchetLocalizedImGui.h"
#include "SmatchetTheme.h"
#include "SmatchetToast.h"

#include "imgui.h"

#include <algorithm>
#include <utility>

namespace smatchet {
namespace ui {

namespace {

constexpr std::size_t kMaxNameBytes = 36;
constexpr std::size_t kKeptBytesEachSide = 16;
constexpr float kChipStripHeight = 54.0f;

// Back up from `pos` to the start of a UTF-8 sequence, so a cut never splits a character.
std::size_t CharStart(const std::string& s, std::size_t pos) {
    while (pos > 0 && pos < s.size() && (static_cast<unsigned char>(s[pos]) & 0xC0) == 0x80) {
        --pos;
    }
    return pos;
}

std::string FormatBytes(std::uint64_t bytes) {
    constexpr std::uint64_t kKiB = 1024;
    if (bytes < kKiB) {
        return std::to_string(bytes) + " B";
    }
    if (bytes < kKiB * kKiB) {
        return std::to_string(bytes / kKiB) + " KB";
    }
    return std::to_string(bytes / (kKiB * kKiB)) + " MB";
}

std::string BaseName(const std::string& pathUtf8) {
    const std::size_t slash = pathUtf8.find_last_of("/\\");
    return attachments::SanitizeFileName(slash == std::string::npos ? pathUtf8 : pathUtf8.substr(slash + 1));
}

std::string PreparingLabel(const std::vector<std::string>& paths) {
    if (paths.size() == 1) {
        return BaseName(paths[0]);
    }
    return SmatchetLocalization::Format("attachments.chip.preparing_many", "%zu files", paths.size());
}

const std::string& LabelFor(AttachmentChipStrip& strip, const StagedAttachment& file) {
    const std::string& key = file.StagedId.empty() ? file.AbsPath : file.StagedId;
    auto it = strip.Labels.find(key);
    if (it == strip.Labels.end()) {
        it = strip.Labels.emplace(key, ChipLabel(file.FileName, file.SizeBytes)).first;
    }
    return it->second;
}

StagedAttachment FileFrom(const StagedAttachmentEvent& event) {
    StagedAttachment file;
    file.StagedId = event.StagedId;
    file.AbsPath = event.AbsPath;
    file.FileName = event.FileName;
    file.SizeBytes = event.SizeBytes;
    file.Sha256 = event.Sha256;
    return file;
}

bool HasStagedId(const std::vector<StagedAttachment>& files, const std::string& stagedId) {
    return std::any_of(files.begin(), files.end(),
                       [&stagedId](const StagedAttachment& f) { return f.StagedId == stagedId; });
}

// The same file picked or dropped again: same name and same bytes as one already attached.
bool HasSameFile(const std::vector<StagedAttachment>& files, const StagedAttachmentEvent& event) {
    return !event.Sha256.empty() && std::any_of(files.begin(), files.end(), [&event](const StagedAttachment& f) {
        return f.Sha256 == event.Sha256 && f.FileName == event.FileName;
    });
}

// A chip's remove button: Tab reaches it, Enter or a click presses it.
bool RemoveButton(const char* label, const char* tooltipKey, const char* tooltipFallback) {
    const bool pressed = ImGui::SmallButton(label);
    if (ImGui::IsItemHovered() || ImGui::IsItemFocused()) {
        SmatchetLocalizedImGui::SetTooltip("%s", SmatchetLocalization::T(tooltipKey, tooltipFallback));
    }
    return pressed;
}

void ChipGap() {
    ImGui::SameLine();
    ImGui::Dummy(ImVec2(8.0f, 1.0f));
    ImGui::SameLine();
}

void DrawReadyChips(IAppAttachmentStaging& staging, AttachmentChipStrip& strip, std::vector<StagedAttachment>& files) {
    for (std::size_t i = 0; i < files.size();) {
        ImGui::PushID(static_cast<int>(i));
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(LabelFor(strip, files[i]).c_str());
        ImGui::SameLine();
        if (RemoveButton("x##rma", "attachments.chip.remove", "Remove this attachment")) {
            if (!files[i].StagedId.empty()) {
                if (strip.Hold) {
                    strip.Hold->LetGo(files[i].StagedId); // first: a held copy is not deleted
                }
                staging.DiscardStaged({files[i].StagedId});
            }
            files.erase(files.begin() + static_cast<std::ptrdiff_t>(i));
            ImGui::PopID();
            continue;
        }
        ChipGap();
        ImGui::PopID();
        ++i;
    }
}

void DrawPendingChips(AttachmentChipStrip& strip) {
    for (std::size_t i = 0; i < strip.Pending.size();) {
        ImGui::PushID(static_cast<int>(1000 + i));
        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("%s %s", strip.Pending[i].Label.c_str(),
                            SmatchetLocalization::T("attachments.chip.preparing", "(preparing...)"));
        ImGui::SameLine();
        if (RemoveButton("x##rmp", "attachments.chip.remove", "Remove this attachment")) {
            strip.Orphaned.push_back(strip.Pending[i].Ticket); // discarded when its copy lands
            strip.Pending.erase(strip.Pending.begin() + static_cast<std::ptrdiff_t>(i));
            ImGui::PopID();
            continue;
        }
        ChipGap();
        ImGui::PopID();
        ++i;
    }
}

void DrawFailedChips(AttachmentChipStrip& strip) {
    for (std::size_t i = 0; i < strip.Failures.size();) {
        ImGui::PushID(static_cast<int>(2000 + i));
        ImGui::AlignTextToFramePadding();
        const AttachmentChipStrip::Failed& failed = strip.Failures[i];
        ImGui::TextColored(SmatchetTheme::GetActiveSemanticColors().ErrorText, "%s: %s",
                           failed.Label.empty()
                               ? SmatchetLocalization::T("attachments.chip.not_attached", "Not attached")
                               : failed.Label.c_str(),
                           failed.Error.c_str());
        ImGui::SameLine();
        if (RemoveButton("x##rmf", "attachments.chip.dismiss", "Dismiss")) {
            strip.Failures.erase(strip.Failures.begin() + static_cast<std::ptrdiff_t>(i));
            ImGui::PopID();
            continue;
        }
        ChipGap();
        ImGui::PopID();
        ++i;
    }
}

} // namespace

void ToastAttachmentsUnsupported() {
    SmatchetToastManager::Instance().Push(
        SmatchetLocalization::T("attachments.toast.title", "Attachments"),
        SmatchetLocalization::T("attachments.unsupported",
                                "This tracker does not accept attachments from Smatchet yet"),
        ToastType::Warning, 5000);
}

void ToastAttachmentsWaitForSend() {
    SmatchetToastManager::Instance().Push(
        SmatchetLocalization::T("attachments.toast.title", "Attachments"),
        SmatchetLocalization::T("attachments.wait_send",
                                "Not added: wait until the send finishes, then add the files again"),
        ToastType::Warning, 5000);
}

std::string ChipLabel(const std::string& fileName, std::uint64_t sizeBytes) {
    std::string name = attachments::SanitizeFileName(fileName);
    if (name.size() > kMaxNameBytes) {
        const std::size_t headEnd = CharStart(name, kKeptBytesEachSide);
        const std::size_t tailStart = CharStart(name, name.size() - kKeptBytesEachSide);
        name.replace(headEnd, tailStart - headEnd, "...");
    }
    return name + " (" + FormatBytes(sizeBytes) + ")";
}

void StageChipFiles(IAppAttachmentStaging& staging, AttachmentChipStrip& strip, const std::vector<std::string>& paths,
                    staging::StageOrigin origin) {
    if (paths.empty()) {
        return;
    }
    AttachmentChipStrip::Preparing chip;
    chip.Ticket = staging.StageFilesAsync(paths, origin);
    chip.Label = PreparingLabel(paths);
    strip.Pending.push_back(std::move(chip));
}

void StageChipClipboard(IAppAttachmentStaging& staging, AttachmentChipStrip& strip) {
    AttachmentChipStrip::Preparing chip;
    chip.Ticket = staging.StageClipboardAsync();
    chip.Label = SmatchetLocalization::T("attachments.chip.pasted", "Pasted");
    strip.Pending.push_back(std::move(chip));
}

void DrainOrphanTickets(IAppAttachmentStaging& staging, std::vector<std::uint64_t>& tickets) {
    std::vector<StagedAttachmentEvent> events;
    for (std::size_t i = 0; i < tickets.size();) {
        if (!staging.PollStaged(tickets[i], events)) {
            ++i;
            continue;
        }
        std::vector<std::string> ids;
        for (const StagedAttachmentEvent& event : events) {
            if (event.Ok) {
                ids.push_back(event.StagedId);
            }
        }
        staging.DiscardStaged(ids);
        tickets.erase(tickets.begin() + static_cast<std::ptrdiff_t>(i));
    }
}

void PollChips(IAppAttachmentStaging& staging, AttachmentChipStrip& strip, std::vector<StagedAttachment>& files) {
    DrainOrphanTickets(staging, strip.Orphaned);
    std::vector<StagedAttachmentEvent> events;
    for (std::size_t i = 0; i < strip.Pending.size();) {
        if (!staging.PollStaged(strip.Pending[i].Ticket, events)) {
            ++i;
            continue;
        }
        std::vector<std::string> repeats;
        for (const StagedAttachmentEvent& event : events) {
            if (event.Ok && HasStagedId(files, event.StagedId)) {
                continue;
            }
            if (event.Ok && HasSameFile(files, event)) {
                repeats.push_back(event.StagedId); // attached once already: drop this second copy
            } else if (event.Ok) {
                files.push_back(FileFrom(event));
            } else {
                strip.Failures.push_back({attachments::SanitizeFileName(event.FileName), event.Error});
            }
        }
        if (!repeats.empty()) {
            staging.DiscardStaged(repeats);
        }
        strip.Pending.erase(strip.Pending.begin() + static_cast<std::ptrdiff_t>(i));
    }
}

bool FilePastePressed(const IAppAttachmentStaging& staging, bool attachmentsSupported) {
    if (!ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_V) &&
        !ImGui::IsKeyChordPressed(ImGuiMod_Shift | ImGuiKey_Insert)) {
        return false;
    }
    const PasteRoute route = DecidePasteRoute(staging.ProbeClipboard());
    if (route != PasteRoute::Files && route != PasteRoute::Image) {
        return false;
    }
    if (!attachmentsSupported) {
        ToastAttachmentsUnsupported();
        return false;
    }
    return true;
}

bool AnyChipPreparing(const AttachmentChipStrip& strip) { return !strip.Pending.empty(); }

float ChipStripHeight() { return kChipStripHeight + ImGui::GetStyle().ItemSpacing.y; }

bool DrawChipStrip(const char* id, IAppAttachmentStaging& staging, AttachmentChipStrip& strip,
                   std::vector<StagedAttachment>& files, bool disabled) {
    if (files.empty() && strip.Pending.empty() && strip.Failures.empty()) {
        return false;
    }
    if (disabled) {
        ImGui::BeginDisabled();
    }
    // Flattened, so Tab goes from the fields around the strip to a chip's remove button and back.
    ImGui::BeginChild(id, ImVec2(0.0f, kChipStripHeight), ImGuiChildFlags_Borders | ImGuiChildFlags_NavFlattened,
                      ImGuiWindowFlags_HorizontalScrollbar);
    DrawReadyChips(staging, strip, files);
    DrawPendingChips(strip);
    DrawFailedChips(strip);
    ImGui::EndChild();
    if (disabled) {
        ImGui::EndDisabled();
    }
    return true;
}

void ForgetChips(AttachmentChipStrip& strip) {
    // A ticket still preparing cannot have been handed off (the surface waits for it), so it is discarded on arrival.
    for (const AttachmentChipStrip::Preparing& chip : strip.Pending) {
        strip.Orphaned.push_back(chip.Ticket);
    }
    strip.Pending.clear();
    strip.Failures.clear();
    strip.Labels.clear();
    strip.Hold.reset();
}

void DiscardChips(IAppAttachmentStaging& staging, AttachmentChipStrip& strip, std::vector<StagedAttachment>& files) {
    std::vector<std::string> ids;
    for (const StagedAttachment& file : files) {
        if (!file.StagedId.empty()) {
            ids.push_back(file.StagedId);
        }
    }
    strip.Hold.reset(); // first: a held copy is not deleted
    staging.DiscardStaged(ids);
    files.clear();
    ForgetChips(strip);
}

} // namespace ui
} // namespace smatchet
