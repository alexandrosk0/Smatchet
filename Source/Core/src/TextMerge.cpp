#include "TextMerge.h"

#include <algorithm>
#include <cstddef>
#include <iterator>
#include <sstream>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace TextMerge {

namespace {

using Lines = std::vector<std::string>;

Lines SplitLines(const std::string& text) {
    Lines out;
    std::istringstream ss(text);
    std::string line;
    while (std::getline(ss, line)) {
        out.push_back(std::move(line));
    }
    return out;
}

std::string JoinLines(const Lines& lines) {
    std::string out;
    for (size_t i = 0; i < lines.size(); ++i) {
        if (i > 0)
            out += '\n';
        out += lines[i];
    }
    return out;
}

// ---------------------------------------------------------------------------
// LCS — O(n*m) DP; sufficient for description-sized texts (< ~1000 lines).
// Returns matched (indexA, indexB) pairs in forward order.
// ---------------------------------------------------------------------------
struct LcsPair {
    int a;
    int b;
};

std::vector<LcsPair> ComputeLcs(const Lines& A, const Lines& B) {
    const int m = static_cast<int>(A.size());
    const int n = static_cast<int>(B.size());
    std::vector<std::vector<int>> dp(m + 1, std::vector<int>(n + 1, 0));
    for (int i = 1; i <= m; ++i) {
        for (int j = 1; j <= n; ++j) {
            dp[i][j] = (A[i - 1] == B[j - 1]) ? dp[i - 1][j - 1] + 1 : (std::max)(dp[i - 1][j], dp[i][j - 1]);
        }
    }
    std::vector<LcsPair> seq;
    int i = m, j = n;
    while (i > 0 && j > 0) {
        if (A[i - 1] == B[j - 1]) {
            seq.push_back({i - 1, j - 1});
            --i;
            --j;
        } else if (dp[i - 1][j] > dp[i][j - 1])
            --i;
        else
            --j;
    }
    std::reverse(seq.begin(), seq.end());
    return seq;
}

// ---------------------------------------------------------------------------
// Hunk: a changed region expressed as [baseStart, baseEnd) deleted from base
// and `changed` lines inserted from the other version.
// ---------------------------------------------------------------------------
struct Hunk {
    int baseStart = 0;
    int baseEnd = 0;
    Lines changed;
};

std::vector<Hunk> DiffHunks(const Lines& base, const Lines& other) {
    const auto lcs = ComputeLcs(base, other);
    std::vector<Hunk> hunks;
    int bi = 0, oi = 0;
    for (const auto& p : lcs) {
        if (p.a > bi || p.b > oi) {
            Hunk h;
            h.baseStart = bi;
            h.baseEnd = p.a;
            for (int k = oi; k < p.b; ++k)
                h.changed.push_back(other[k]);
            hunks.push_back(std::move(h));
        }
        bi = p.a + 1;
        oi = p.b + 1;
    }
    const int bEnd = static_cast<int>(base.size());
    const int oEnd = static_cast<int>(other.size());
    if (bi < bEnd || oi < oEnd) {
        Hunk h;
        h.baseStart = bi;
        h.baseEnd = bEnd;
        for (int k = oi; k < oEnd; ++k)
            h.changed.push_back(other[k]);
        if (!(h.baseStart == h.baseEnd && h.changed.empty()))
            hunks.push_back(std::move(h));
    }
    return hunks;
}

// ComputeLcs's backing `dp` matrix is O(n*m) ints — two ~30k-line texts (a pasted
// log, or a hostile/compromised tracker response reached via OfflineQueueService's
// 3-way merge on server-controlled `theirs`) allocate ~3.6 GB and run O(n*m) time.
// CPP_CODE_AUDIT.md #5. 4M cells caps the matrix at ~16 MB / a few ms.
constexpr size_t kMaxLcsCells = 4000000;

bool ExceedsLcsCellBudget(size_t a, size_t b) {
    if (a == 0 || b == 0) {
        return false;
    }
    return a > kMaxLcsCells / b; // overflow-safe form of `a * b > kMaxLcsCells`
}

// Whole-document conflict markers — the bail-out result when ExceedsLcsCellBudget trips
// (no line-level diff was computed, so there are no hunks to build partial output from).
std::string WholeDocumentConflictText(const std::string& mine, const std::string& theirs) {
    std::string conflictText = "<<<<<<< mine\n" + mine;
    if (!mine.empty() && mine.back() != '\n') {
        conflictText += '\n';
    }
    conflictText += "=======\n" + theirs;
    if (!theirs.empty() && theirs.back() != '\n') {
        conflictText += '\n';
    }
    conflictText += ">>>>>>> theirs";
    return conflictText;
}

// True when either base/mine or base/theirs would exceed ExceedsLcsCellBudget — the caller
// should return a whole-document conflict instead of running DiffHunks at all. Folds both
// budget checks + the OR into one call so ThreeWayMerge only spends a single branch on this.
bool ShouldBailOnLcsBudget(const Lines& bLines, const Lines& mLines, const Lines& tLines) {
    return ExceedsLcsCellBudget(bLines.size(), mLines.size()) || ExceedsLcsCellBudget(bLines.size(), tLines.size());
}

} // namespace

