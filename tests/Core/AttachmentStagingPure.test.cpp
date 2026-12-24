// Bucket A — the attachment staging store's pure rules (plan input-ux-w3-attachments-drop-paste, contract 13).

#include "AttachmentStagingPure.h"

#include "AttachmentCachePure.h"

#include <doctest/doctest.h>

#include <set>
#include <string>
#include <vector>

using namespace smatchet::staging;

namespace {
const std::string kIdA = "0123456789abcdef0123456789abcdef";
const std::string kIdB = "fedcba9876543210fedcba9876543210";
const std::string kIdC = "00000000000000000000000000000001";
} // namespace

TEST_CASE("IsStagedId accepts only 32 lowercase hex digits") {
    CHECK(IsStagedId(kIdA));
    CHECK_FALSE(IsStagedId(""));
    CHECK_FALSE(IsStagedId(kIdA.substr(1)));
    CHECK_FALSE(IsStagedId(kIdA + "0"));
    CHECK_FALSE(IsStagedId("0123456789ABCDEF0123456789abcdef"));
    CHECK_FALSE(IsStagedId("../456789abcdef0123456789abcdef"));
    CHECK_FALSE(IsStagedId("0123456789abcdef0123456789abcdeg"));
}

TEST_CASE("StagedIdFromBytes hex-encodes exactly sixteen bytes") {
    unsigned char bytes[16];
    for (int i = 0; i < 16; ++i) {
        bytes[i] = static_cast<unsigned char>(i * 17);
    }
    const std::string id = StagedIdFromBytes(bytes, 16);
    CHECK(id == "00112233445566778899aabbccddeeff");
    CHECK(IsStagedId(id));
    CHECK(StagedIdFromBytes(bytes, 15).empty());
    CHECK(StagedIdFromBytes(nullptr, 16).empty());
}

TEST_CASE("ClassifySourcePath: the Windows table") {
    struct Row {
        std::string Path;
        SourcePathVerdict Want;
    };
    const std::vector<Row> rows = {
        {"C:\\Users\\me\\a.png", SourcePathVerdict::Ok},
        {"c:/data/b.txt", SourcePathVerdict::Ok},
        {"", SourcePathVerdict::Empty},
        {std::string("C:\\a\0b.png", 10), SourcePathVerdict::EmbeddedNul},
        {"a.png", SourcePathVerdict::NotAbsolute},
        {"..\\secret.txt", SourcePathVerdict::NotAbsolute},
        {"C:relative.txt", SourcePathVerdict::NotAbsolute},
        {"\\rooted\\no-drive.txt", SourcePathVerdict::NotAbsolute},
        {"\\\\?\\C:\\a.png", SourcePathVerdict::DeviceNamespace},
        {"\\\\.\\PhysicalDrive0", SourcePathVerdict::DeviceNamespace},
        {"//?/C:/a.png", SourcePathVerdict::DeviceNamespace},
        {"\\??\\C:\\a.png", SourcePathVerdict::DeviceNamespace},
        {"//./PhysicalDrive0", SourcePathVerdict::DeviceNamespace},
        {"\\\\localhost\\pipe\\x", SourcePathVerdict::Unc},
        {"\\\\127.0.0.1\\pipe\\x", SourcePathVerdict::Unc},
        {"\\\\host@SSL\\dav\\a.png", SourcePathVerdict::Unc},
        {"\\\\server\\share\\a.png", SourcePathVerdict::Unc},
        {"//server/share/a.png", SourcePathVerdict::Unc},
        {"\\\\server", SourcePathVerdict::NotAbsolute},
        {"\\\\\\share", SourcePathVerdict::NotAbsolute},
    };
    for (const auto& row : rows) {
        CAPTURE(row.Path);
        CHECK(ClassifySourcePath(row.Path, true) == row.Want);
    }
    CHECK(IsStageableSourcePath(SourcePathVerdict::Ok, StageOrigin::Drop));
    CHECK(IsStageableSourcePath(SourcePathVerdict::Ok, StageOrigin::Picker));
    // A network path only when the user picked it: a drop or paste path comes from another process.
    CHECK(IsStageableSourcePath(SourcePathVerdict::Unc, StageOrigin::Picker));
    CHECK_FALSE(IsStageableSourcePath(SourcePathVerdict::Unc, StageOrigin::Drop));
    CHECK_FALSE(IsStageableSourcePath(SourcePathVerdict::Unc, StageOrigin::Paste));
    CHECK_FALSE(IsStageableSourcePath(SourcePathVerdict::Unc, StageOrigin::Create));
    CHECK_FALSE(IsStageableSourcePath(SourcePathVerdict::Unc, StageOrigin::Other));
    CHECK_FALSE(IsStageableSourcePath(SourcePathVerdict::DeviceNamespace, StageOrigin::Picker));
    CHECK_FALSE(IsStageableSourcePath(SourcePathVerdict::NotAbsolute, StageOrigin::Picker));
}

