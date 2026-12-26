// Release fixtures: every set under tests/fixtures/releases/ was written by a published build (its manifest.json says
// which, and how). These cases open each set with the code under test and check that the user's data is still
// there: cached tickets, queued offline creates, settings, saved views, panes. The dock layout file is checksummed
// only (see IsChecksumOnly).
//
// Two rules keep the suite honest:
//   - a set cannot be skipped. The directory listing and index.json must agree, the two releases the suite started
//     with must be present, and every file must match the digest its manifest recorded;
//   - the checks must be able to fail. The last cases damage a copy of a real set and require a reported problem.
//
// Nothing here writes under tests/fixtures/: a set is copied to a temporary directory before it is opened.

#include "../support/CacheSchemaDump.h"
#include "../support/ScopedTempDir.h"
#include "../support/TestEnvGuard.h"

#include "ConfigManager.h"
#include "Json/BoundedJsonParse.h"
#include "LocalCacheManager.h"
#include "Persistence/CacheFormatVersionPure.h"
#include "Sha256.h"

#include <SQLiteCpp/SQLiteCpp.h>
#include <doctest/doctest.h>
#include <ghc/filesystem.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstdint>
#include <fstream>
#include <set>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace {

namespace fs = ghc::filesystem;
using nlohmann::json;

const char* const kReleasesRoot = SMATCHET_TESTS_REPO_ROOT "/tests/fixtures/releases";
const char* const kSchemaSnapshot = SMATCHET_TESTS_REPO_ROOT "/tests/fixtures/cache-schema/schema-v1.txt";
const char* const kDbName = "Smatchet_LocalCache.sqlite";
const char* const kConfigName = "smatchet_config.json";
const char* const kViewsName = "smatchet_views.json";
const char* const kPanesName = "smatchet_panes.json";
/// The view the capture creates in every set (scripts/publish/capture-release-fixtures.py).
const char* const kFixtureViewName = "Release fixture view";
/// The capture refuses a larger set, so a larger file here is not one it wrote.
const std::uintmax_t kMaxFileBytes = 2u * 1024u * 1024u;

/// Every file a set may hold is either read by a case below or named here with the reason it is only checksummed.
/// A set with a file in neither list fails the inventory, so a new kind of captured file forces a reader.
bool HasReader(const std::string& file) {
    return file == kDbName || file == kConfigName || file == kViewsName || file == kPanesName;
}
bool IsChecksumOnly(const std::string& file) {
    // The dock layout is parsed by Dear ImGui inside a live UI context, which a unit test does not have; a layout
    // this build cannot use is reset by the layout-schema migration, never a data loss.
    return file == "imgui.ini";
}

/// The releases the suite started with. A set is added for every release and never removed, so these stay.
std::vector<std::string> FloorSets() { return {"v0.6.9", "v0.7.0"}; }

bool ReadWholeFile(const fs::path& path, std::string& out) {
    out.clear();
    std::error_code ec;
    const std::uintmax_t size = fs::file_size(path, ec);
    if (ec || size > kMaxFileBytes) {
        return false;
    }
    std::ifstream in(path.string(), std::ios::binary);
    if (!in) {
        return false;
    }
    out.resize(static_cast<std::size_t>(size));
    if (size != 0) {
        in.read(&out[0], static_cast<std::streamsize>(size));
    }
    return static_cast<std::uintmax_t>(in.gcount()) == size;
}

bool ReadJsonFile(const fs::path& path, json& out) {
    std::string text;
    if (!ReadWholeFile(path, text)) {
        return false;
    }
    std::string err;
    out = smatchet::json_safe::ParseBounded(text, err);
    return err.empty();
}

std::string StringAt(const json& object, const char* key) {
    const auto it = object.find(key);
    return (it != object.end() && it->is_string()) ? it->get<std::string>() : std::string();
}

/// The names in index.json's "sets"; empty when the file is missing or malformed.
std::vector<std::string> IndexedSets(const fs::path& root) {
    std::vector<std::string> sets;
    json index;
    if (!ReadJsonFile(root / "index.json", index) || !index.is_object()) {
        return sets;
    }
    const auto it = index.find("sets");
    if (it == index.end() || !it->is_array()) {
        return sets;
    }
    for (const json& entry : *it) {
        if (entry.is_string()) {
            sets.push_back(entry.get<std::string>());
        }
    }
    return sets;
}

