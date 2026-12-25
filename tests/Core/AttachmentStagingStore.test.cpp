// Bucket A — the attachment staging store on a real temp directory (plan input-ux-w3-attachments-drop-paste,
// contract 14): copy, caps, eviction, cancel, confinement, the sweep.

#include "AttachmentStagingStore.h"

#include "../support/ScopedTempDir.h"
#include "Sha256.h"

#include <doctest/doctest.h>
#include <ghc/filesystem.hpp>

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <ctime>
#include <iterator>
#include <fstream>
#include <set>
#include <string>
#include <vector>

#if !defined(_WIN32)
#include <sys/stat.h>
#endif

using smatchet::staging::AttachmentStagingStore;
using smatchet::staging::StageOrigin;
using smatchet::staging::StageResult;
using smatchet::staging::StagingLimits;
using smatchet_tests::ScopedTempDir;

namespace {

namespace fs = ghc::filesystem;

void WriteFile(const std::string& path, const std::string& bytes) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << bytes;
}

StagingLimits Limits(std::uint64_t maxFile, std::uint64_t storeCap) {
    StagingLimits l;
    l.MaxFileBytes = maxFile;
    l.StoreCapBytes = storeCap;
    return l;
}

/// Rewrite an entry's recorded creation time, as if it had been staged in an earlier session.
void BackdateEntry(const AttachmentStagingStore& store, const std::string& id, std::int64_t createdAtSec) {
    const std::string metaPath = (fs::u8path(store.RootDir()) / id / "staged.json").u8string();
    std::ifstream in(metaPath, std::ios::binary);
    std::string json((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    in.close();
    smatchet::staging::StagedMeta meta;
    REQUIRE(smatchet::staging::ParseStagedMeta(json, meta));
    meta.CreatedAtSec = createdAtSec;
    WriteFile(metaPath, smatchet::staging::SerializeStagedMeta(meta));
}

std::size_t CountEntries(const AttachmentStagingStore& store) {
    std::size_t n = 0;
    std::error_code ec;
    for (fs::directory_iterator it(fs::u8path(store.RootDir()), ec), end; !ec && it != end; it.increment(ec)) {
        ++n;
    }
    return n;
}

} // namespace

TEST_CASE("AttachmentStagingStore: a file is copied, hashed and resolvable by its id") {
    ScopedTempDir data("staging_store_data_");
    ScopedTempDir src("staging_store_src_");
    const std::string path = src.File("report final.txt");
    WriteFile(path, "hello staging");
    AttachmentStagingStore store(data.Path(), 1000, Limits(1024, 4096));

    const StageResult r = store.StageFromPath(path, StageOrigin::Drop, nullptr);
    REQUIRE(r.Ok);
    CHECK(smatchet::staging::IsStagedId(r.StagedId));
    CHECK(r.FileName == "report final.txt");
    CHECK(r.SizeBytes == 13);
    CHECK(r.AbsPath.find(r.StagedId) != std::string::npos);

    std::string resolved;
    std::uint64_t size = 0;
    REQUIRE(store.Resolve(r.StagedId, resolved, size));
    CHECK(resolved == r.AbsPath);
    CHECK(size == 13);
    {
        std::ifstream in(resolved, std::ios::binary);
        const std::string copy((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        CHECK(copy == "hello staging");
    }

    // The copy survives the source being moved away.
    std::error_code ec;
    fs::remove(fs::u8path(path), ec);
    CHECK(store.Resolve(r.StagedId, resolved, size));

    store.Remove(r.StagedId);
    CHECK_FALSE(store.Resolve(r.StagedId, resolved, size));
    CHECK(CountEntries(store) == 0);
}

TEST_CASE("AttachmentStagingStore: a copy staged for another database is neither swept nor evicted (#2894)") {
    ScopedTempDir data("staging_store_data_");
    std::string foreign;
    std::string own;
    {
        AttachmentStagingStore other(data.Path(), 0, Limits(1024, 10000));
        other.SetOwner("another database");
        const StageResult r = other.StageFromBytes(std::vector<unsigned char>(600, 'x'), "a.png", StageOrigin::Paste);
        REQUIRE(r.Ok);
        foreign = r.StagedId;
    }
    const std::int64_t later = static_cast<std::int64_t>(std::time(nullptr)) + 8 * 24 * 60 * 60;
    AttachmentStagingStore store(data.Path(), later, Limits(1024, 2000));
    const StageResult mine = store.StageFromBytes(std::vector<unsigned char>(600, 'y'), "b.png", StageOrigin::Paste);
    REQUIRE(mine.Ok);
    own = mine.StagedId;
    std::string path;
    std::uint64_t size = 0;

    CHECK_FALSE(store.EvictForSpace({own}, later, 600)); // only the other database's copy could make room
    CHECK(store.Resolve(foreign, path, size));
    CHECK(store.SweepOrphans(std::set<std::string>(), later) == 1);
    CHECK(store.Resolve(foreign, path, size));
    CHECK_FALSE(store.Resolve(own, path, size));

    store.SetOwner("another database"); // a run on that database cleans up its own copy
    CHECK(store.SweepOrphans(std::set<std::string>(), later) == 1);
    CHECK_FALSE(store.Resolve(foreign, path, size));
}

TEST_CASE("AttachmentStagingStore: a copy whose queue row moved to this database is no longer the other one's") {
    ScopedTempDir data("staging_store_data_");
    AttachmentStagingStore store(data.Path(), 1000, Limits(1024, 4096));
    const StageResult r = store.StageFromBytes(std::vector<unsigned char>(600, 'x'), "a.png", StageOrigin::Paste);
    REQUIRE(r.Ok);
    const std::int64_t later = static_cast<std::int64_t>(std::time(nullptr)) + 8 * 24 * 60 * 60;
    std::string path;
    std::uint64_t size = 0;
    {
        AttachmentStagingStore taker(data.Path(), later, Limits(1024, 4096));
        taker.SetOwner("the older database");
        taker.AdoptReferenced({r.StagedId, "../elsewhere", "0123456789abcdef0123456789abcdef"});
    }
    CHECK(store.SweepOrphans(std::set<std::string>(), later) == 0);
    CHECK(store.Resolve(r.StagedId, path, size));
}

TEST_CASE("AttachmentStagingStore: caps are checked before any byte is read") {
    ScopedTempDir data("staging_store_data_");
    ScopedTempDir src("staging_store_src_");
    const std::string big = src.File("big.bin");
    WriteFile(big, std::string(2000, 'x'));
    AttachmentStagingStore store(data.Path(), 1000, Limits(1024, 4096));
    const StageResult r = store.StageFromPath(big, StageOrigin::Drop, nullptr);
    CHECK_FALSE(r.Ok);
    CHECK(r.Error.find("larger") != std::string::npos);
    CHECK(r.Error.find(src.Path()) == std::string::npos); // never names the source path
    CHECK(CountEntries(store) == 0);
}

TEST_CASE("AttachmentStagingStore: a directory, a relative path and a missing file are refused") {
    ScopedTempDir data("staging_store_data_");
    ScopedTempDir src("staging_store_src_");
    AttachmentStagingStore store(data.Path(), 1000, Limits(1024, 4096));
    CHECK_FALSE(store.StageFromPath(src.Path(), StageOrigin::Drop, nullptr).Ok);
    CHECK_FALSE(store.StageFromPath("relative.txt", StageOrigin::Drop, nullptr).Ok);
    CHECK_FALSE(store.StageFromPath(src.File("missing.txt"), StageOrigin::Drop, nullptr).Ok);
    CHECK_FALSE(store.StageFromPath("", StageOrigin::Drop, nullptr).Ok);
#if defined(_WIN32)
    // A network path from a drop or paste is refused before any open (opening it would send credentials).
    const StageResult unc = store.StageFromPath("\\\\attacker.invalid\\s\\a.png", StageOrigin::Paste, nullptr);
    CHECK_FALSE(unc.Ok);
    CHECK(unc.Error.find("Browse") != std::string::npos);
#endif
    CHECK(CountEntries(store) == 0);
}

TEST_CASE("AttachmentStagingStore: a cancelled copy leaves no partial entry") {
    ScopedTempDir data("staging_store_data_");
    ScopedTempDir src("staging_store_src_");
    const std::string path = src.File("a.bin");
    WriteFile(path, std::string(100, 'a'));
    AttachmentStagingStore store(data.Path(), 1000, Limits(1024, 4096));
    std::atomic<bool> cancel{true};
    const StageResult r = store.StageFromPath(path, StageOrigin::Drop, &cancel);
    CHECK_FALSE(r.Ok);
    CHECK(CountEntries(store) == 0);
}

TEST_CASE("AttachmentStagingStore: the store cap evicts only unreferenced entries from earlier sessions") {
    ScopedTempDir data("staging_store_data_");
    ScopedTempDir src("staging_store_src_");
    const std::string path = src.File("f.bin");
    WriteFile(path, std::string(400, 'f'));
    std::string keptId;
    std::string oldId;
    {
        // An earlier session staged two files: one a queue row references, one nothing references.
        AttachmentStagingStore earlier(data.Path(), 0, Limits(1024, 10000));
        keptId = earlier.StageFromPath(path, StageOrigin::Drop, nullptr).StagedId;
        oldId = earlier.StageFromPath(path, StageOrigin::Drop, nullptr).StagedId;
        REQUIRE_FALSE(keptId.empty());
        REQUIRE_FALSE(oldId.empty());
        BackdateEntry(earlier, keptId, 100);
        BackdateEntry(earlier, oldId, 200);
    }
    // This session starts now; the cap fits about two entries (file plus staged.json).
    AttachmentStagingStore store(data.Path(), static_cast<std::int64_t>(std::time(nullptr)), Limits(1024, 1300));
    // The queues could not be read: nothing may be evicted, so the new file is refused.
    store.SetReferencedIdsProvider([](std::set<std::string>&) { return false; });
    CHECK_FALSE(store.StageFromPath(path, StageOrigin::Drop, nullptr).Ok);
    const auto provider = [keptId](std::set<std::string>& out) {
        out.insert(keptId);
        return true;
    };
    // A live create uses the other one although no row names it: it is not evicted either.
    smatchet::staging::StagedCopyLeases leases;
    smatchet::staging::StagedCopyLeases::Lease lease = leases.Acquire({oldId});
    store.SetReferencedIdsProvider(provider, &leases);
    CHECK_FALSE(store.StageFromPath(path, StageOrigin::Drop, nullptr).Ok);
    lease.reset();
    const StageResult first = store.StageFromPath(path, StageOrigin::Drop, nullptr);
    REQUIRE(first.Ok);
    std::string p;
    std::uint64_t s = 0;
    CHECK(store.Resolve(keptId, p, s));      // referenced: never evicted
    CHECK_FALSE(store.Resolve(oldId, p, s)); // unreferenced, earlier session: evicted for room

    // No more room: the referenced entry and this session's entry stay, and the copy is refused.
    const StageResult second = store.StageFromPath(path, StageOrigin::Drop, nullptr);
    CHECK_FALSE(second.Ok);
    CHECK(second.Error.find("send or remove") != std::string::npos);
    CHECK(store.Resolve(keptId, p, s));
    CHECK(store.Resolve(first.StagedId, p, s));
}

TEST_CASE("AttachmentStagingStore: a pasted image is stored from bytes") {
    ScopedTempDir data("staging_store_data_");
    AttachmentStagingStore store(data.Path(), 1000, Limits(1024, 4096));
    const std::vector<unsigned char> png = {0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a};
    const StageResult r = store.StageFromBytes(png, "pasted-image-20260102-020405.png", StageOrigin::Paste);
    REQUIRE(r.Ok);
    CHECK(r.SizeBytes == png.size());
    CHECK_FALSE(store.StageFromBytes(std::vector<unsigned char>(2000, 1), "x.png", StageOrigin::Paste).Ok);
}

TEST_CASE("AttachmentStagingStore: Resolve stays inside the store and rejects tampering") {
    ScopedTempDir data("staging_store_data_");
    ScopedTempDir src("staging_store_src_");
    const std::string path = src.File("a.txt");
    WriteFile(path, "abc");
    AttachmentStagingStore store(data.Path(), 1000, Limits(1024, 4096));
    const StageResult r = store.StageFromPath(path, StageOrigin::Drop, nullptr);
    REQUIRE(r.Ok);
    std::string p;
    std::uint64_t s = 0;
    CHECK_FALSE(store.Resolve("../" + r.StagedId, p, s));
    CHECK_FALSE(store.Resolve("not-an-id", p, s));

    // A file whose size no longer matches staged.json is not served.
    WriteFile(r.AbsPath, "abcdef");
    CHECK_FALSE(store.Resolve(r.StagedId, p, s));

    // A staged.json naming a path outside its entry is refused by the parser.
    const std::string metaPath = (fs::u8path(r.AbsPath).parent_path() / "staged.json").u8string();
    WriteFile(metaPath, R"({"id":")" + r.StagedId + R"(","fileName":"../../x","size":3,"sha256":")" +
                            std::string(64, 'a') + R"("})");
    CHECK_FALSE(store.Resolve(r.StagedId, p, s));
}

TEST_CASE("AttachmentStagingStore: OpenVerified serves only the bytes that were staged") {
    ScopedTempDir data("staging_store_data_");
    ScopedTempDir src("staging_store_src_");
    const std::string path = src.File("a.txt");
    WriteFile(path, "abc");
    AttachmentStagingStore store(data.Path(), 1000, Limits(1024, 4096));
    const StageResult r = store.StageFromPath(path, StageOrigin::Drop, nullptr);
    REQUIRE(r.Ok);
    CHECK(r.Sha256.size() == 64);

    {
        smatchet::staging::VerifiedStagedFile file;
        REQUIRE(store.OpenVerified(r.StagedId, r.SizeBytes, r.Sha256, file));
        CHECK(file.AbsPath == r.AbsPath);
        std::ifstream in(file.AbsPath, std::ios::binary); // the uploader opens it by path while it is held
        CHECK(std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>()) == "abc");
#if defined(_WIN32)
        std::ofstream writer(file.AbsPath, std::ios::binary | std::ios::in);
        CHECK_FALSE(writer.is_open());
#endif
    }
    smatchet::staging::VerifiedStagedFile refused;
    CHECK_FALSE(store.OpenVerified(r.StagedId, r.SizeBytes + 1, r.Sha256, refused));
    CHECK_FALSE(store.OpenVerified(r.StagedId, r.SizeBytes, std::string(64, '0'), refused));

    // A second name for the same file could be used to change it: refused.
    std::error_code ec;
    const std::string other = src.File("other-name.txt");
    fs::create_hard_link(fs::u8path(r.AbsPath), fs::u8path(other), ec);
    if (!ec) {
        CHECK_FALSE(store.OpenVerified(r.StagedId, r.SizeBytes, r.Sha256, refused));
        fs::remove(fs::u8path(other), ec);
    }

    // Same size, other bytes: staged.json still agrees, the recorded hash does not.
    WriteFile(r.AbsPath, "xyz");
    CHECK_FALSE(store.OpenVerified(r.StagedId, r.SizeBytes, r.Sha256, refused));
    CHECK(refused.AbsPath.empty());
}

