// smatchet::fileio::WriteFileAtomically / FileContentEquals / UniqueTempSuffix / IsTempSiblingOf —
// the binary atomic-replace primitive behind ConfigManager::AtomicWriteTextFile and the attachment and
// icon caches. Real files in a private temp directory; the POSIX-only assertions pin the security
// properties (0600, exclusive no-follow temp) on the platform where they apply.

#include "FileIo.h"

#include "Logger.h"
#include "ScopedTempDir.h"

#include <doctest/doctest.h>
#include <ghc/filesystem.hpp>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstdint>
#include <fstream>
#include <iterator>
#include <set>
#include <string>
#include <thread>
#include <vector>

#if !defined(_WIN32)
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace fs = ghc::filesystem;
using smatchet::fileio::AtomicWriteOptions;
using smatchet::fileio::DataSyncFaultForTest;
using smatchet::fileio::FileContentEquals;
using smatchet::fileio::IsDataSyncUnsupportedErrno;
using smatchet::fileio::IsDataSyncUnsupportedWin32Error;
using smatchet::fileio::IsTempSiblingOf;
using smatchet::fileio::PublishMoveFlags;
using smatchet::fileio::SetDataSyncFaultForTest;
using smatchet::fileio::ShouldRetryMoveWithoutWriteThrough;
using smatchet::fileio::UniqueTempSuffix;
using smatchet::fileio::WriteFileAtomically;
using smatchet_tests::ScopedTempDir;

namespace {

std::string ReadAll(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

std::vector<std::string> ListNames(const std::string& dir) {
    std::vector<std::string> names;
    std::error_code ec;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        names.push_back(it->path().filename().string());
    }
    std::sort(names.begin(), names.end());
    return names;
}

// Injects a data-sync fault for one scope and always turns it back off.
struct ScopedDataSyncFault {
    explicit ScopedDataSyncFault(DataSyncFaultForTest fault = DataSyncFaultForTest::IoError) {
        SetDataSyncFaultForTest(fault);
    }
    ~ScopedDataSyncFault() { SetDataSyncFaultForTest(DataSyncFaultForTest::None); }
    ScopedDataSyncFault(const ScopedDataSyncFault&) = delete;
    ScopedDataSyncFault& operator=(const ScopedDataSyncFault&) = delete;
};

bool Write(const std::string& path, const std::string& bytes, const AtomicWriteOptions& opt = AtomicWriteOptions()) {
    std::string err;
    return WriteFileAtomically(path, bytes.data(), bytes.size(), opt, err);
}

} // namespace

