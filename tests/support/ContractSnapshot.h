#ifndef SMATCHET_TESTS_CONTRACT_SNAPSHOT_H
#define SMATCHET_TESTS_CONTRACT_SNAPSHOT_H

// Frozen contract surfaces (release gate R6, docs/audits/TESTING_INFRA_AUDIT.md § 6). A surface's test builds
// an entry map from the running code and compares it, exactly, with a checked-in text file under tests/contracts/.
// A difference fails the test with one line per entry and says whether the change breaks callers or only adds to
// the surface. A normal run only reads: the file is rewritten only when SMATCHET_UPDATE_CONTRACT_SNAPSHOTS=1 is
// set, which scripts/dev/update-contract-snapshots.sh does, and never while CI is set. The rule a snapshot change
// follows is tests/contracts/README.md. Header-only, stdlib only.

#include <cstddef>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <map>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace smatchet_tests {
namespace contract {

/// One surface as `id -> value`. The map's ordering is the file's ordering.
typedef std::map<std::string, std::string> Entries;

/// True when an entry that the snapshot does not hold breaks existing callers, such as a new required argument.
typedef std::function<bool(const std::string& id, const std::string& value, const Entries& snapshot)> AddedIsBreakingFn;

const char* const kUpdateCommand = "bash scripts/dev/update-contract-snapshots.sh";

struct Surface {
    std::string Name;                           ///< short name shown in messages, e.g. "commands"
    std::string FileName;                       ///< file under tests/contracts/, e.g. "commands.snap"
    std::string Profile;                        ///< one line: which build and which inputs the entries come from
    std::string UpdateCommand = kUpdateCommand; ///< what rewrites the file; named in its header and in failures
    /// Fewest entries the surface can hold. Both the generated map and the file must reach it, so an empty
    /// generator or an emptied file fails where zero would otherwise equal zero.
    std::size_t MinEntries = 1;
    AddedIsBreakingFn AddedIsBreaking; ///< optional; an added entry is additive when unset
};

enum class DifferenceKind { Removed, Changed, Added, AddedBreaking };

struct Difference {
    DifferenceKind Kind = DifferenceKind::Changed;
    std::string Id;
    std::string Snapshot; ///< value in the file; empty for an added entry
    std::string Actual;   ///< value from the code; empty for a removed entry
};

struct Comparison {
    std::vector<Difference> Differences;
    std::size_t Removed = 0;
    std::size_t Changed = 0;
    std::size_t Added = 0;
    std::size_t AddedBreaking = 0;