/// One set's files against its manifest: listed files exist with the recorded size and digest, and nothing else is
/// in the directory.
void CheckSetFiles(const fs::path& setDir, const std::string& name, std::vector<std::string>& problems) {
    json manifest;
    if (!ReadJsonFile(setDir / "manifest.json", manifest) || !manifest.is_object()) {
        problems.push_back(name + ": manifest.json is missing or unreadable");
        return;
    }
    if (StringAt(manifest, "version") != name) {
        problems.push_back(name + ": the manifest names version '" + StringAt(manifest, "version") + "'");
    }
    std::set<std::string> listed;
    const auto files = manifest.find("files");
    if (files == manifest.end() || !files->is_array() || files->empty()) {
        problems.push_back(name + ": the manifest lists no file");
        return;
    }
    for (const json& entry : *files) {
        const std::string file = entry.is_object() ? StringAt(entry, "name") : std::string();
        if (file.empty() || fs::path(file).filename().string() != file) {
            problems.push_back(name + ": the manifest has a file entry that is not a plain name");
            continue;
        }
        listed.insert(file);
        if (!HasReader(file) && !IsChecksumOnly(file)) {
            problems.push_back(name + ": " + file + " has no reader in this suite (add one before adding the set)");
        }
        std::string bytes;
        if (!ReadWholeFile(setDir / file, bytes)) {
            problems.push_back(name + ": " + file + " is listed but cannot be read");
            continue;
        }
        const auto size = entry.find("size");
        if (size == entry.end() || !size->is_number_unsigned() || size->get<std::uint64_t>() != bytes.size()) {
            problems.push_back(name + ": " + file + " is not the size its manifest recorded");
        }
        if (smatchet::hashing::Sha256Hex(bytes) != StringAt(entry, "sha256")) {
            problems.push_back(name + ": " + file + " does not match the digest its manifest recorded");
        }
    }
    if (listed.count(kDbName) == 0 || listed.count(kConfigName) == 0) {
        problems.push_back(name + ": the set lacks the cache database or the config file");
    }
    std::error_code ec;
    for (fs::directory_iterator it(setDir, ec), end; !ec && it != end; it.increment(ec)) {
        const std::string file = it->path().filename().string();
        if (file != "manifest.json" && listed.count(file) == 0) {
            problems.push_back(name + ": " + file + " is in the directory but not in the manifest");
        }
    }
    if (ec) {
        problems.push_back(name + ": the directory could not be listed: " + ec.message());
    }
}

/// Everything that would let a set go unchecked or unnoticed. Empty when the tree is sound.
std::vector<std::string> CheckInventory(const fs::path& root, const std::vector<std::string>& required) {
    std::vector<std::string> problems;
    std::error_code ec;
    if (!fs::is_directory(root, ec)) {
        problems.push_back("the releases directory does not exist: " + root.string());
        return problems;
    }
    const std::vector<std::string> indexed = IndexedSets(root);
    if (indexed.empty()) {
        problems.push_back("index.json is missing, unreadable, or names no set");
    }
    const std::set<std::string> inIndex(indexed.begin(), indexed.end());
    if (inIndex.size() != indexed.size()) {
        problems.push_back("index.json names a set twice");
    }
    std::set<std::string> onDisk;
    for (fs::directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
        const std::string name = it->path().filename().string();
        // "_capture-input" and other "_" directories hold no set.
        if (it->is_directory() && !name.empty() && name[0] != '_') {
            onDisk.insert(name);
        }
    }
    if (ec) {
        problems.push_back("the releases directory could not be listed: " + ec.message());
    }
    for (const std::string& name : onDisk) {
        if (inIndex.count(name) == 0) {
            problems.push_back(name + ": a set directory that index.json does not name (it would go unchecked)");
        }
    }
    for (const std::string& name : required) {
        if (inIndex.count(name) == 0) {
            problems.push_back(name + ": a required release has no set in index.json");
        }
    }
    for (const std::string& name : inIndex) {
        if (onDisk.count(name) == 0) {
            problems.push_back(name + ": index.json names a set that has no directory");
            continue;
        }
        CheckSetFiles(root / name, name, problems);
    }
    return problems;
}

