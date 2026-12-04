// ConfigTempSweep — the startup sweep that removes the `<config>.part-<pid>-<n>` temp siblings a crash leaves in
// the config folder: only exact temp siblings of a known config name, only regular files, only past the grace age,
// and only directly in the folder. Real files in a private temp directory; the clock is injected.

#include "ConfigTempSweep.h"

#include "ConfigManager.h"
#include "FileTimeSeconds.h"

#include "ScopedTempDir.h"

#include <doctest/doctest.h>
#include <ghc/filesystem.hpp>

#include <algorithm>
#include <chrono>
#include <fstream>
#include <string>
#include <vector>

namespace fs = ghc::filesystem;
using smatchet::config_temp_sweep::FolderEntry;
using smatchet::config_temp_sweep::kDefaultGraceSeconds;
using smatchet::config_temp_sweep::KnownConfigFileNames;
using smatchet::config_temp_sweep::SelectOrphanTemps;
using smatchet::config_temp_sweep::SweepFolder;
using smatchet_tests::ScopedTempDir;

namespace {

constexpr std::int64_t kNow = 1000000;
constexpr std::int64_t kGrace = 600;

FolderEntry Entry(const std::string& name, std::int64_t ageSeconds, bool regular = true) {
    FolderEntry e;
    e.Name = name;
    e.LastModifiedEpochSec = kNow - ageSeconds;
    e.IsRegularFile = regular;
    return e;
}

void WriteText(const fs::path& file, const std::string& text) {
    std::ofstream out(file.string(), std::ios::binary | std::ios::trunc);
    out << text;
}

void SetAge(const fs::path& file, std::int64_t secondsAgo) {
    std::error_code ec;
    fs::last_write_time(file, fs::file_time_type::clock::now() - std::chrono::seconds(secondsAgo), ec);
    REQUIRE_FALSE(ec);
}

std::int64_t Now() { return smatchet::filetime::NowEpochSeconds<fs::file_time_type::clock>(); }

bool Exists(const fs::path& p) {
    std::error_code ec;
    return fs::exists(fs::symlink_status(p, ec));
}

} // namespace

