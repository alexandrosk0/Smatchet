// AttachmentStagingTickets (plan input-ux-w3-attachments-drop-paste, contract 10, slice S5): the tickets behind
// IAppAttachmentStaging, driven through a fake backend and a launcher the test runs by hand.

#include "AttachmentStagingTickets.h"

#include <doctest/doctest.h>

#include <functional>
#include <stdexcept>
#include <string>
#include <vector>

using smatchet::ClipboardReadLimits;
using smatchet::ClipboardReadResult;
using smatchet::staging::AttachmentStagingTickets;
using smatchet::staging::StageOrigin;
using smatchet::staging::StageResult;

namespace {

struct FakeBackend : smatchet::staging::IStagingTicketBackend {
    struct StageCall {
        std::string Source; ///< a path, or the name given to bytes
        StageOrigin Origin = StageOrigin::Other;
    };
    std::vector<StageCall> Staged;
    std::vector<std::string> Removed;
    ClipboardReadResult Clipboard;
    ClipboardReadLimits LastLimits;
    std::vector<unsigned char> LastBytes;
    std::string RefusePath; ///< StageFromPath refuses this one

    StageResult StageFromPath(const std::string& srcUtf8, StageOrigin origin) override {
        Staged.push_back({srcUtf8, origin});
        StageResult r;
        if (srcUtf8 == RefusePath) {
            r.Error = "This file is a link.";
            return r;
        }
        r.Ok = true;
        r.StagedId = "id" + std::to_string(Staged.size());
        r.AbsPath = "/staged/" + r.StagedId;
        r.FileName = "copy" + std::to_string(Staged.size()) + ".txt";
        r.SizeBytes = 7;
        r.Sha256 = std::string(64, 'a');
        return r;
    }
    StageResult StageFromBytes(const std::vector<unsigned char>& bytes, const std::string& fileName,
                               StageOrigin origin) override {
        Staged.push_back({fileName, origin});
        LastBytes = bytes;
        StageResult r;
        r.Ok = true;
        r.StagedId = "img";
        r.FileName = fileName;
        r.SizeBytes = bytes.size();
        return r;
    }
    bool Resolve(const std::string& stagedId, std::string& outAbsPath, std::uint64_t& outSizeBytes) override {
        if (stagedId != "kept") {
            return false;
        }
        outAbsPath = "/staged/kept";
        outSizeBytes = 3;
        return true;
    }
    void RemoveIfUnreferenced(const std::string& stagedId) override { Removed.push_back(stagedId); }
    ClipboardReadResult ReadClipboard(const ClipboardReadLimits& limits) override {
        LastLimits = limits;
        return Clipboard;
    }
};

// Holds each task until the test runs it, so a ticket can be polled while its work is still pending.
struct ManualLauncher {
    std::vector<std::function<void()>> Tasks;
    bool Throw = false;
    AttachmentStagingTickets::Launcher Get() {
        return [this](std::function<void()> task) {
            if (Throw) {
                throw std::runtime_error("closing");
            }
            Tasks.push_back(std::move(task));
        };
    }
    void RunAll() {
        std::vector<std::function<void()>> tasks;
        tasks.swap(Tasks);
        for (const auto& task : tasks) {
            task();
        }
    }
};

ClipboardReadLimits SomeLimits() {
    ClipboardReadLimits limits;
    limits.MaxFiles = 5;
    limits.MaxImageBytes = 1000;
    limits.MaxImageSide = 100;
    limits.MaxImagePixels = 10000;
    return limits;
}

} // namespace

TEST_CASE("AttachmentStagingTickets: a ticket is pending until its worker ran, then reported once") {
    FakeBackend backend;
    ManualLauncher launcher;
    AttachmentStagingTickets tickets(backend, launcher.Get());
    const std::uint64_t ticket = tickets.StageFiles({"C:/Users/me/a.txt"}, StageOrigin::Picker, 20);
    CHECK(ticket != 0);
    std::vector<StagedAttachmentEvent> events;
    CHECK_FALSE(tickets.Poll(ticket, events));
    CHECK(backend.Staged.empty()); // nothing touched the disk on the calling thread

    launcher.RunAll();
    REQUIRE(tickets.Poll(ticket, events));
    REQUIRE(events.size() == 1);
    CHECK(events[0].Ok);
    CHECK(events[0].StagedId == "id1");
    CHECK(events[0].AbsPath == "/staged/id1");
    CHECK(events[0].FileName == "copy1.txt");
    CHECK(events[0].SizeBytes == 7);
    CHECK(events[0].Sha256 == std::string(64, 'a'));
    REQUIRE(backend.Staged.size() == 1);
    CHECK(backend.Staged[0].Origin == StageOrigin::Picker);

    std::vector<StagedAttachmentEvent> again;
    CHECK(tickets.Poll(ticket, again)); // a finished ticket is forgotten: done, nothing more
    CHECK(again.empty());
}