/// Copies every listed file of a set (not the manifest) into `dest`.
bool CopySetFiles(const fs::path& setDir, const json& manifest, const fs::path& dest) {
    for (const json& entry : manifest.at("files")) {
        const std::string file = StringAt(entry, "name");
        std::error_code ec;
        fs::copy_file(setDir / file, dest / file, fs::copy_options::overwrite_existing, ec);
        if (ec) {
            return false;
        }
    }
    return true;
}

int RawUserVersion(const std::string& dbPath) {
    SQLite::Database db(dbPath, SQLite::OPEN_READONLY);
    return db.execAndGet("PRAGMA user_version").getInt();
}

std::int64_t RawCount(const std::string& dbPath, const std::string& table) {
    SQLite::Database db(dbPath, SQLite::OPEN_READONLY);
    std::string quoted = "\"";
    for (const char c : table) {
        quoted += c;
        if (c == '"') {
            quoted += '"';
        }
    }
    quoted += '"';
    return db.execAndGet("SELECT COUNT(*) FROM " + quoted).getInt64();
}

/// The tables whose rows are the user's data: an open must leave exactly the rows the released build wrote.
bool IsUserDataTable(const std::string& table) {
    return table == "tickets_v2" || table == "ticket_field_values_v2" || table == "ticket_field_rich_values_v2" ||
           table == "pending_creates" || table == "pending_creates_dead";
}

template <typename Row>
void CheckQueueRows(const std::vector<Row>& actual, const json& expected, const char* what,
                    std::vector<std::string>& problems) {
    if (!expected.is_array() || actual.size() != expected.size()) {
        problems.push_back(std::string(what) + ": " + std::to_string(actual.size()) + " row(s), the manifest expects " +
                           std::to_string(expected.is_array() ? expected.size() : 0u));
        return;
    }
    for (std::size_t i = 0; i < actual.size(); ++i) {
        if (actual[i].Payload != StringAt(expected[i], "payload")) {
            problems.push_back(std::string(what) + ": row " + std::to_string(i) + " lost or changed its payload");
        }
        if (actual[i].BackendKey != StringAt(expected[i], "backend_key")) {
            problems.push_back(std::string(what) + ": row " + std::to_string(i) + " changed its backend key");
        }
    }
}

/// What the manifest expects of the open cache: tickets with their summaries, both queues.
void CheckCacheRows(LocalCacheManager& cache, const json& expect, std::vector<std::string>& problems) {
    const json& tickets = expect.at("tickets");
    if (!tickets.is_array() || tickets.empty()) {
        problems.push_back("the manifest expects no ticket");
        return;
    }
    for (const json& ticket : tickets) {
        const std::string backendKey = StringAt(ticket, "backend_key");
        const std::string id = StringAt(ticket, "id");
        CachedTicket found;
        if (!cache.TryGetTicket(backendKey, id, found)) {
            problems.push_back("ticket " + id + " is not in the cache any more");
            continue;
        }
        const auto summary = found.fieldValues.find("summary");
        if (summary == found.fieldValues.end() || summary->second != StringAt(ticket, "summary")) {
            problems.push_back("ticket " + id + " lost or changed its summary");
        }
    }
    for (const json& key : expect.at("backend_keys")) {
        const std::string backendKey = key.is_string() ? key.get<std::string>() : std::string();
        std::size_t expected = 0;
        for (const json& ticket : tickets) {
            expected += StringAt(ticket, "backend_key") == backendKey ? 1u : 0u;
        }
        if (cache.GetAllTicketIds(backendKey).size() != expected) {
            problems.push_back("backend '" + backendKey + "' does not hold the " + std::to_string(expected) +
                               " ticket(s) the manifest expects");
        }
    }
    CheckQueueRows(cache.LoadPendingCreates(), expect.at("pending_creates"), "pending_creates", problems);
    CheckQueueRows(cache.LoadDeadPendingCreates(), expect.at("pending_creates_dead"), "pending_creates_dead", problems);
    if (expect.at("pending_creates").empty() && expect.at("pending_creates_dead").empty()) {
        problems.push_back("the manifest expects no queued create in either table");
    }
}