TEST_CASE("StageOriginName is a fixed name per origin") {
    CHECK(std::string(StageOriginName(StageOrigin::Picker)) == "picker");
    CHECK(std::string(StageOriginName(StageOrigin::Drop)) == "drop");
    CHECK(std::string(StageOriginName(StageOrigin::Paste)) == "paste");
    CHECK(std::string(StageOriginName(StageOrigin::Create)) == "create");
    CHECK(std::string(StageOriginName(StageOrigin::Other)) == "other");
}

TEST_CASE("ClassifySourcePath: the POSIX table") {
    CHECK(ClassifySourcePath("/home/me/a.png", false) == SourcePathVerdict::Ok);
    CHECK(ClassifySourcePath("relative/a.png", false) == SourcePathVerdict::NotAbsolute);
    CHECK(ClassifySourcePath("C:\\a.png", false) == SourcePathVerdict::NotAbsolute);
    CHECK(ClassifySourcePath("", false) == SourcePathVerdict::Empty);
}

TEST_CASE("IsRefusedReparseTag: links and junctions refused, placeholders and dedup accepted") {
    CHECK(IsRefusedReparseTag(0xA000000Cu));       // IO_REPARSE_TAG_SYMLINK
    CHECK(IsRefusedReparseTag(0xA0000003u));       // IO_REPARSE_TAG_MOUNT_POINT (junction)
    CHECK_FALSE(IsRefusedReparseTag(0x9000001Au)); // IO_REPARSE_TAG_CLOUD_A (OneDrive placeholder)
    CHECK_FALSE(IsRefusedReparseTag(0x9000601Au)); // IO_REPARSE_TAG_CLOUD_6
    CHECK_FALSE(IsRefusedReparseTag(0x80000013u)); // IO_REPARSE_TAG_DEDUP
    CHECK_FALSE(IsRefusedReparseTag(0x00000000u));
}