    bool Same() const { return Differences.empty(); }
    /// A removed or changed entry, or an added one the surface marks as breaking.
    bool Breaking() const { return Removed + Changed + AddedBreaking > 0; }
};

struct Outcome {
    bool Ok = false;
    bool Updated = false; ///< the file was rewritten by this call
    std::string Message;
};

/// Where the request to rewrite comes from. Read from the environment in production; set directly by the helper's
/// own tests.
struct UpdatePolicy {
    bool UpdateRequested = false;
    bool RunningOnCi = false;
};

const char* const kEntrySeparator = " => ";
const char* const kUpdateEnvVar = "SMATCHET_UPDATE_CONTRACT_SNAPSHOTS";
const std::size_t kMaxSnapshotBytes = 8u * 1024u * 1024u;
const std::size_t kMaxReportedDifferences = 200;

/// Writes are asked for with exactly "1", as scripts/dev/update-contract-snapshots.sh sets it: "false" or "0"
/// must not rewrite a snapshot. CI counts when the variable is non-empty, as in that script, so `CI=0` or
/// `CI=false` still refuses a write.
inline UpdatePolicy PolicyFromValues(const char* update, const char* ci) {
    UpdatePolicy policy;
    policy.UpdateRequested = update != nullptr && std::string(update) == "1";
    policy.RunningOnCi = ci != nullptr && ci[0] != '\0';
    return policy;
}

inline UpdatePolicy PolicyFromEnvironment() { return PolicyFromValues(std::getenv(kUpdateEnvVar), std::getenv("CI")); }

/// An id or value the one-line format cannot hold: empty id, a line break, an id that holds the separator or
/// starts like a comment. Returns the reason, or an empty string when the entry is fine.
inline std::string EntryFormatProblem(const std::string& id, const std::string& value) {
    if (id.empty()) {
        return "an entry has an empty id";
    }
    if (id[0] == '#' || id[0] == ' ' || id.back() == ' ') {
        return "id '" + id + "' starts with '#' or has a space at an end";
    }
    // " =>" at the end counts too: followed by the separator it reads back as an earlier, shorter id.
    static const std::string kSeparatorStem = " =>";
    const bool endsInStem = id.size() >= kSeparatorStem.size() &&
                            id.compare(id.size() - kSeparatorStem.size(), kSeparatorStem.size(), kSeparatorStem) == 0;
    if (id.find(kEntrySeparator) != std::string::npos || endsInStem) {
        return "id '" + id + "' holds the separator";
    }
    if (id.find_first_of("\r\n") != std::string::npos || value.find_first_of("\r\n") != std::string::npos) {
        return "entry '" + id + "' holds a line break";
    }
    return std::string();
}

/// The file text for `entries`. Fails, leaving `text` alone, when an entry does not fit the format.
inline bool Serialize(const Surface& surface, const Entries& entries, std::string& text, std::string& error) {
    std::ostringstream out;
    out << "# Smatchet contract snapshot: " << surface.Name << "\n";
    out << "# Profile: " << surface.Profile << "\n";
    out << "# Generated from the running code. Do not edit by hand: " << surface.UpdateCommand << "\n";
    out << "# A change to this file is a contract change. Rule: tests/contracts/README.md\n";
    for (const auto& entry : entries) {
        const std::string problem = EntryFormatProblem(entry.first, entry.second);
        if (!problem.empty()) {
            error = problem;
            return false;
        }
        out << entry.first << kEntrySeparator << entry.second << "\n";
    }
    text = out.str();
    return true;
}

/// Reads snapshot text back into `entries`. Comment and blank lines are skipped; a trailing CR is dropped, so a
/// checkout that converts line ends still compares equal. Fails on a line without the separator or a repeated id.
inline bool Parse(const std::string& text, Entries& entries, std::string& error) {
    entries.clear();
    const std::string separator(kEntrySeparator);
    std::size_t lineNumber = 0;
    std::size_t begin = 0;
    while (begin < text.size()) {
        std::size_t end = text.find('\n', begin);
        if (end == std::string::npos) {
            end = text.size();
        }
        std::string line = text.substr(begin, end - begin);
        begin = end + 1;
        ++lineNumber;
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        if (line.empty() || line[0] == '#') {
            continue;
        }
        const std::size_t at = line.find(separator);
        if (at == std::string::npos || at == 0) {
            error = "line " + std::to_string(lineNumber) + " is not '<id>" + separator + "<value>'";
            return false;
        }
        const std::string id = line.substr(0, at);
        if (!entries.emplace(id, line.substr(at + separator.size())).second) {
            error = "line " + std::to_string(lineNumber) + " repeats id '" + id + "'";
            return false;
        }
    }
    return true;
}

inline Comparison Compare(const Entries& snapshot, const Entries& actual, const AddedIsBreakingFn& addedIsBreaking) {
    Comparison result;
    for (const auto& entry : snapshot) {
        const Entries::const_iterator found = actual.find(entry.first);
        Difference difference;
        difference.Id = entry.first;
        difference.Snapshot = entry.second;
        if (found == actual.end()) {
            difference.Kind = DifferenceKind::Removed;
            ++result.Removed;
        } else if (found->second != entry.second) {
            difference.Kind = DifferenceKind::Changed;
            difference.Actual = found->second;
            ++result.Changed;
        } else {
            continue;
        }
        result.Differences.push_back(std::move(difference));
    }
    for (const auto& entry : actual) {
        if (snapshot.find(entry.first) != snapshot.end()) {
            continue;
        }
        Difference difference;
        difference.Id = entry.first;
        difference.Actual = entry.second;
        if (addedIsBreaking && addedIsBreaking(entry.first, entry.second, snapshot)) {
            difference.Kind = DifferenceKind::AddedBreaking;
            ++result.AddedBreaking;
        } else {
            difference.Kind = DifferenceKind::Added;
            ++result.Added;
        }
        result.Differences.push_back(std::move(difference));
    }
    return result;
}

/// Value written for an entry of `base` that `profile` does not have.
const char* const kMissingInProfile = "not in this profile";

/// What a second build or state (`profile`) adds to `base` or changes in it, plus one entry for each it lacks. Kept
/// as its own snapshot, so the two files never repeat each other.
inline Entries DifferenceFrom(const Entries& base, const Entries& profile) {
    Entries difference;
    for (const auto& entry : profile) {
        const Entries::const_iterator found = base.find(entry.first);
        if (found == base.end() || found->second != entry.second) {
            difference.insert(entry);
        }
    }
    for (const auto& entry : base) {
        if (profile.count(entry.first) == 0) {
            difference[entry.first] = kMissingInProfile;
        }
    }
    return difference;
}

/// `breaks` for a snapshot that holds only a difference from `base`: the command an added argument belongs to, or an
/// alias a new command takes over, may be in `base` and not in the snapshot, so both are looked in.
inline AddedIsBreakingFn JudgedWithBase(const Entries& base, const AddedIsBreakingFn& breaks) {
    return [base, breaks](const std::string& id, const std::string& value, const Entries& snapshot) {
        Entries whole = snapshot;
        whole.insert(base.begin(), base.end());
        return breaks(id, value, whole);
    };
}

inline void AppendDifference(const Difference& difference, std::ostringstream& out) {
    switch (difference.Kind) {
    case DifferenceKind::Removed:
        out << "  - removed   " << difference.Id << kEntrySeparator << difference.Snapshot << "\n";
        break;
    case DifferenceKind::Changed:
        out << "  ~ changed   " << difference.Id << "\n      was: " << difference.Snapshot
            << "\n      now: " << difference.Actual << "\n";
        break;
    case DifferenceKind::Added:
        out << "  + added     " << difference.Id << kEntrySeparator << difference.Actual << "\n";
        break;
    case DifferenceKind::AddedBreaking:
        out << "  + added (breaks callers)  " << difference.Id << kEntrySeparator << difference.Actual << "\n";
        break;
    }
}

/// The failure text for a comparison that found differences: the verdict, then one line per entry.
inline std::string DescribeDifferences(const Surface& surface, const Comparison& comparison) {
    std::ostringstream out;
    out << "contract surface '" << surface.Name << "' no longer matches tests/contracts/" << surface.FileName << ": "
        << (comparison.Breaking() ? "BREAKING" : "ADDITIVE") << " change (" << comparison.Removed << " removed, "
        << comparison.Changed << " changed, " << comparison.Added + comparison.AddedBreaking << " added";
    if (comparison.AddedBreaking > 0) {
        out << ", " << comparison.AddedBreaking << " of them breaking";
    }
    out << ")\n";
    std::size_t shown = 0;
    for (const Difference& difference : comparison.Differences) {
        if (shown == kMaxReportedDifferences) {
            out << "  ... and " << comparison.Differences.size() - shown << " more\n";
            break;
        }
        AppendDifference(difference, out);
        ++shown;
    }
    out << (comparison.Breaking() ? "A removed or changed entry breaks whoever uses it. "
                                  : "Nothing that exists today changed. ")
        << "If the change is intended, run `" << surface.UpdateCommand
        << "`, read the diff it leaves, and follow tests/contracts/README.md. Otherwise fix the code.";
    return out.str();
}

/// Reads a whole file, refusing one larger than `maxBytes`. Returns false when it cannot be opened or is too large.
inline bool ReadFileBounded(const std::string& path, std::size_t maxBytes, std::string& text) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        return false;
    }
    text.clear();
    char buffer[4096];
    while (in.read(buffer, sizeof(buffer)) || in.gcount() > 0) {
        text.append(buffer, static_cast<std::size_t>(in.gcount()));
        if (text.size() > maxBytes) {
            return false;
        }
    }
    return true;
}