/// Schema lines of the snapshot that the opened file lacks. Table and column presence only: a column an old build
/// created and a column a later ALTER TABLE added may differ in their default, which the additive rule allows.
std::vector<std::string> MissingSchemaNames(const std::string& dbPath) {
    std::vector<std::string> have;
    {
        SQLite::Database db(dbPath, SQLite::OPEN_READONLY);
        have = smatchet_tests::DumpCacheSchema(db);
    }
    const auto nameOf = [](const std::string& line) -> std::string {
        // "table <t>" and "  column <t>.<c> <type> ..." carry the name as their second word.
        const std::size_t start = line.find_first_not_of(' ');
        const bool isTable = line.compare(0, 6, "table ") == 0;
        const bool isColumn = start != std::string::npos && line.compare(start, 7, "column ") == 0;
        if (!isTable && !isColumn) {
            return std::string();
        }
        const std::size_t word = line.find(' ', start) + 1;
        return (isTable ? "table " : "column ") + line.substr(word, line.find(' ', word) - word);
    };
    std::set<std::string> haveNames;
    for (const std::string& line : have) {
        const std::string name = nameOf(line);
        if (!name.empty()) {
            haveNames.insert(name);
        }
    }
    std::set<std::string> omitted;
#if !defined(SMATCHET_WITH_AI)
    omitted.insert("ai_chat_messages");
#endif
    std::vector<std::string> wanted;
    std::ifstream in(kSchemaSnapshot);
    for (std::string line; std::getline(in, line);) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        wanted.push_back(line);
    }
    std::vector<std::string> missing;
    if (wanted.empty()) {
        missing.push_back("<the schema snapshot could not be read>");
    }
    for (const std::string& line : smatchet_tests::WithoutTables(wanted, omitted)) {
        const std::string name = nameOf(line);
        if (!name.empty() && haveNames.count(name) == 0) {
            missing.push_back(name);
        }
    }
    return missing;
}

/// Opens a COPY of the set's cache with the code under test, as an upgrade to this build would, and reports every
/// way the user's data did not survive. `dbPath` is the copy.
std::vector<std::string> CheckCacheSurvives(const std::string& dbPath, const json& manifest) {
    std::vector<std::string> problems;
    const json& expect = manifest.at("expect");
    try {
        if (RawUserVersion(dbPath) != expect.at("user_version").get<int>()) {
            problems.push_back("the file's user_version is not the one its manifest recorded");
        }
        {
            LocalCacheManager cache(dbPath);
            if (cache.RecoveryReport().Rebuilt || cache.CorruptionSuspected()) {
                problems.push_back("the open treated the released build's file as corrupt");
            }
            if (cache.ReadFormatVersion() != smatchet::persistence::kCacheFormatVersion) {
                problems.push_back("the open did not stamp the file with the current format version");
            }
            CheckCacheRows(cache, expect, problems);
            // Two of the start-up migrations. The released builds already ran both (their flags are in the file),
            // so these must find nothing to do and change nothing; the one with work left on these files is the
            // identity re-key, which has its own case below.
            for (const json& key : expect.at("backend_keys")) {
                const std::string backendKey = key.get<std::string>();
                (void)cache.RunOneTimeTicketsV2CopyMigration(backendKey);
                (void)cache.RunOneTimePendingQueueBackendKeyStamp(backendKey);
            }
            std::vector<std::string> after;
            CheckCacheRows(cache, expect, after);
            for (const std::string& problem : after) {
                problems.push_back("after the one-time migrations: " + problem);
            }
        }
        for (const auto& table : expect.at("tables").items()) {
            const std::int64_t before = table.value().get<std::int64_t>();
            const std::int64_t now = RawCount(dbPath, table.key());
            if (IsUserDataTable(table.key()) ? now != before : now < before) {
                problems.push_back("table " + table.key() + " holds " + std::to_string(now) + " row(s), the released " +
                                   "build wrote " + std::to_string(before));
            }
        }
        for (const std::string& name : MissingSchemaNames(dbPath)) {
            problems.push_back("after the open the file lacks " + name);
        }
    } catch (const std::exception& ex) {
        problems.push_back(std::string("the cache could not be opened or read: ") + ex.what());
    }
    return problems;
}