TEST_CASE("StagedMeta round-trips and a tampered one is refused") {
    StagedMeta m;
    m.Id = kIdA;
    m.FileName = "shot.png";
    m.SizeBytes = 42;
    m.Sha256 = std::string(64, 'a');
    m.Origin = "drop";
    m.CreatedAtSec = 1700000000;
    const std::string json = SerializeStagedMeta(m);
    StagedMeta back;
    REQUIRE(ParseStagedMeta(json, back));
    CHECK(back.Id == m.Id);
    CHECK(back.FileName == m.FileName);
    CHECK(back.SizeBytes == 42);
    CHECK(back.Sha256 == m.Sha256);
    CHECK(back.Origin == "drop");
    CHECK(back.CreatedAtSec == 1700000000);

    const std::string sha = std::string(64, 'a');
    CHECK_FALSE(ParseStagedMeta("not json", back));
    const auto meta = [&](const std::string& id, const std::string& name, const std::string& size,
                          const std::string& digest) {
        std::string j = "{\"id\":\"" + id + "\",\"fileName\":\"" + name + "\"";
        if (!size.empty()) {
            j += ",\"size\":" + size;
        }
        return j + ",\"sha256\":\"" + digest + "\",\"created\":5}";
    };
    const std::string badId = meta("../x", "a", "1", sha);
    const std::string dotDotName = meta(kIdA, "../a", "1", sha);
    const std::string slashName = meta(kIdA, "a/b", "1", sha);
    const std::string negativeSize = meta(kIdA, "a", "-1", sha);
    const std::string badDigest = meta(kIdA, "a", "1", "xyz");
    const std::string noSize = meta(kIdA, "a", "", sha);
    const std::string good = meta(kIdA, "a", "1", sha);
    CHECK(ParseStagedMeta(good, back));
    CHECK_FALSE(ParseStagedMeta(badId, back));
    CHECK_FALSE(ParseStagedMeta(dotDotName, back));
    CHECK_FALSE(ParseStagedMeta(slashName, back));
    CHECK_FALSE(ParseStagedMeta(negativeSize, back));
    CHECK_FALSE(ParseStagedMeta(badDigest, back));
    CHECK_FALSE(ParseStagedMeta(noSize, back));
    const std::string metaName = meta(kIdA, "staged.json", "1", sha);
    CHECK_FALSE(ParseStagedMeta(metaName, back));
    const std::string noCreated = "{\"id\":\"" + kIdA + "\",\"fileName\":\"a\",\"size\":1,\"sha256\":\"" + sha + "\"}";
    CHECK_FALSE(ParseStagedMeta(noCreated, back));
    const std::string head =
        "{\"id\":\"" + kIdA + "\",\"fileName\":\"a\",\"size\":1,\"sha256\":\"" + sha + "\",\"created\":";
    CHECK_FALSE(ParseStagedMeta(head + "-1}", back));
    CHECK_FALSE(ParseStagedMeta(head + "18446744073709551615}", back));
    CHECK(ParseStagedMeta(head + "0}", back));
}

TEST_CASE("a staged upload saved before direction marks were dropped from names still resolves" *
          doctest::test_suite("[high-risk]")) {
    // Chat applications put U+200E in front of an exported file's name. An earlier version stored it as it
    // was; refusing that entry now would lose an upload that waits in the offline queue.
    const std::string sha = std::string(64, 'a');
    const std::string legacyName = "\xE2\x80\x8EWhatsApp Image.jpg";
    const std::string json = "{\"id\":\"" + kIdA + "\",\"fileName\":\"" + legacyName + "\",\"size\":1,\"sha256\":\"" +
                             sha + "\",\"created\":5}";
    StagedMeta back;
    REQUIRE(ParseStagedMeta(json, back));
    CHECK(back.FileName == legacyName);

    using smatchet::attachments::IsStoredUploadFileName;
    using smatchet::attachments::SanitizeFileName;
    CHECK(IsStoredUploadFileName(legacyName));
    CHECK(IsStoredUploadFileName("shot.png"));
    // Every other part of the rule still holds for a stored name.
    CHECK_FALSE(IsStoredUploadFileName("a/b"));
    CHECK_FALSE(IsStoredUploadFileName("..\\a"));
    CHECK_FALSE(IsStoredUploadFileName(".hidden"));
    CHECK_FALSE(IsStoredUploadFileName("trailing."));
    CHECK_FALSE(IsStoredUploadFileName("CON"));
    CHECK_FALSE(IsStoredUploadFileName(""));
    // A new name never carries the mark.
    CHECK(SanitizeFileName(legacyName) == "WhatsApp Image.jpg");
}

TEST_CASE("StagedDataFileName never lets a user file take the metadata's name") {
    using smatchet::staging::StagedDataFileName;
    CHECK(StagedDataFileName("report.pdf") == "report.pdf");
    CHECK(StagedDataFileName("staged.json") == "_staged.json");
    CHECK(StagedDataFileName("Staged.JSON") == "_Staged.JSON");
    CHECK(StagedDataFileName("staged.json.part-1-2") == "_staged.json.part-1-2");
    CHECK(StagedDataFileName("my staged.json") == "my staged.json");
    CHECK(StagedDataFileName("_staged.json") == "_staged.json");
}