TEST_SUITE("ConfigTempSweep") {

    TEST_CASE("only an aged regular temp sibling of a known name is selected") {
        const std::vector<std::string> known = {"smatchet_config.json", "smatchet_views.json"};
        const std::vector<FolderEntry> entries = {
            Entry("smatchet_config.json", 5000),
            Entry("smatchet_config.json.part-12-3", 5000),       // orphan
            Entry("smatchet_views.json.part-1-0", kGrace),       // orphan, exactly at the grace age
            Entry("smatchet_views.json.part-1-1", kGrace - 1),   // within grace: maybe another writer's
            Entry("smatchet_config.json.tmp", 5000),             // not the temp form
            Entry("smatchet_config.json.part-2", 5000),          // not the temp form
            Entry("smatchet_config.json.part-2-x", 5000),        // not the temp form
            Entry("notes.txt.part-1-2", 5000),                   // temp form, unknown base
            Entry("smatchet_config.json.part-7-7", 5000, false), // a symlink or directory
        };
        const std::vector<std::string> picked = SelectOrphanTemps(entries, known, kNow, kGrace);
        REQUIRE(picked.size() == 2);
        CHECK(picked[0] == "smatchet_config.json.part-12-3");
        CHECK(picked[1] == "smatchet_views.json.part-1-0");
    }

    TEST_CASE("the grace boundary: one second younger is kept, at the grace age it goes") {
        const std::vector<std::string> known = {"smatchet_config.json"};
        CHECK(SelectOrphanTemps({Entry("smatchet_config.json.part-1-1", kGrace - 1)}, known, kNow, kGrace).empty());
        CHECK(SelectOrphanTemps({Entry("smatchet_config.json.part-1-1", kGrace)}, known, kNow, kGrace).size() == 1);
        // A file time in the future (clock skew) is never old enough.
        CHECK(SelectOrphanTemps({Entry("smatchet_config.json.part-1-1", -100)}, known, kNow, kGrace).empty());
    }

    TEST_CASE("the known names cover the ConfigManager-owned config files") {
        const std::vector<std::string>& known = KnownConfigFileNames();
        const auto has = [&known](const std::string& path) {
            const std::string name = fs::path(path).filename().string();
            return std::find(known.begin(), known.end(), name) != known.end();
        };
        CHECK(has(ConfigManager::GetConfigPath()));
        CHECK(has(ConfigManager::GetViewsPath()));
        CHECK(has("smatchet_panes.json")); // GetPanesPath: ConfigManager_Panes.cpp is not linked into every rig
        CHECK(has("smatchet_drafts.json"));
        CHECK(has("smatchet_field_catalog_cache.json"));
        CHECK(kDefaultGraceSeconds >= 600);
    }

    TEST_CASE("the sweep removes an old orphan and keeps everything else") {
        ScopedTempDir root("smatchet_config_temp_sweep_");
        const fs::path folder = fs::path(root.Path()) / "config";
        const fs::path outside = fs::path(root.Path()) / "outside";
        fs::create_directories(folder);
        fs::create_directories(outside);

        const fs::path live = folder / "smatchet_config.json";
        const fs::path oldOrphan = folder / "smatchet_config.json.part-12-3";
        const fs::path freshOrphan = folder / "smatchet_views.json.part-40-1";
        const fs::path legacyTmp = folder / "smatchet_config.json.tmp";
        const fs::path userFile = folder / "notes.txt.part-1-2";
        const fs::path nestedDir = folder / "smatchet_panes.json.part-5-5";
        const fs::path nestedOrphan = nestedDir / "smatchet_config.json.part-6-6";
        const fs::path outsideOrphan = outside / "smatchet_config.json.part-1-1";
        for (const fs::path& p : {live, oldOrphan, freshOrphan, legacyTmp, userFile, outsideOrphan}) {
            WriteText(p, "{\"secret\":\"x\"}");
        }
        fs::create_directories(nestedDir);
        WriteText(nestedOrphan, "{}");
        for (const fs::path& p : {live, oldOrphan, legacyTmp, userFile, nestedOrphan, outsideOrphan}) {
            SetAge(p, 3600);
        }
        SetAge(nestedDir, 3600);
        SetAge(freshOrphan, 60);

        const std::size_t removed = SweepFolder(folder.string(), KnownConfigFileNames(), Now(), kDefaultGraceSeconds);

        CHECK(removed == 1);
        CHECK_FALSE(Exists(oldOrphan));
        CHECK(Exists(live));
        CHECK(Exists(freshOrphan));
        CHECK(Exists(legacyTmp));
        CHECK(Exists(userFile));
        CHECK(Exists(nestedDir));
        CHECK(Exists(nestedOrphan));  // no recursion
        CHECK(Exists(outsideOrphan)); // nothing outside the folder
    }

    TEST_CASE("the sweep neither follows nor deletes a symlink named like an orphan") {
        ScopedTempDir root("smatchet_config_temp_sweep_link_");
        const fs::path folder = fs::path(root.Path()) / "config";
        const fs::path outside = fs::path(root.Path()) / "outside";
        fs::create_directories(folder);
        fs::create_directories(outside);
        const fs::path target = outside / "precious.txt";
        WriteText(target, "keep me");
        SetAge(target, 3600);
        const fs::path link = folder / "smatchet_config.json.part-9-9";
        std::error_code linkEc;
        fs::create_symlink(target, link, linkEc);
        if (linkEc) {
            MESSAGE("symlinks unavailable here (" << linkEc.message() << "); case skipped");
            return;
        }

        const std::size_t removed = SweepFolder(folder.string(), KnownConfigFileNames(), Now(), kDefaultGraceSeconds);

        CHECK(removed == 0);
        CHECK(Exists(link));
        CHECK(Exists(target));
    }

    TEST_CASE("a missing or empty folder is a no-op") {
        ScopedTempDir root("smatchet_config_temp_sweep_none_");
        CHECK(SweepFolder((fs::path(root.Path()) / "absent").string(), KnownConfigFileNames(), Now(), 0) == 0);
        CHECK(SweepFolder(std::string(), KnownConfigFileNames(), Now(), 0) == 0);
    }
}