/// The panes file as ConfigManager loads it against the file's own JSON: a loader that drops what it cannot parse
/// returns defaults without saying so, so every captured pane, its tracker and view, and the focus are compared.
void CheckPanesSurvive(const fs::path& panesPath, std::vector<std::string>& problems) {
    std::error_code ec;
    if (!fs::exists(panesPath, ec)) {
        problems.push_back("the set has no panes file");
        return;
    }
    json raw;
    if (!ReadJsonFile(panesPath, raw) || !raw.is_object() || !raw.contains("panes") || !raw["panes"].is_array() ||
        raw["panes"].empty()) {
        problems.push_back("the panes file holds no pane to compare");
        return;
    }
    const PersistentPanesFile loaded = ConfigManager::LoadPanesFromDisk();
    if (loaded.FromUnreadableFile || loaded.Panes.size() != raw["panes"].size()) {
        problems.push_back("the panes file no longer loads every captured pane");
        return;
    }
    for (std::size_t i = 0; i < loaded.Panes.size(); ++i) {
        const json& want = raw["panes"][i];
        const GridPaneDescriptor& pane = loaded.Panes[i];
        if (pane.Id != StringAt(want, "id") || pane.ViewId != StringAt(want, "view_id") ||
            pane.BackendKey != StringAt(want, "backend_key") || pane.Title != StringAt(want, "title")) {
            problems.push_back("pane " + std::to_string(i) + " lost its id, title, tracker or view");
        }
    }
    if (loaded.FocusedPaneId != StringAt(raw, "focused_pane_id")) {
        problems.push_back("the panes file lost its focused pane");
    }
}

/// Loads the set's settings files through ConfigManager from a private user-data directory.
std::vector<std::string> CheckSettingsSurvive(const fs::path& setDir, const json& manifest) {
    std::vector<std::string> problems;
    smatchet_tests::TestEnvGuard env;
    if (!CopySetFiles(setDir, manifest, fs::path(env.Dir()))) {
        problems.push_back("the set could not be copied to a temporary directory");
        return problems;
    }
    ConfigManager::InvalidateCache();

    bool unreadable = false;
    const json merged = ConfigManager::LoadMergedConfigJson(&unreadable);
    if (unreadable || !merged.is_object()) {
        problems.push_back("the config file is unreadable to this build");
        return problems;
    }
    // The setting the capture changed, and the one it started from.
    if (StringAt(merged, "log_min_level") != "debug") {
        problems.push_back("the config lost the log level the capture set");
    }
    if (merged.value("read_only_mode", true)) {
        problems.push_back("the config lost read_only_mode=false");
    }
    const json& layout = manifest.at("expect").at("layout_schema_version");
    if (layout.is_number_integer() && merged.value("layout_schema_version", -1) != layout.get<int>()) {
        problems.push_back("the config's layout_schema_version is not the one its manifest recorded");
    }
    const TrackerConfig cfg = ConfigManager::Load();
    if (cfg.FromUnreadableFile) {
        problems.push_back("ConfigManager::Load fell back to defaults");
    }
    if (cfg.LayoutSchemaVersion > ConfigManager::kCurrentLayoutSchemaVersion) {
        problems.push_back("the config claims a layout schema newer than this build");
    }

    std::error_code ec;
    if (fs::exists(fs::path(env.Dir()) / kViewsName, ec)) {
        const PersistentViewsFile views = ConfigManager::LoadPersistentViewsFromDisk();
        bool found = false;
        for (const auto& backend : views.Backends) {
            for (const ViewDefinition& view : backend.second.Views) {
                found = found || view.Name == kFixtureViewName;
            }
        }
        if (views.FromUnreadableFile || !found) {
            problems.push_back("the saved views file no longer holds the view the capture created");
        }
    } else {
        problems.push_back("the set has no saved views file");
    }
    CheckPanesSurvive(fs::path(env.Dir()) / kPanesName, problems);
    return problems;
}

std::string Joined(const std::vector<std::string>& problems) {
    std::string out;
    for (const std::string& problem : problems) {
        out += "\n  - " + problem;
    }
    return out;
}

void WriteText(const fs::path& path, const std::string& text) {
    std::ofstream out(path.string(), std::ios::binary | std::ios::trunc);
    out << text;
    REQUIRE(out.good());
}

bool AnyContains(const std::vector<std::string>& problems, const char* needle) {
    return std::any_of(problems.begin(), problems.end(),
                       [&](const std::string& problem) { return problem.find(needle) != std::string::npos; });
}