TEST_SUITE("FileIoAtomicWrite") {

    TEST_CASE("round-trips binary content, overwrites, and leaves no temp sibling behind") {
        ScopedTempDir dir;
        const std::string path = dir.File("data.bin");
        const std::string bytes("\x00\x01\xff\x00"
                                "tail",
                                8);
        REQUIRE(Write(path, bytes));
        CHECK(ReadAll(path) == bytes);
        REQUIRE(Write(path, "v2"));
        CHECK(ReadAll(path) == "v2");
        REQUIRE(Write(path, ""));
        CHECK(ReadAll(path).empty());
        CHECK(ListNames(dir.Path()) == std::vector<std::string>{"data.bin"});
    }

    TEST_CASE("a multi-megabyte write lands whole") {
        ScopedTempDir dir;
        std::string big(3 * 1024 * 1024 + 17, 'x');
        for (std::size_t i = 0; i < big.size(); i += 4099) {
            big[i] = static_cast<char>(i & 0xff);
        }
        const std::string path = dir.File("big.bin");
        AtomicWriteOptions opt;
        opt.Durable = true;
        REQUIRE(Write(path, big, opt));
        CHECK(ReadAll(path) == big);
    }

    TEST_CASE("null data is accepted only for an empty write") {
        ScopedTempDir dir;
        std::string err;
        const AtomicWriteOptions opt;
        CHECK(WriteFileAtomically(dir.File("empty"), nullptr, 0, opt, err));
        CHECK(err.empty());
        CHECK_FALSE(WriteFileAtomically(dir.File("bad"), nullptr, 4, opt, err));
        CHECK_FALSE(err.empty());
        CHECK_FALSE(fs::exists(dir.File("bad")));
        CHECK_FALSE(WriteFileAtomically("", "x", 1, opt, err));
        CHECK_FALSE(err.empty());
    }

    TEST_CASE("a missing parent directory fails with a reason and creates nothing") {
        ScopedTempDir dir;
        std::string err;
        const AtomicWriteOptions opt;
        CHECK_FALSE(WriteFileAtomically(dir.File("nope/child.bin"), "x", 1, opt, err));
        CHECK_FALSE(err.empty());
        CHECK(ListNames(dir.Path()).empty());
        // The log goes into bug reports, so it names the file and not the folders above it.
        const std::vector<LogEntry> log = Logger::Instance().GetEntriesSnapshot();
        const bool named = std::any_of(
            log.begin(), log.end(), [](const LogEntry& e) { return e.message.find("child.bin") != std::string::npos; });
        const bool foldersNamed = std::any_of(
            log.begin(), log.end(), [](const LogEntry& e) { return e.message.find("nope") != std::string::npos; });
        CHECK(named);
        CHECK_FALSE(foldersNamed);
    }

    TEST_CASE("a failed publish removes the temp and leaves the target untouched") {
        ScopedTempDir dir;
        // The target is a non-empty directory: the rename cannot replace it.
        const std::string target = dir.File("occupied");
        REQUIRE(fs::create_directories(fs::path(target) / "inner"));
        std::string err;
        const AtomicWriteOptions opt;
        CHECK_FALSE(WriteFileAtomically(target, "x", 1, opt, err));
        CHECK_FALSE(err.empty());
        CHECK(ListNames(dir.Path()) == std::vector<std::string>{"occupied"});
        CHECK(fs::is_directory(target));
    }

    TEST_CASE("a Durable write whose data sync fails keeps the old file and leaves no temp") {
        ScopedTempDir dir;
        const std::string path = dir.File("config.json");
        REQUIRE(Write(path, "known-good"));
        AtomicWriteOptions durable;
        durable.Durable = true;
        std::string err;
        {
            ScopedDataSyncFault failSync;
            CHECK_FALSE(WriteFileAtomically(path, "new-bytes", 9, durable, err));
        }
        CHECK_FALSE(err.empty());
        CHECK(ReadAll(path) == "known-good");
        CHECK(ListNames(dir.Path()) == std::vector<std::string>{"config.json"});
    }

    TEST_CASE("a Durable write on a filesystem without data sync still publishes") {
        ScopedTempDir dir;
        const std::string path = dir.File("config.json");
        REQUIRE(Write(path, "known-good"));
        AtomicWriteOptions durable;
        durable.Durable = true;
        std::string err;
        bool firstOk = false;
        bool secondOk = false;
        {
            ScopedDataSyncFault noSync(DataSyncFaultForTest::Unsupported);
            firstOk = WriteFileAtomically(path, "new-bytes", 9, durable, err);
            // The once-per-process warning latch must never change the result of a later write.
            secondOk = WriteFileAtomically(path, "newer", 5, durable, err);
        }
        CHECK(firstOk);
        CHECK(secondOk);
        CHECK(err.empty());
        CHECK(ReadAll(path) == "newer");
        CHECK(ListNames(dir.Path()) == std::vector<std::string>{"config.json"});
    }

    TEST_CASE("data-sync errors: only 'no sync on this filesystem' codes count as unsupported") {
        CHECK(IsDataSyncUnsupportedErrno(EINVAL));
        CHECK(IsDataSyncUnsupportedErrno(ENOTSUP));
        CHECK(IsDataSyncUnsupportedErrno(EOPNOTSUPP));
        CHECK_FALSE(IsDataSyncUnsupportedErrno(0));
        CHECK_FALSE(IsDataSyncUnsupportedErrno(EIO));
        CHECK_FALSE(IsDataSyncUnsupportedErrno(ENOSPC));
        CHECK_FALSE(IsDataSyncUnsupportedErrno(EBADF));
        CHECK(IsDataSyncUnsupportedWin32Error(1ul));  // ERROR_INVALID_FUNCTION
        CHECK(IsDataSyncUnsupportedWin32Error(50ul)); // ERROR_NOT_SUPPORTED
        CHECK_FALSE(IsDataSyncUnsupportedWin32Error(0ul));
        CHECK_FALSE(IsDataSyncUnsupportedWin32Error(29ul));  // ERROR_WRITE_FAULT
        CHECK_FALSE(IsDataSyncUnsupportedWin32Error(112ul)); // ERROR_DISK_FULL
    }

    TEST_CASE("Windows publish move: write-through only when the flush was real, retry only after asking for it") {
        const unsigned long kReplace = 1ul;      // MOVEFILE_REPLACE_EXISTING
        const unsigned long kWriteThrough = 8ul; // MOVEFILE_WRITE_THROUGH
        CHECK(PublishMoveFlags(true, false) == (kReplace | kWriteThrough));
        CHECK(PublishMoveFlags(true, true) == kReplace);
        CHECK(PublishMoveFlags(false, false) == kReplace);
        CHECK(PublishMoveFlags(false, true) == kReplace);

        CHECK(ShouldRetryMoveWithoutWriteThrough(kReplace | kWriteThrough, 1ul));       // ERROR_INVALID_FUNCTION
        CHECK(ShouldRetryMoveWithoutWriteThrough(kReplace | kWriteThrough, 50ul));      // ERROR_NOT_SUPPORTED
        CHECK_FALSE(ShouldRetryMoveWithoutWriteThrough(kReplace | kWriteThrough, 5ul)); // ERROR_ACCESS_DENIED
        CHECK_FALSE(ShouldRetryMoveWithoutWriteThrough(kReplace, 1ul));
        CHECK_FALSE(ShouldRetryMoveWithoutWriteThrough(kReplace, 50ul));
    }

    TEST_CASE("the injected data-sync failure does not touch a non-Durable write") {
        ScopedTempDir dir;
        const std::string path = dir.File("cache.bin");
        bool ok = false;
        {
            ScopedDataSyncFault failSync;
            ok = Write(path, "cached");
        }
        CHECK(ok);
        CHECK(ReadAll(path) == "cached");
    }

#if !defined(_WIN32)
    TEST_CASE("POSIX: owner-only by default, umask-governed when OwnerOnly is off") {
        ScopedTempDir dir;
        const mode_t oldMask = ::umask(022);
        const std::string secret = dir.File("secret");
        const std::string shared = dir.File("shared");
        AtomicWriteOptions world;
        world.OwnerOnly = false;
        const bool secretOk = Write(secret, "s");
        const bool sharedOk = Write(shared, "p", world);
        ::umask(oldMask);
        REQUIRE(secretOk);
        REQUIRE(sharedOk);
        struct stat st {};
        REQUIRE(::stat(secret.c_str(), &st) == 0);
        CHECK((st.st_mode & 0777) == (S_IRUSR | S_IWUSR));
        REQUIRE(::stat(shared.c_str(), &st) == 0);
        CHECK((st.st_mode & 0777) == (S_IRUSR | S_IWUSR | S_IRGRP | S_IROTH));
    }

    TEST_CASE("POSIX: an overwrite keeps owner-only even when the old file was world-readable") {
        ScopedTempDir dir;
        const std::string path = dir.File("cfg");
        REQUIRE(Write(path, "old"));
        REQUIRE(::chmod(path.c_str(), 0644) == 0);
        REQUIRE(Write(path, "new"));
        struct stat st {};
        REQUIRE(::stat(path.c_str(), &st) == 0);
        CHECK((st.st_mode & 0777) == (S_IRUSR | S_IWUSR));
    }

    TEST_CASE("POSIX: with OwnerOnly off, an overwrite keeps the mode of the old file") {
        ScopedTempDir dir;
        const std::string path = dir.File("export.csv");
        smatchet::fileio::AtomicWriteOptions world;
        world.OwnerOnly = false;
        for (const mode_t mode : {static_cast<mode_t>(0600), static_cast<mode_t>(0664)}) {
            std::string err;
            REQUIRE(Write(path, "old"));
            REQUIRE(::chmod(path.c_str(), mode) == 0);
            REQUIRE(smatchet::fileio::WriteFileAtomically(path, "new", 3, world, err));
            struct stat st = {};
            REQUIRE(::stat(path.c_str(), &st) == 0);
            CHECK((st.st_mode & 0777) == mode);
        }
    }

    TEST_CASE("POSIX: the file of another user can make the new file closed but not open to others") {
        ScopedTempDir dir;
        const std::string path = dir.File("export.csv");
        smatchet::fileio::AtomicWriteOptions world;
        world.OwnerOnly = false;
        for (const mode_t mode : {static_cast<mode_t>(0666), static_cast<mode_t>(0600)}) {
            std::string err;
            REQUIRE(Write(path, "old"));
            REQUIRE(::chmod(path.c_str(), mode) == 0);
            if (::chown(path.c_str(), 1, 1) != 0) {
                MESSAGE("only root can give a file away; not checked here");
                return;
            }
            REQUIRE(smatchet::fileio::WriteFileAtomically(path, "new", 3, world, err));
            struct stat st = {};
            REQUIRE(::stat(path.c_str(), &st) == 0);
            CHECK((st.st_mode & 0777 & ~(mode & 0644)) == 0);
        }
    }

    TEST_CASE("POSIX: a symlink planted at the next temp names is never written through") {
        ScopedTempDir dir;
        const std::string path = dir.File("target.bin");
        const std::string decoy = dir.File("decoy.txt");
        {
            std::ofstream d(decoy, std::ios::binary);
            d << "decoy-contents";
        }
        // Predict the next suffixes from the shared counter and plant a symlink at each of the following
        // several names: the exclusive no-follow create must skip every one of them and still publish.
        const std::string probe = UniqueTempSuffix(); // ".part-<pid>-<k>"
        const std::size_t dash = probe.rfind('-');
        REQUIRE(dash != std::string::npos);
        const std::string prefix = probe.substr(0, dash + 1);
        const std::uint64_t k = std::stoull(probe.substr(dash + 1));
        std::vector<std::string> planted;
        for (std::uint64_t i = 1; i <= 3; ++i) {
            const std::string link = path + prefix + std::to_string(k + i);
            REQUIRE(::symlink(decoy.c_str(), link.c_str()) == 0);
            planted.push_back(link);
        }
        REQUIRE(Write(path, "SECRET"));
        CHECK(ReadAll(path) == "SECRET");
        CHECK(ReadAll(decoy) == "decoy-contents");
        for (std::size_t i = 0; i < planted.size(); ++i) {
            struct stat st {};
            CHECK(::lstat(planted[i].c_str(), &st) == 0); // the planted links are left alone
            CHECK(S_ISLNK(st.st_mode));
        }
    }

    TEST_CASE("POSIX: giving up after repeated collisions fails cleanly") {
        ScopedTempDir dir;
        const std::string path = dir.File("target.bin");
        const std::string probe = UniqueTempSuffix();
        const std::size_t dash = probe.rfind('-');
        const std::string prefix = probe.substr(0, dash + 1);
        const std::uint64_t k = std::stoull(probe.substr(dash + 1));
        // Occupy a long run of upcoming names with plain files.
        for (std::uint64_t i = 1; i <= 64; ++i) {
            std::ofstream((path + prefix + std::to_string(k + i)).c_str()) << "x";
        }
        std::string err;
        const AtomicWriteOptions opt;
        CHECK_FALSE(WriteFileAtomically(path, "y", 1, opt, err));
        CHECK_FALSE(err.empty());
        CHECK_FALSE(fs::exists(path));
    }
#endif

    TEST_CASE("UniqueTempSuffix is unique across threads and matches IsTempSiblingOf") {
        static constexpr int kThreads = 8;
        static constexpr int kPerThread = 100;
        std::vector<std::vector<std::string>> perThread(kThreads);
        std::vector<std::thread> threads;
        for (int t = 0; t < kThreads; ++t) {
            threads.emplace_back([&perThread, t]() {
                for (int i = 0; i < kPerThread; ++i) {
                    perThread[static_cast<std::size_t>(t)].push_back(UniqueTempSuffix());
                }
            });
        }
        for (std::size_t t = 0; t < threads.size(); ++t) {
            threads[t].join();
        }
        std::set<std::string> all;
        for (std::size_t t = 0; t < perThread.size(); ++t) {
            for (std::size_t i = 0; i < perThread[t].size(); ++i) {
                all.insert(perThread[t][i]);
                CHECK(IsTempSiblingOf("spec.pdf" + perThread[t][i], "spec.pdf"));
            }
        }
        CHECK(all.size() == static_cast<std::size_t>(kThreads) * kPerThread);
    }

    TEST_CASE("IsTempSiblingOf applies the exact suffix rule") {
        CHECK(IsTempSiblingOf("spec.pdf.part-12-3", "spec.pdf"));
        CHECK(IsTempSiblingOf("entry.json.part-1-0", "entry.json"));
        CHECK_FALSE(IsTempSiblingOf("spec.pdf", "spec.pdf"));          // the base itself
        CHECK_FALSE(IsTempSiblingOf("spec.part-2.pdf", "spec.pdf"));   // a different file
        CHECK_FALSE(IsTempSiblingOf("spec.pdf.part-2", "spec.pdf"));   // no counter
        CHECK_FALSE(IsTempSiblingOf("spec.pdf.part-2-x", "spec.pdf")); // non-digit counter
        CHECK_FALSE(IsTempSiblingOf("spec.pdf.part--3", "spec.pdf"));  // empty pid
        CHECK_FALSE(IsTempSiblingOf("spec.pdf.part-2-", "spec.pdf"));  // empty counter
        CHECK_FALSE(IsTempSiblingOf("spec.pdf.part-2-3.bak", "spec.pdf"));
        CHECK_FALSE(IsTempSiblingOf("xspec.pdf.part-2-3", "spec.pdf")); // different base
        CHECK_FALSE(IsTempSiblingOf("spec.pdf.tmp", "spec.pdf"));       // a legacy suffix is not a temp
        CHECK_FALSE(IsTempSiblingOf("", "spec.pdf"));
        CHECK(IsTempSiblingOf(".part-1-2", "")); // an empty base degenerates, no crash
    }

    TEST_CASE("FileContentEquals compares exact bytes") {
        ScopedTempDir dir;
        const std::string path = dir.File("f.bin");
        const std::string bytes("abc\0def", 7);
        REQUIRE(Write(path, bytes));
        CHECK(FileContentEquals(path, bytes.data(), bytes.size()));
        CHECK_FALSE(FileContentEquals(path, "abc", 3));              // file is longer
        CHECK_FALSE(FileContentEquals(path, "abc\0def!", 8));        // file is shorter
        CHECK_FALSE(FileContentEquals(path, "abc\0deX", 7));         // last byte differs
        CHECK_FALSE(FileContentEquals(dir.File("missing"), "x", 1)); // no such file
        CHECK_FALSE(FileContentEquals(path, nullptr, 3));            // null with a size
        REQUIRE(Write(dir.File("empty"), ""));
        CHECK(FileContentEquals(dir.File("empty"), nullptr, 0));
        CHECK_FALSE(FileContentEquals(dir.File("empty"), "x", 1));
        CHECK_FALSE(FileContentEquals(path, nullptr, 0)); // non-empty file vs empty data
    }

    TEST_CASE("FileContentEquals spans chunk boundaries") {
        ScopedTempDir dir;
        std::string big(200 * 1024 + 3, 'a');
        const std::string path = dir.File("big.bin");
        REQUIRE(Write(path, big));
        CHECK(FileContentEquals(path, big.data(), big.size()));
        big.back() = 'b';
        CHECK_FALSE(FileContentEquals(path, big.data(), big.size()));
        big.back() = 'a';
        big[64 * 1024] = 'z'; // first byte of the second chunk
        CHECK_FALSE(FileContentEquals(path, big.data(), big.size()));
        CHECK_FALSE(FileContentEquals(path, big.data(), big.size() - 1));
    }

    TEST_CASE("FileContentEquals on a directory is false, not a crash") {
        ScopedTempDir dir;
        CHECK_FALSE(FileContentEquals(dir.Path(), "x", 1));
    }
}
