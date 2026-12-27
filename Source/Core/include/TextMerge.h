#pragma once
#include <string>
#include <vector>

/// Line-based 3-way text merge for offline-edit replay (docs/plans/rich-text-editing-v2-remaining.md PR-E).
/// Takes three versions of a document as plain-text strings (typically Markdown produced by
/// MarkdownConvert):
///   base  — the document at the time the user started editing (stored alongside the offline edit)
///   mine  — the user's edited version
///   theirs — the document as it exists on the server right now
/// Returns a MergeResult where:
///   IsClean=true  → merged text contains the union of changes from `mine` and `theirs`
///   IsClean=false → one or more regions conflict; `Text` contains standard conflict markers:
///                   <<<<<<< mine  …  =======  …  >>>>>>> theirs
/// Algorithm: LCS-based diff3. Splits each text into lines, computes two diffs (base→mine,
/// base→theirs), walks the resulting hunk sequences and applies non-overlapping changes
/// directly; records conflict markers where both sides changed the same base region.
namespace TextMerge {

struct MergeResult {
    bool IsClean = true;
    /// Merged text. On conflict, contains standard <<<<<<< / ======= / >>>>>>> markers.
    std::string Text;
};

MergeResult ThreeWayMerge(const std::string& base, const std::string& mine, const std::string& theirs);

/// True while `text` still holds a marker line of a conflict between `mine` and `theirs`: a line starting with
/// "<<<<<<<" or ">>>>>>>", or a "=======" line. Such lines can also be the user's own (a quoted mail, a Markdown
/// heading), so each kind counts only when `text` has more of them than `mine` and `theirs` have together.
bool HasConflictMarkers(const std::string& text, const std::string& mine, const std::string& theirs);

/// `text` without the marker lines HasConflictMarkers counts; every other line stays as it is.
std::string WithoutConflictMarkers(const std::string& text, const std::string& mine, const std::string& theirs);

/// One run of lines where a version differs from the text it is compared with.
struct SideChange {
    int FirstLine = 0;     ///< line of the version, from 0
    int LineCount = 0;     ///< lines of the version in the run; 0: lines are only missing, just before FirstLine
    int OriginalCount = 0; ///< how many lines they stand in for; 0: they were added
    std::string Original;  ///< those lines, joined by newlines
};

struct SideDiff {
    bool TooLarge = false; ///< more lines differ than are worth comparing in a frame: Changes is empty
    std::vector<SideChange> Changes;
};

/// What `side` changed against `original`, line by line and top to bottom. A CR at the end of a line is ignored.
SideDiff DiffSide(const std::string& original, const std::string& side);

} // namespace TextMerge