/// A copy of the first committed set's cache in `dir`, with its manifest in `manifestOut`.
std::string CopyFirstSetDatabase(const smatchet_tests::ScopedTempDir& dir, json& manifestOut) {
    const std::vector<std::string> sets = IndexedSets(kReleasesRoot);
    REQUIRE_FALSE(sets.empty());
    const fs::path setDir = fs::path(kReleasesRoot) / sets.front();
    REQUIRE(ReadJsonFile(setDir / "manifest.json", manifestOut));
    REQUIRE(CopySetFiles(setDir, manifestOut, fs::path(dir.Path())));
    return dir.File(kDbName);
}

} // namespace

TEST_CASE("release fixtures: every set is indexed, complete and byte-identical to its manifest") {
    const std::vector<std::string> problems = CheckInventory(kReleasesRoot, FloorSets());
    CHECK_MESSAGE(problems.empty(), "release fixture inventory:" << Joined(problems));
    CHECK(IndexedSets(kReleasesRoot).size() >= FloorSets().size());
}

TEST_CASE("release fixtures: this build opens every released build's cache without losing a row") {
    const std::vector<std::string> sets = IndexedSets(kReleasesRoot);
    REQUIRE_MESSAGE(sets.size() >= FloorSets().size(), "no set to open would be a pass that checks nothing");
    std::size_t opened = 0;
    for (const std::string& name : sets) {
        CAPTURE(name);
        const fs::path setDir = fs::path(kReleasesRoot) / name;
        json manifest;
        REQUIRE(ReadJsonFile(setDir / "manifest.json", manifest));
        smatchet_tests::ScopedTempDir scratch("smatchet_release_fixture_");
        REQUIRE(CopySetFiles(setDir, manifest, fs::path(scratch.Path())));
        const std::string dbPath = scratch.File(kDbName);

        const std::vector<std::string> first = CheckCacheSurvives(dbPath, manifest);
        CHECK_MESSAGE(first.empty(), name << ":" << Joined(first));
        // A second start finds the same data: nothing about the upgrade was one-shot. The file is stamped now, so
        // the recorded user_version is compared against the stamp instead.
        json again = manifest;
        again["expect"]["user_version"] = smatchet::persistence::kCacheFormatVersion;
        const std::vector<std::string> second = CheckCacheSurvives(dbPath, again);
        CHECK_MESSAGE(second.empty(), name << " (second open):" << Joined(second));
        ++opened;
    }
    CHECK(opened == sets.size());
}

/// `expect` with every row moved from `from` to `to`, as the identity re-key does.
json ExpectUnderKey(json expect, const std::string& from, const std::string& to) {
    for (const char* list : {"tickets", "pending_creates", "pending_creates_dead"}) {
        for (json& row : expect[list]) {
            if (StringAt(row, "backend_key") == from) {
                row["backend_key"] = to;
            }
        }
    }
    for (json& key : expect["backend_keys"]) {
        if (key.is_string() && key.get<std::string>() == from) {
            key = to;
        }
    }
    return expect;
}

TEST_CASE("release fixtures: the move to site keys keeps every ticket and queued create") {
    // The one start-up migration these files have not been through: rows under the tracker-type key move to a
    // site-and-account key. The pair is given here because the captured config names no site.
    const std::vector<std::string> sets = IndexedSets(kReleasesRoot);
    REQUIRE_MESSAGE(sets.size() >= FloorSets().size(), "no set to migrate would be a pass that checks nothing");
    for (const std::string& name : sets) {
        CAPTURE(name);
        const fs::path setDir = fs::path(kReleasesRoot) / name;
        json manifest;
        REQUIRE(ReadJsonFile(setDir / "manifest.json", manifest));
        smatchet_tests::ScopedTempDir scratch("smatchet_release_rekey_");
        REQUIRE(CopySetFiles(setDir, manifest, fs::path(scratch.Path())));

        json expect = manifest.at("expect");
        REQUIRE_FALSE(expect.at("backend_keys").empty());
        std::vector<std::pair<std::string, std::string>> pairs;
        for (const json& key : manifest.at("expect").at("backend_keys")) {
            const std::string from = key.get<std::string>();
            const std::string to = from + "@fixture.example/FIX";
            pairs.emplace_back(from, to);
            expect = ExpectUnderKey(expect, from, to);
        }
        LocalCacheManager cache(scratch.File(kDbName));
        // A later release may have made the move itself (its completion flag is in the file). The call must then
        // move nothing and leave every row where the release put it.
        const bool alreadyMoved = cache.HasCacheMetaFlag("cache_identity_rekey_v1");
        const std::size_t moved = cache.RunOneTimeCacheIdentityRekey(pairs);
        if (alreadyMoved) {
            CHECK(moved == 0u);
            std::vector<std::string> untouched;
            CheckCacheRows(cache, manifest.at("expect"), untouched);
            CHECK_MESSAGE(untouched.empty(), name << " (already moved):" << Joined(untouched));
            continue;
        }
        CHECK(moved > 0u);
        std::vector<std::string> problems;
        CheckCacheRows(cache, expect, problems);
        CHECK_MESSAGE(problems.empty(), name << " (after the move):" << Joined(problems));
        // Nothing is left behind under the old key.
        for (const auto& pair : pairs) {
            CHECK(cache.GetAllTicketIds(pair.first).empty());
        }
    }
}