// ---------------------------------------------------------------------------
// Public API
// ---------------------------------------------------------------------------
MergeResult ThreeWayMerge(const std::string& base, const std::string& mine, const std::string& theirs) {
    // Trivial fast-paths.
    if (mine == theirs)
        return {true, mine};
    if (mine == base)
        return {true, theirs};
    if (theirs == base)
        return {true, mine};

    const Lines bLines = SplitLines(base);
    const Lines mLines = SplitLines(mine);
    const Lines tLines = SplitLines(theirs);

    // Bail out as a conflict rather than running an O(n*m) LCS whose backing matrix
    // would blow up memory/time on large inputs — see ExceedsLcsCellBudget. Cheap to
    // check before either DiffHunks call actually allocates.
    if (ShouldBailOnLcsBudget(bLines, mLines, tLines)) {
        return {false, WholeDocumentConflictText(mine, theirs)};
    }

    const auto mHunks = DiffHunks(bLines, mLines);
    const auto tHunks = DiffHunks(bLines, tLines);

    Lines out;
    bool isClean = true;
    int cursor = 0;
    size_t mi = 0, ti = 0;
    const int bSize = static_cast<int>(bLines.size());

    const auto flushBase = [&](int upTo) {
        const int end = (std::min)(upTo, bSize);
        for (int k = cursor; k < end; ++k)
            out.push_back(bLines[k]);
        if (upTo > cursor)
            cursor = (std::min)(upTo, bSize);
    };

    while (mi < mHunks.size() || ti < tHunks.size()) {
        // Discard hunks whose base range was already consumed by a previous hunk.
        // These represent overlapping changes from different start positions — flag as conflict
        // but don't try to apply them (the previously-applied hunk already replaced that region).
        // Discarding a hunk drops one side's edit, so the merge is NOT clean: mark it unclean
        // so callers record a conflict for resolution instead of silently losing the change.
        while (mi < mHunks.size() && mHunks[mi].baseEnd <= cursor) {
            isClean = false;
            ++mi;
        }
        while (ti < tHunks.size() && tHunks[ti].baseEnd <= cursor) {
            isClean = false;
            ++ti;
        }
        // If a hunk starts BEFORE cursor but ends after, the region partially overlaps — conflict.
        if (mi < mHunks.size() && mHunks[mi].baseStart < cursor) {
            isClean = false;
            ++mi;
            continue;
        }
        if (ti < tHunks.size() && tHunks[ti].baseStart < cursor) {
            isClean = false;
            ++ti;
            continue;
        }

        const bool mHas = mi < mHunks.size();
        const bool tHas = ti < tHunks.size();
        if (!mHas && !tHas)
            break;
        int nextBase = bSize;
        if (mHas)
            nextBase = (std::min)(nextBase, mHunks[mi].baseStart);
        if (tHas)
            nextBase = (std::min)(nextBase, tHunks[ti].baseStart);

        flushBase(nextBase);

        const Hunk* mh = (mHas && mHunks[mi].baseStart == nextBase) ? &mHunks[mi] : nullptr;
        const Hunk* th = (tHas && tHunks[ti].baseStart == nextBase) ? &tHunks[ti] : nullptr;

        if (mh && th) {
            if (mh->baseEnd == th->baseEnd && mh->changed == th->changed) {
                // Identical change on both sides — apply once.
                std::copy(mh->changed.begin(), mh->changed.end(), std::back_inserter(out));
                cursor = mh->baseEnd;
            } else {
                // True conflict — emit markers.
                isClean = false;
                out.push_back("<<<<<<< mine");
                std::copy(mh->changed.begin(), mh->changed.end(), std::back_inserter(out));
                out.push_back("=======");
                std::copy(th->changed.begin(), th->changed.end(), std::back_inserter(out));
                out.push_back(">>>>>>> theirs");
                cursor = (std::max)(mh->baseEnd, th->baseEnd);
            }
            ++mi;
            ++ti;
        } else if (mh) {
            std::copy(mh->changed.begin(), mh->changed.end(), std::back_inserter(out));
            cursor = mh->baseEnd;
            ++mi;
        } else if (th) {
            std::copy(th->changed.begin(), th->changed.end(), std::back_inserter(out));
            cursor = th->baseEnd;
            ++ti;
        }
    }
    flushBase(bSize);

    return {isClean, JoinLines(out)};
}