inline Outcome Fail(const std::string& message) {
    Outcome outcome;
    outcome.Message = message;
    return outcome;
}

inline Outcome WriteSnapshot(const Surface& surface, const std::string& path, const std::string& text,
                             std::size_t entryCount) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << text;
    out.close();
    if (!out) {
        return Fail("contract surface '" + surface.Name + "': could not write " + path);
    }
    Outcome outcome;
    outcome.Ok = true;
    outcome.Updated = true;
    outcome.Message = "contract surface '" + surface.Name + "': wrote " + std::to_string(entryCount) + " entries to " +
                      path + ". Review the diff before committing it.";
    return outcome;
}

/// Compares `actual` with the snapshot file in `directory`, or rewrites the file when `policy` asks for it.
inline Outcome CheckSnapshotIn(const std::string& directory, const Surface& surface, const Entries& actual,
                               const UpdatePolicy& policy) {
    const std::string subject = "contract surface '" + surface.Name + "'";
    if (surface.MinEntries == 0) {
        return Fail(subject + ": MinEntries is 0, so an empty surface could pass");
    }
    if (actual.size() < surface.MinEntries) {
        return Fail(subject + ": the generator produced " + std::to_string(actual.size()) + " entries, fewer than " +
                    std::to_string(surface.MinEntries) + ". The surface is empty or its introspection path broke.");
    }
    std::string text;
    std::string error;
    if (!Serialize(surface, actual, text, error)) {
        return Fail(subject + ": " + error);
    }
    const std::string path = directory + "/" + surface.FileName;
    if (policy.UpdateRequested) {
        if (policy.RunningOnCi) {
            return Fail(subject + ": " + kUpdateEnvVar +
                        " is set while CI is set. A snapshot is never rewritten on CI; regenerate it locally.");
        }
        return WriteSnapshot(surface, path, text, actual.size());
    }
    std::string fileText;
    if (!ReadFileBounded(path, kMaxSnapshotBytes, fileText)) {
        return Fail(subject + ": cannot read " + path + " (missing, or over the size cap). Create it with `" +
                    surface.UpdateCommand + "`.");
    }
    Entries snapshot;
    if (!Parse(fileText, snapshot, error)) {
        return Fail(subject + ": " + path + " is malformed: " + error);
    }
    if (snapshot.size() < surface.MinEntries) {
        return Fail(subject + ": " + path + " holds " + std::to_string(snapshot.size()) + " entries, fewer than " +
                    std::to_string(surface.MinEntries) + ".");
    }
    const Comparison comparison = Compare(snapshot, actual, surface.AddedIsBreaking);
    if (!comparison.Same()) {
        return Fail(DescribeDifferences(surface, comparison));
    }
    Outcome outcome;
    outcome.Ok = true;
    outcome.Message = subject + ": " + std::to_string(actual.size()) + " entries match " + path;
    return outcome;
}

/// The checked-in directory. `repoRoot` is the test target's SMATCHET_TESTS_REPO_ROOT.
inline std::string SnapshotDirectory(const std::string& repoRoot) { return repoRoot + "/tests/contracts"; }

/// What a surface's test calls: compare with the checked-in file under the environment's policy.
inline Outcome CheckSnapshot(const std::string& repoRoot, const Surface& surface, const Entries& actual) {
    return CheckSnapshotIn(SnapshotDirectory(repoRoot), surface, actual, PolicyFromEnvironment());
}

} // namespace contract
} // namespace smatchet_tests

#endif // SMATCHET_TESTS_CONTRACT_SNAPSHOT_H