TEST_CASE("AttachmentStagingStore: the sweep removes old unreferenced entries and leaves the rest") {
    ScopedTempDir data("staging_store_data_");
    ScopedTempDir src("staging_store_src_");
    const std::string path = src.File("a.txt");
    WriteFile(path, "abc");
    AttachmentStagingStore store(data.Path(), 1000, Limits(1024, 4096));
    const std::string a = store.StageFromPath(path, StageOrigin::Drop, nullptr).StagedId;
    const std::string b = store.StageFromPath(path, StageOrigin::Drop, nullptr).StagedId;
    // A foreign directory under the store root is never touched.
    std::error_code ec;
    fs::create_directories(fs::u8path(store.RootDir()) / "not-an-entry", ec);

    const std::int64_t now = 4102444800; // far past the 7-day grace
    CHECK(store.SweepOrphans({a}, now) == 1);
    std::string p;
    std::uint64_t s = 0;
    CHECK(store.Resolve(a, p, s));
    CHECK_FALSE(store.Resolve(b, p, s));
    CHECK(fs::exists(fs::u8path(store.RootDir()) / "not-an-entry", ec));
    // Named by no queue row, but a live create uses it: the sweep leaves it until the create is done.
    smatchet::staging::StagedCopyLeases leases;
    smatchet::staging::StagedCopyLeases::Lease lease = leases.Acquire({a});
    std::size_t removed = 0;
    CHECK_FALSE(store.SweepUnused(now, removed)); // no way to read the queues yet
    store.SetReferencedIdsProvider([](std::set<std::string>&) { return true; }, &leases);
    CHECK(store.SweepUnused(now, removed));
    CHECK(removed == 0);
    CHECK(store.Resolve(a, p, s));
    lease.reset();
    CHECK(store.SweepUnused(now, removed));
    CHECK(removed == 1);
    // Inside the grace nothing goes.
    REQUIRE(store.StageFromPath(path, StageOrigin::Drop, nullptr).Ok);
    CHECK(store.SweepOrphans({}, static_cast<std::int64_t>(std::time(nullptr))) == 0);
}