TEST_CASE("release fixtures: this build reads every released build's settings and saved views") {
    const std::vector<std::string> sets = IndexedSets(kReleasesRoot);
    REQUIRE_MESSAGE(sets.size() >= FloorSets().size(), "no set to load would be a pass that checks nothing");
    for (const std::string& name : sets) {
        CAPTURE(name);
        const fs::path setDir = fs::path(kReleasesRoot) / name;
        json manifest;
        REQUIRE(ReadJsonFile(setDir / "manifest.json", manifest));
        const std::vector<std::string> problems = CheckSettingsSurvive(setDir, manifest);
        CHECK_MESSAGE(problems.empty(), name << ":" << Joined(problems));
    }
}

TEST_CASE("release fixtures: the inventory check reports a set that would go unchecked") {
    smatchet_tests::ScopedTempDir dir("smatchet_release_inventory_");
    const fs::path root(dir.Path());
    CHECK(AnyContains(CheckInventory(root / "absent", {}), "does not exist"));
    CHECK(AnyContains(CheckInventory(root, {}), "names no set"));

    std::error_code ec;
    fs::create_directories(root / "v1.0.0", ec);
    fs::create_directories(root / "_capture-input", ec);
    WriteText(root / "v1.0.0" / "data.json", "{}");
    const std::string digest = smatchet::hashing::Sha256Hex("{}");
    const std::string entry = "{\"name\": \"data.json\", \"size\": 2, \"sha256\": \"" + digest + "\"}";
    WriteText(root / "v1.0.0" / "manifest.json", "{\"version\": \"v1.0.0\", \"files\": [" + entry + "]}");

    SUBCASE("a set directory the index does not name") {
        WriteText(root / "index.json", "{\"schema\": 1, \"sets\": [\"v0.9.0\"]}");
        const std::vector<std::string> problems = CheckInventory(root, {});
        CHECK(AnyContains(problems, "v1.0.0: a set directory that index.json does not name"));
        CHECK(AnyContains(problems, "v0.9.0: index.json names a set that has no directory"));
    }
    SUBCASE("a required release without a set") {
        WriteText(root / "index.json", "{\"schema\": 1, \"sets\": [\"v1.0.0\"]}");
        CHECK(AnyContains(CheckInventory(root, {"v2.0.0"}), "v2.0.0: a required release has no set"));
    }
    SUBCASE("a file changed after the capture, and a file the manifest does not list") {
        WriteText(root / "index.json", "{\"schema\": 1, \"sets\": [\"v1.0.0\"]}");
        WriteText(root / "v1.0.0" / "data.json", "[]");
        WriteText(root / "v1.0.0" / "extra.json", "{}");
        const std::vector<std::string> problems = CheckInventory(root, {});
        CHECK(AnyContains(problems, "data.json does not match the digest"));
        CHECK(AnyContains(problems, "extra.json is in the directory but not in the manifest"));
        CHECK(AnyContains(problems, "data.json has no reader in this suite"));
        // This synthetic set has no database, which the check also reports.
        CHECK(AnyContains(problems, "lacks the cache database"));
    }
    SUBCASE("a set whose manifest is missing") {
        WriteText(root / "index.json", "{\"schema\": 1, \"sets\": [\"v1.0.0\"]}");
        fs::remove(root / "v1.0.0" / "manifest.json", ec);
        CHECK(AnyContains(CheckInventory(root, {}), "manifest.json is missing or unreadable"));
    }
}