TEST_CASE("SelectOrphans: referenced, inside and past the grace, malformed") {
    const std::int64_t now = 10 * kStagedOrphanGraceSec;
    std::vector<StagedEntryInfo> entries;
    StagedEntryInfo old;
    old.Id = kIdA;
    old.HasMeta = true;
    old.CreatedAtSec = now - kStagedOrphanGraceSec - 1;
    StagedEntryInfo fresh;
    fresh.Id = kIdB;
    fresh.HasMeta = true;
    fresh.CreatedAtSec = now - 60;
    StagedEntryInfo interrupted;
    interrupted.Id = kIdC;
    interrupted.HasMeta = false;
    interrupted.CreatedAtSec = now - kStagedOrphanGraceSec;
    StagedEntryInfo notAnId;
    notAnId.Id = "keep-me";
    notAnId.CreatedAtSec = 0;
    entries.push_back(old);
    entries.push_back(fresh);
    entries.push_back(interrupted);
    entries.push_back(notAnId);

    CHECK(SelectOrphans(entries, {}, now, kStagedOrphanGraceSec) == std::vector<std::string>{kIdC, kIdA});
    CHECK(SelectOrphans(entries, {kIdA}, now, kStagedOrphanGraceSec) == std::vector<std::string>{kIdC});
    CHECK(SelectOrphans(entries, {kIdA, kIdC}, now, kStagedOrphanGraceSec).empty());

    // A creation time more than a day ahead of the clock would never expire: swept like an old entry.
    std::vector<StagedEntryInfo> future(1);
    future[0].Id = kIdB;
    future[0].HasMeta = true;
    future[0].CreatedAtSec = now + kFutureCreatedSlackSec + 1;
    CHECK(SelectOrphans(future, {}, now, kStagedOrphanGraceSec) == std::vector<std::string>{kIdB});
    CHECK(SelectOrphans(future, {kIdB}, now, kStagedOrphanGraceSec).empty());
    future[0].CreatedAtSec = now + kFutureCreatedSlackSec;
    CHECK(SelectOrphans(future, {}, now, kStagedOrphanGraceSec).empty());
}

TEST_CASE("SelectEvictionsForSpace: oldest unreferenced entries from earlier sessions only") {
    const std::int64_t sessionStart = 1000;
    std::vector<StagedEntryInfo> entries(3);
    entries[0].Id = kIdA; // older session, referenced by a queue row
    entries[0].CreatedAtSec = 10;
    entries[0].SizeBytes = 400;
    entries[1].Id = kIdB; // older session, unreferenced
    entries[1].CreatedAtSec = 20;
    entries[1].SizeBytes = 300;
    entries[2].Id = kIdC; // this session
    entries[2].CreatedAtSec = 2000;
    entries[2].SizeBytes = 200;
    const std::set<std::string> referenced{kIdA};

    // 900 used of 1000: 100 more fits without eviction.
    CHECK(SelectEvictionsForSpace(entries, referenced, sessionStart, 100, 1000).empty());
    // 300 more needs kIdB gone; never the referenced or this session's entry.
    CHECK(SelectEvictionsForSpace(entries, referenced, sessionStart, 300, 1000) == std::vector<std::string>{kIdB});
    // 500 more cannot be made: nothing is deleted for nothing.
    CHECK(SelectEvictionsForSpace(entries, referenced, sessionStart, 500, 1000).empty());
}

TEST_CASE("FitsStore never overflows") {
    CHECK(FitsStore(0, 10, 10));
    CHECK_FALSE(FitsStore(1, 10, 10));
    CHECK_FALSE(FitsStore(11, 0, 10));
    CHECK_FALSE(FitsStore(5, ~0ull, 10));
}

TEST_CASE("PastedImageFileName is a UTC timestamped PNG name") {
    CHECK(PastedImageFileName(0) == "pasted-image-19700101-000000.png");
    CHECK(PastedImageFileName(1767319445) == "pasted-image-20260102-020405.png");
}