namespace {

// Which of the user's own look-alike lines stand above the conflict's marker: it is
// "opening, mine, separator, theirs, closing".
enum class OwnLinesAbove { None, Mine, Both };

struct MarkerKind {
    const char* Text;
    bool WholeLine;
    OwnLinesAbove Above;
};
const MarkerKind kMarkerKinds[] = {
    {"<<<<<<<", false, OwnLinesAbove::None},
    {"=======", true, OwnLinesAbove::Mine}, // a longer rule is not the separator
    {">>>>>>>", false, OwnLinesAbove::Both},
};

// Where each line of `s` that is a marker of this kind starts.
std::vector<std::size_t> MarkerLines(const std::string& s, const MarkerKind& kind) {
    std::vector<std::size_t> starts;
    const std::string marker = kind.Text;
    for (std::size_t at = s.find(marker); at != std::string::npos; at = s.find(marker, at + 1)) {
        const std::size_t end = at + marker.size();
        const bool startsLine = at == 0 || s[at - 1] == '\n';
        const bool endsLine = end == s.size() || s[end] == '\n' || s[end] == '\r';
        if (startsLine && (endsLine || !kind.WholeLine)) {
            starts.push_back(at);
        }
    }
    return starts;
}

} // namespace

bool HasConflictMarkers(const std::string& text, const std::string& mine, const std::string& theirs) {
    for (const MarkerKind& kind : kMarkerKinds) {
        const std::size_t found = MarkerLines(text, kind).size();
        if (found > 0 && found > MarkerLines(mine, kind).size() + MarkerLines(theirs, kind).size()) {
            return true;
        }
    }
    return false;
}