TEST_CASE("release fixtures: the cache check reports lost rows and an unreadable file") {
    smatchet_tests::ScopedTempDir dir("smatchet_release_damage_");
    json manifest;
    const std::string dbPath = CopyFirstSetDatabase(dir, manifest);

    SUBCASE("a ticket the released build cached is gone") {
        {
            SQLite::Database db(dbPath, SQLite::OPEN_READWRITE);
            const std::string id = manifest.at("expect").at("tickets").at(0).at("id").get<std::string>();
            SQLite::Statement drop(db, "DELETE FROM tickets_v2 WHERE id = ?");
            drop.bind(1, id);
            REQUIRE(drop.exec() == 1);
        }
        const std::vector<std::string> problems = CheckCacheSurvives(dbPath, manifest);
        CHECK(AnyContains(problems, "is not in the cache any more"));
        CHECK(AnyContains(problems, "table tickets_v2 holds"));
    }
    SUBCASE("the queued create is gone") {
        {
            SQLite::Database db(dbPath, SQLite::OPEN_READWRITE);
            db.exec("DELETE FROM pending_creates");
            db.exec("DELETE FROM pending_creates_dead");
        }
        CHECK(AnyContains(CheckCacheSurvives(dbPath, manifest), "pending_creates"));
    }
    SUBCASE("the file is not a database any more") {
        WriteText(dbPath, std::string(4096, 'x'));
        CHECK(AnyContains(CheckCacheSurvives(dbPath, manifest), "could not be opened or read"));
    }
    SUBCASE("the open rebuilt the file instead of reading it") {
        // The header survives, so the version read works; the schema page behind it does not, so the open moves
        // the file aside and starts an empty one. That is the outcome the check exists to report.
        std::string bytes;
        REQUIRE(ReadWholeFile(dbPath, bytes));
        REQUIRE(bytes.size() > 4096u);
        std::fill(bytes.begin() + 100, bytes.begin() + 4096, 'x');
        WriteText(dbPath, bytes);
        const std::vector<std::string> problems = CheckCacheSurvives(dbPath, manifest);
        CHECK(AnyContains(problems, "treated the released build's file as corrupt"));
        CHECK(AnyContains(problems, "is not in the cache any more"));
    }
}

TEST_CASE("release fixtures: the settings check reports a lost view and an unreadable config") {
    const std::vector<std::string> sets = IndexedSets(kReleasesRoot);
    REQUIRE_FALSE(sets.empty());
    json manifest;
    REQUIRE(ReadJsonFile(fs::path(kReleasesRoot) / sets.front() / "manifest.json", manifest));
    smatchet_tests::ScopedTempDir damaged("smatchet_release_settings_");
    REQUIRE(CopySetFiles(fs::path(kReleasesRoot) / sets.front(), manifest, fs::path(damaged.Path())));

    SUBCASE("the saved views no longer hold the captured view") {
        WriteText(fs::path(damaged.Path()) / kViewsName, "{\"version\": 2, \"backends\": {}}");
        CHECK(AnyContains(CheckSettingsSurvive(fs::path(damaged.Path()), manifest), "no longer holds the view"));
    }
    SUBCASE("the config lost the setting the capture changed") {
        WriteText(fs::path(damaged.Path()) / kConfigName, "{\"read_only_mode\": false}");
        CHECK(AnyContains(CheckSettingsSurvive(fs::path(damaged.Path()), manifest), "lost the log level"));
    }
    SUBCASE("a captured pane is gone") {
        WriteText(fs::path(damaged.Path()) / kPanesName,
                  "{\"version\": 1, \"focused_pane_id\": \"main\", \"panes\": [{\"id\": \"main\"}, 7]}");
        CHECK(AnyContains(CheckSettingsSurvive(fs::path(damaged.Path()), manifest), "pane"));
    }
    SUBCASE("the panes file is not JSON any more") {
        WriteText(fs::path(damaged.Path()) / kPanesName, "{ not json");
        CHECK(AnyContains(CheckSettingsSurvive(fs::path(damaged.Path()), manifest), "panes file"));
    }
    SUBCASE("the config is not JSON any more") {
        WriteText(fs::path(damaged.Path()) / kConfigName, "{ not json");
        CHECK_FALSE(CheckSettingsSurvive(fs::path(damaged.Path()), manifest).empty());
    }
}