TEST_CASE("AttachmentStagingTickets: a refused file is reported by its name, and files past the cap are refused") {
    FakeBackend backend;
    backend.RefusePath = "C:\\Users\\me\\link.txt";
    ManualLauncher launcher;
    AttachmentStagingTickets tickets(backend, launcher.Get());
    const std::uint64_t ticket =
        tickets.StageFiles({"C:\\Users\\me\\link.txt", "/home/me/b.txt", "/home/me/c.txt"}, StageOrigin::Drop, 2);
    launcher.RunAll();
    std::vector<StagedAttachmentEvent> events;
    REQUIRE(tickets.Poll(ticket, events));
    REQUIRE(events.size() == 3);
    CHECK_FALSE(events[0].Ok);
    CHECK(events[0].FileName == "link.txt"); // the name only, never the folder
    CHECK(events[0].Error == "This file is a link.");
    CHECK(events[1].Ok);
    CHECK_FALSE(events[2].Ok);
    CHECK(events[2].FileName == "c.txt");
    CHECK(events[2].Error.find("More than 2 files") != std::string::npos);
    CHECK(backend.Staged.size() == 2); // the file past the cap was never copied
}

TEST_CASE("AttachmentStagingTickets: copied files on the clipboard are staged as a paste") {
    FakeBackend backend;
    backend.Clipboard.K = ClipboardReadResult::Kind::Files;
    backend.Clipboard.FilePaths = {"C:/a.txt", "C:/b.txt"};
    ManualLauncher launcher;
    AttachmentStagingTickets tickets(backend, launcher.Get());
    const std::uint64_t ticket = tickets.StageClipboard(SomeLimits());
    launcher.RunAll();
    std::vector<StagedAttachmentEvent> events;
    REQUIRE(tickets.Poll(ticket, events));
    REQUIRE(events.size() == 2);
    CHECK(events[0].Ok);
    CHECK(events[1].Ok);
    REQUIRE(backend.Staged.size() == 2);
    CHECK(backend.Staged[0].Origin == StageOrigin::Paste);
    CHECK(backend.Staged[1].Origin == StageOrigin::Paste);
    CHECK(backend.LastLimits.MaxFiles == 5);
    CHECK(backend.LastLimits.MaxImagePixels == 10000);
}

TEST_CASE("AttachmentStagingTickets: copied files the clipboard could not list are reported") {
    FakeBackend backend;
    backend.Clipboard.K = ClipboardReadResult::Kind::Files;
    backend.Clipboard.FilePaths = {"C:/a.txt"};
    backend.Clipboard.SkippedFiles = 2;
    ManualLauncher launcher;
    AttachmentStagingTickets tickets(backend, launcher.Get());
    const std::uint64_t ticket = tickets.StageClipboard(SomeLimits());
    launcher.RunAll();
    std::vector<StagedAttachmentEvent> events;
    REQUIRE(tickets.Poll(ticket, events));
    REQUIRE(events.size() == 2);
    CHECK(events[0].Ok);
    CHECK_FALSE(events[1].Ok);
    CHECK(events[1].Error.find("2 copied file(s) were left out") != std::string::npos);
}

TEST_CASE("AttachmentStagingTickets: a clipboard image is stored as a named PNG") {
    FakeBackend backend;
    backend.Clipboard.K = ClipboardReadResult::Kind::Image;
    backend.Clipboard.PngBytes = {0x89, 'P', 'N', 'G'};
    ManualLauncher launcher;
    AttachmentStagingTickets tickets(backend, launcher.Get());
    const std::uint64_t ticket = tickets.StageClipboard(SomeLimits());
    launcher.RunAll();
    std::vector<StagedAttachmentEvent> events;
    REQUIRE(tickets.Poll(ticket, events));
    REQUIRE(events.size() == 1);
    CHECK(events[0].Ok);
    CHECK(events[0].FileName.find("pasted-image-") == 0); // PastedImageFileName, pinned in AttachmentStagingPure
    CHECK(events[0].FileName.size() == std::string("pasted-image-20260102-020405.png").size());
    CHECK(backend.LastBytes == backend.Clipboard.PngBytes);
    REQUIRE(backend.Staged.size() == 1);
    CHECK(backend.Staged[0].Origin == StageOrigin::Paste);
}