std::string WithoutConflictMarkers(const std::string& text, const std::string& mine, const std::string& theirs) {
    std::vector<std::size_t> drop;
    for (const MarkerKind& kind : kMarkerKinds) {
        const std::vector<std::size_t> found = MarkerLines(text, kind);
        const std::size_t inMine = MarkerLines(mine, kind).size();
        const std::size_t own = inMine + MarkerLines(theirs, kind).size();
        if (found.size() <= own) {
            continue;
        }
        const std::size_t extra = found.size() - own;
        const std::size_t first =
            kind.Above == OwnLinesAbove::None ? 0 : (kind.Above == OwnLinesAbove::Mine ? inMine : own);
        drop.insert(drop.end(), found.begin() + static_cast<std::ptrdiff_t>(first),
                    found.begin() + static_cast<std::ptrdiff_t>(first + extra));
    }
    std::sort(drop.begin(), drop.end());

    std::string out;
    out.reserve(text.size());
    std::size_t from = 0;
    for (const std::size_t at : drop) {
        out.append(text, from, at - from);
        const std::size_t eol = text.find('\n', at);
        if (eol == std::string::npos) { // the last line: its line break is the one before it
            from = text.size();
            if (!out.empty() && out.back() == '\n') {
                out.pop_back();
            }
            if (!out.empty() && out.back() == '\r') {
                out.pop_back();
            }
        } else {
            from = eol + 1;
        }
    }
    out.append(text, from, std::string::npos);
    return out;
}

namespace {

// The differing middle of two texts, compared on the UI thread when the conflict resolver opens: a quarter of
// the merge's own budget, about a thousand differing lines on each side.
constexpr std::size_t kMaxDisplayCells = 1000000;

Lines SplitLinesWithoutCr(const std::string& text) {
    Lines lines = SplitLines(text);
    for (std::string& line : lines) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
    }
    return lines;
}

// Each line replaced by a short number, the same one for equal lines: the comparison then costs the same for lines
// of any length.
Lines NumberLines(const Lines& lines, std::unordered_map<std::string, std::size_t>& numbers) {
    Lines out;
    out.reserve(lines.size());
    for (const std::string& line : lines) {
        out.push_back(std::to_string(numbers.emplace(line, numbers.size()).first->second));
    }
    return out;
}

} // namespace

SideDiff DiffSide(const std::string& original, const std::string& side) {
    const Lines from = SplitLinesWithoutCr(original);
    const Lines to = SplitLinesWithoutCr(side);
    // Equal lines at both ends cost nothing, so an edit in a long description still gets its marks.
    const std::size_t shorter = (std::min)(from.size(), to.size());
    std::size_t head = 0;
    while (head < shorter && from[head] == to[head]) {
        ++head;
    }
    std::size_t tail = 0;
    while (tail < shorter - head && from[from.size() - 1 - tail] == to[to.size() - 1 - tail]) {
        ++tail;
    }
    const auto middle = [&](const Lines& lines) {
        return Lines(lines.begin() + static_cast<std::ptrdiff_t>(head),
                     lines.end() - static_cast<std::ptrdiff_t>(tail));
    };
    const Lines fromMiddle = middle(from);
    const Lines toMiddle = middle(to);

    SideDiff out;
    if (toMiddle.size() >= kMaxDisplayCells / (fromMiddle.size() + 1)) {
        out.TooLarge = true;
        return out;
    }
    std::unordered_map<std::string, std::size_t> numbers;
    const Lines fromNumbers = NumberLines(fromMiddle, numbers);
    const Lines toNumbers = NumberLines(toMiddle, numbers);
    int shift = static_cast<int>(head); // line of `side` minus line of `fromMiddle`, before the hunk at hand
    for (const Hunk& hunk : DiffHunks(fromNumbers, toNumbers)) {
        SideChange change;
        change.FirstLine = hunk.baseStart + shift;
        change.LineCount = static_cast<int>(hunk.changed.size());
        change.OriginalCount = hunk.baseEnd - hunk.baseStart;
        change.Original = JoinLines(Lines(fromMiddle.begin() + hunk.baseStart, fromMiddle.begin() + hunk.baseEnd));
        shift += change.LineCount - change.OriginalCount;
        out.Changes.push_back(std::move(change));
    }
    return out;
}

} // namespace TextMerge