#if !defined(_WIN32)
TEST_CASE("AttachmentStagingStore: entries and copies are owner-only (POSIX)") {
    ScopedTempDir data("staging_store_data_");
    ScopedTempDir src("staging_store_src_");
    const std::string path = src.File("a.txt");
    WriteFile(path, "abc");
    AttachmentStagingStore store(data.Path(), 1000, Limits(1024, 4096));
    const StageResult r = store.StageFromPath(path, StageOrigin::Drop, nullptr);
    REQUIRE(r.Ok);
    struct stat st {};
    REQUIRE(::stat((fs::u8path(store.RootDir()) / r.StagedId).c_str(), &st) == 0);
    CHECK((st.st_mode & 077) == 0);
    REQUIRE(::stat(r.AbsPath.c_str(), &st) == 0);
    CHECK((st.st_mode & 077) == 0);
}
#endif

TEST_CASE("AttachmentStagingStore: a file named like the metadata keeps its bytes") {
    ScopedTempDir data("staging_store_data_");
    ScopedTempDir src("staging_store_src_");
    AttachmentStagingStore store(data.Path(), 1000, Limits(1024, 4096));
    for (const std::string name : {"staged.json", "STAGED.JSON"}) {
        CAPTURE(name);
        const std::string path = src.File(name);
        WriteFile(path, "user bytes");
        const StageResult r = store.StageFromPath(path, StageOrigin::Drop, nullptr);
        REQUIRE(r.Ok);
        CHECK(r.FileName == "_" + name);
        std::string resolved;
        std::uint64_t size = 0;
        REQUIRE(store.Resolve(r.StagedId, resolved, size));
        std::ifstream in(resolved, std::ios::binary);
        const std::string copy((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        CHECK(copy == "user bytes");
    }
    const StageResult img =
        store.StageFromBytes(std::vector<unsigned char>{1, 2, 3}, "staged.json", StageOrigin::Paste);
    REQUIRE(img.Ok);
    CHECK(img.FileName == "_staged.json");
}

TEST_CASE("AttachmentStagingStore: the sweep unlinks a planted link and never deletes what it points at") {
    ScopedTempDir data("staging_store_data_");
    ScopedTempDir victim("staging_store_victim_");
    const std::string precious = victim.File("precious.txt");
    WriteFile(precious, "keep me");
    AttachmentStagingStore store(data.Path(), 1000, Limits(1024, 4096));
    std::error_code ec;
    fs::create_directories(fs::u8path(store.RootDir()), ec);
    const std::string link = (fs::u8path(store.RootDir()) / "0123456789abcdef0123456789abcdef").u8string();
    bool planted = false;
#if defined(_WIN32)
    // A junction needs no privilege, unlike a directory symlink, and is what ghc-filesystem reports as a folder.
    const std::string cmd = "cmd /c mklink /J \"" + link + "\" \"" + victim.Path() + "\" >NUL 2>&1";
    planted = std::system(cmd.c_str()) == 0;
#else
    fs::create_directory_symlink(fs::u8path(victim.Path()), fs::u8path(link), ec);
    planted = !ec;
#endif
    if (!planted) {
        MESSAGE("could not plant a link here; skipping");
        return;
    }
    CHECK(store.SweepOrphans({}, 1000000000) == 1);
    CHECK(fs::exists(fs::u8path(precious), ec));
    CHECK_FALSE(fs::exists(fs::symlink_status(fs::u8path(link), ec)));
}

TEST_CASE("Sha256Stream: streamed and one-shot digests agree") {
    const std::string text(1000, 'q');
    smatchet::hashing::Sha256Stream s;
    for (std::size_t i = 0; i < text.size(); i += 37) {
        s.Update(text.data() + i, std::min<std::size_t>(37, text.size() - i));
    }
    CHECK(s.FinalHex() == smatchet::hashing::Sha256Hex(text));
    CHECK(smatchet::hashing::Sha256Hex("abc") == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    CHECK(smatchet::hashing::Sha256Hex("") == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
}