TEST_CASE("AttachmentStagingTickets: a clipboard with nothing to attach finishes with no event") {
    FakeBackend backend; // Kind::None
    ManualLauncher launcher;
    AttachmentStagingTickets tickets(backend, launcher.Get());
    const std::uint64_t ticket = tickets.StageClipboard(SomeLimits());
    launcher.RunAll();
    std::vector<StagedAttachmentEvent> events;
    REQUIRE(tickets.Poll(ticket, events));
    CHECK(events.empty());
    CHECK(backend.Staged.empty());
}

TEST_CASE("AttachmentStagingTickets: a clipboard that could not be read says why") {
    FakeBackend backend;
    backend.Clipboard.K = ClipboardReadResult::Kind::Error;
    backend.Clipboard.Error = "The image is too large.";
    ManualLauncher launcher;
    AttachmentStagingTickets tickets(backend, launcher.Get());
    const std::uint64_t ticket = tickets.StageClipboard(SomeLimits());
    launcher.RunAll();
    std::vector<StagedAttachmentEvent> events;
    REQUIRE(tickets.Poll(ticket, events));
    REQUIRE(events.size() == 1);
    CHECK_FALSE(events[0].Ok);
    CHECK(events[0].Error == "The image is too large.");
    CHECK(backend.Staged.empty());
}

TEST_CASE("AttachmentStagingTickets: resolving reports each copy that is still there and each that is gone") {
    FakeBackend backend;
    ManualLauncher launcher;
    AttachmentStagingTickets tickets(backend, launcher.Get());
    const std::uint64_t ticket = tickets.Resolve({"kept", "gone"});
    launcher.RunAll();
    std::vector<StagedAttachmentEvent> events;
    REQUIRE(tickets.Poll(ticket, events));
    REQUIRE(events.size() == 2);
    CHECK(events[0].Ok);
    CHECK(events[0].StagedId == "kept");
    CHECK(events[0].AbsPath == "/staged/kept");
    CHECK(events[0].SizeBytes == 3);
    CHECK_FALSE(events[1].Ok);
    CHECK(events[1].StagedId == "gone");
    CHECK(events[1].AbsPath.empty());
    CHECK_FALSE(events[1].Error.empty());
}

TEST_CASE("AttachmentStagingTickets: discarding removes on a worker, through the unreferenced-only call") {
    FakeBackend backend;
    ManualLauncher launcher;
    AttachmentStagingTickets tickets(backend, launcher.Get());
    tickets.Discard({"a", "b"});
    CHECK(backend.Removed.empty());
    launcher.RunAll();
    CHECK(backend.Removed == std::vector<std::string>{"a", "b"});
    tickets.Discard({});
    CHECK(launcher.Tasks.empty());
}

TEST_CASE("AttachmentStagingTickets: with no worker a ticket finishes at once with an error") {
    FakeBackend backend;
    ManualLauncher launcher;
    launcher.Throw = true;
    AttachmentStagingTickets tickets(backend, launcher.Get());
    const std::uint64_t ticket = tickets.StageFiles({"C:/a.txt"}, StageOrigin::Drop, 20);
    std::vector<StagedAttachmentEvent> events;
    REQUIRE(tickets.Poll(ticket, events));
    REQUIRE(events.size() == 1);
    CHECK_FALSE(events[0].Ok);
    CHECK(backend.Staged.empty());
    tickets.Discard({"a"}); // left to the sweep, without throwing
    CHECK(backend.Removed.empty());
}

TEST_CASE("AttachmentStagingTickets: an unknown ticket reads as done with nothing") {
    FakeBackend backend;
    ManualLauncher launcher;
    AttachmentStagingTickets tickets(backend, launcher.Get());
    std::vector<StagedAttachmentEvent> events;
    events.push_back(StagedAttachmentEvent());
    CHECK(tickets.Poll(0, events));
    CHECK(events.empty());
    CHECK(tickets.Poll(12345, events));
    CHECK(events.empty());
}

TEST_CASE("AttachmentStagingTickets: the clipboard limits come from the upload tunables") {
    const ClipboardReadLimits limits = smatchet::staging::ClipboardLimitsFromTunables();
    CHECK(limits.MaxFiles > 0);
    CHECK(limits.MaxImageBytes >= 1024ULL * 1024ULL);
    CHECK(limits.MaxImageSide == smatchet::clipboard::kMaxDibSide);
    CHECK(limits.MaxImagePixels >= 1000000ULL);
}
