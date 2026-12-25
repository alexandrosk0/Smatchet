// Plan-doc viewer — see SmatchetPlanDocViewerUi.h for the surface contract.
// Slice 4/5 follow-up: this viewer now uses the rich MarkdownPreviewRender
// path (md4c → ImGui draw calls with heading scaling, BoldItalic font,
// fenced-code BeginChild with CppSyntaxHighlight, clickable links) wrapped in
// a SelectableText region for drag-select + Ctrl+A + Ctrl+C + right-click
// Copy. The original TextEditor + Markdown LD implementation (slice 2) was
// retired here so the viewer's visual style matches the AI chat + ticket
// description preview surfaces.

#include "SmatchetPlanDocViewerUi.h"

#include "AsyncLoadGatePure.h"
#include "Logger.h"
#include "SmatchetLocalization.h"
#include "MarkdownPreviewRender.h"
#include "SmatchetDockNodeIds.h"
#include "SmatchetToast.h"
#include "SmatchetUiSession.h"
#include "SmatchetWindowExpand.h"

#include "imgui.h"

#include <ghc/filesystem.hpp>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <fstream>
#include <future>
#include <string>
#include <utility>
#include <vector>

namespace fs = ghc::filesystem;

namespace smatchet {

namespace {

constexpr std::size_t kMaxDocBytes = 1024 * 1024; // 1 MiB — plan docs are ~ tens of KiB

// Walk up from `start` looking for a directory that contains `docs/plans/active`.
// Returns the directory containing that path on hit; empty path on miss.
fs::path FindRepoRoot(const fs::path& start, std::size_t maxDepth = 8) {
    std::error_code ec;
    fs::path dir = start;
    if (dir.is_relative()) {
        dir = fs::absolute(dir, ec);
        if (ec) {
            return fs::path();
        }
    }
    for (std::size_t depth = 0; depth <= maxDepth; ++depth) {
        fs::path candidate = dir / "docs" / "design";
        std::error_code statEc;
        if (fs::exists(candidate, statEc) && !statEc && fs::is_directory(candidate, statEc)) {
            return dir;
        }
        if (!dir.has_parent_path()) {
            break;
        }
        fs::path parent = dir.parent_path();
        if (parent == dir) {
            break;
        }
        dir = parent;
    }
    return fs::path();
}

// Enumerate `*.md` files directly under `dir` (no recursion). Returns
// generic-form paths sorted alphabetically.
std::vector<std::string> ListMarkdownFiles(const fs::path& dir) {
    std::vector<std::string> out;
    std::error_code ec;
    if (!fs::exists(dir, ec) || ec) {
        return out;
    }
    fs::directory_iterator it(dir, ec);
    if (ec) {
        return out;
    }
    const fs::directory_iterator end;
    for (; it != end; it.increment(ec)) {
        if (ec) {
            break;
        }
        const auto& entry = *it;
        std::error_code fileEc;
        if (!entry.is_regular_file(fileEc) || fileEc) {
            continue;
        }
        const fs::path& p = entry.path();
        const std::string ext = p.extension().generic_string();
        if (ext == ".md" || ext == ".MD") {
            out.push_back(p.generic_string());
        }
    }
    std::sort(out.begin(), out.end());
    return out;
}

// Read up to `cap` bytes from `path`. Returns the loaded content; sets `oversize`
// to true if the file was larger than `cap` (extra bytes truncated).
//
// Pillar 2: runs on the std::async worker owned by ViewerState::loadFuture, never on
// the UI thread. The 1 MiB cap bounds the bytes, but nothing bounds the LATENCY of a
// single open/read on a network share or an antivirus-filtered path — which is why the
// call had to leave the render thread even though the sizes are small.
// `readable` is false when the file could not be opened or read, which an empty result alone does not say.
std::string ReadCapped(const std::string& path, std::size_t cap, bool& oversize, bool& readable) {
    oversize = false;
    readable = false;
    /* PILLAR2_WORKER_ONLY */ // est-latency: ~5ms — <=1 MiB read on the std::async worker owned by
                              // ViewerState::loadFuture; no frame budget applies.
    std::ifstream in(path, std::ios::binary);
    if (!in.is_open()) {
        return std::string();
    }
    std::string out;
    out.resize(cap + 1);
    in.read(&out[0], static_cast<std::streamsize>(out.size()));
    const std::streamsize got = in.gcount();
    readable = !in.bad();
    if (got <= 0) {
        out.clear();
        return out;
    }
    out.resize(static_cast<std::size_t>(got));
    if (out.size() > cap) {
        out.resize(cap);
        oversize = true;
    }
    return out;
}

struct IndexResult {
    fs::path repoRoot;
    std::vector<std::string> files;
};

// Worker payload for one document load. `path` is echoed back so the poll can
// discard a result whose selection moved on while the read was in flight.
struct LoadResult {
    std::string path;
    std::string body;
    bool oversize = false;
    bool readable = false;
};

struct ViewerState {
    bool indexed = false; // file list scanned at least once
    bool indexInFlight = false;
    fs::path repoRoot;
    std::vector<std::string> files; // absolute generic paths, sorted
    // Externally supplied docs (drag-and-drop / "Open..." dialog): absolute
    // generic paths, appended in arrival order, deduped. Session-lifetime —
    // a rescan replaces `files` but never touches these.
    std::vector<std::string> droppedFiles;
    // Selection to restore once a rescan lands — the scanned-file count shift
    // would otherwise re-point a dropped-file selection at an arbitrary doc.
    std::string pendingReselectPath;
    int selectedIdx = -1;   // index into the combined files + droppedFiles view
    std::string loadedPath; // path matching the cached body
    std::string body;       // cached markdown source for the active doc
    std::future<IndexResult> indexFuture;
    // Why the scan produced no list. `body` cannot carry this: the body render is gated on
    // `loadedPath == SelectedPath`, and a failed scan leaves no files, so the selection is
    // empty and that gate never opens. Empty means "no failure", not "no message".
    std::string indexError;
    bool loadInFlight = false; // a document read is running on the worker
    std::future<LoadResult> loadFuture;
    // The path the in-flight read is FOR. `LoadResult::path` echoes it back on success, but a
    // worker throw loses the payload, so the failure path has no other way to name the document
    // it actually failed on — and naming the live selection instead both mislabels the error and
    // wedges that document (#2076 residual).
    std::string loadingPath;
};

ViewerState& State() {
    static ViewerState s;
    return s;
}

// The picker addresses one combined list: scanned files first, then the
// session-dropped files. Indices into it are what `selectedIdx` holds.
int CombinedCount(const ViewerState& s) { return static_cast<int>(s.files.size() + s.droppedFiles.size()); }

// Path at a combined index, or empty when out of range.
std::string PathAtIndex(const ViewerState& s, int idx) {
    if (idx < 0 || idx >= CombinedCount(s)) {
        return std::string();
    }
    const std::size_t u = static_cast<std::size_t>(idx);
    if (u < s.files.size()) {
        return s.files[u];
    }
    return s.droppedFiles[u - s.files.size()];
}

// Combined index of `path`, or -1 when absent.
int FindCombinedIndex(const ViewerState& s, const std::string& path) {
    for (std::size_t i = 0; i < s.files.size(); ++i) {
        if (s.files[i] == path) {
            return static_cast<int>(i);
        }
    }
    for (std::size_t i = 0; i < s.droppedFiles.size(); ++i) {
        if (s.droppedFiles[i] == path) {
            return static_cast<int>(s.files.size() + i);
        }
    }
    return -1;
}

// Path currently selected in the combo, or empty when the selection is out of range.
std::string SelectedPath(const ViewerState& s) { return PathAtIndex(s, s.selectedIdx); }

IndexResult BuildIndex() {
    IndexResult out;
    std::error_code ec;
    fs::path cwd = fs::current_path(ec);
    if (ec) {
        return out;
    }
    out.repoRoot = FindRepoRoot(cwd);
    if (out.repoRoot.empty()) {
        return out;
    }
    const fs::path designDir = out.repoRoot / "docs" / "design";
    const fs::path adrDir = out.repoRoot / "docs" / "adr";
    std::vector<std::string> designFiles = ListMarkdownFiles(designDir);
    std::vector<std::string> adrFiles = ListMarkdownFiles(adrDir);
    out.files.reserve(designFiles.size() + adrFiles.size());
    for (std::size_t i = 0; i < designFiles.size(); ++i) {
        out.files.push_back(designFiles[i]);
    }
    for (std::size_t i = 0; i < adrFiles.size(); ++i) {
        out.files.push_back(adrFiles[i]);
    }
    return out;
}

void StartRescanIndex(ViewerState& s) {
    if (s.indexInFlight) {
        return;
    }
    // Remember the live selection by PATH: the rescan replaces `files`, and any
    // scanned-count change re-points a combined index at a different doc (worst
    // for dropped files, which sit after the scanned block). PollIndexResult
    // restores it against the fresh list.
    s.pendingReselectPath = SelectedPath(s);
    s.indexed = false;
    s.files.clear();
    s.selectedIdx = -1;
    s.loadedPath.clear();
    s.body.clear();
    s.indexError.clear();
    // An in-flight document read is left to land on its own — PollLoadResult discards it
    // because its path no longer matches the (now empty) selection. Re-assigning
    // `loadFuture` here instead would block the frame releasing the old shared state.
    //
    // Latch published only after the launch returns — the same ordering #2056 fixed for the
    // document read. It matters MORE here: a latch stranded over an invalid future makes
    // PollIndexResult early-out forever AND makes both `Rescan` buttons dead, because they
    // route through this function's `indexInFlight` guard above. That is a viewer with no
    // manual recovery at all for the rest of the session.
    std::string launchErr;
    const bool launched = async_load::LaunchIntoSlot(
        s.indexFuture, s.indexInFlight, []() { return std::async(std::launch::async, []() { return BuildIndex(); }); },
        launchErr);
    if (!launched) {
        LOG_ERROR("plan-doc viewer: could not start the document scan: %s", launchErr.c_str());
        s.indexError = "Couldn't scan for documents (the system refused a worker thread). Press Rescan to retry.";
        // Nothing latched, so `Rescan` still works. Mark the scan attempted so the per-frame
        // auto-kick in DrawPlanDocViewer does not re-throw every frame — the button is the
        // retry, exactly as `loadedPath` parks the per-frame kick on the read path.
        s.indexed = true;
    }
}

void PollIndexResult(ViewerState& s) {
    if (!s.indexInFlight || !s.indexFuture.valid()) {
        return;
    }
    if (s.indexFuture.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) {
        return;
    }
    // Latch cleared BEFORE get() — a BuildIndex throw (it walks the filesystem) is otherwise
    // rethrown with the future spent and the latch still up, wedging the pane and its Rescan
    // buttons for the session. Same ordering #2057 fixed for the document read.
    IndexResult result;
    std::string scanErr;
    if (!async_load::TakeFromSlot(s.indexFuture, s.indexInFlight, result, scanErr)) {
        LOG_ERROR("plan-doc viewer: document scan failed: %s", scanErr.c_str());
        s.indexError = "Couldn't scan for documents. Press Rescan to retry.";
        s.indexed = true; // park the per-frame auto-kick; Rescan is the retry
        return;
    }
    // Selection is re-resolved by PATH across the list swap. Two sources: the
    // rescan latch (StartRescanIndex cleared selectedIdx, so SelectedPath is
    // empty here) and the live selection on the FIRST scan (a doc dropped
    // before the initial index landed sits at combined index 0 while `files`
    // is empty; the scanned block landing in front of it would silently
    // re-point that index at the first scanned doc).
    std::string keepPath = SelectedPath(s);
    if (keepPath.empty()) {
        keepPath = s.pendingReselectPath;
    }
    s.pendingReselectPath.clear();
    s.repoRoot = std::move(result.repoRoot);
    s.files = std::move(result.files);
    s.indexed = true;
    // A doc dropped while the scan was in flight can reappear in the fresh scan
    // (the drop deduped against a cleared `files`) — purge such duplicates so
    // the picker lists each path once. keepPath re-resolves below either way.
    s.droppedFiles.erase(std::remove_if(s.droppedFiles.begin(), s.droppedFiles.end(),
                                        [&s](const std::string& p) {
                                            return std::find(s.files.begin(), s.files.end(), p) != s.files.end();
                                        }),
                         s.droppedFiles.end());
    if (!keepPath.empty()) {
        s.selectedIdx = FindCombinedIndex(s, keepPath); // -1 when gone: fall through
    }
    if (s.selectedIdx < 0 && CombinedCount(s) > 0) {
        s.selectedIdx = 0; // the per-frame StartLoadSelected kick picks this up
    }
}

// Pillar 2: kick the document read onto a worker. Called unconditionally once per frame —
// it no-ops unless the selection has moved off the cached body and nothing is in flight.
// A selection change made WHILE a read is running is not dropped: PollLoadResult re-kicks
// after discarding the stale result.
void StartLoadSelected(ViewerState& s) {
    const std::string path = SelectedPath(s);
    if (!async_load::ShouldKickLoad(s.loadInFlight, path, s.loadedPath)) {
        return;
    }
    // Latch and future are published only after the launch succeeded — see LaunchIntoSlot.
    std::string launchErr;
    const bool launched = async_load::LaunchIntoSlot(
        s.loadFuture, s.loadInFlight,
        [path]() {
            return std::async(std::launch::async, [path]() {
                LoadResult result;
                result.path = path;
                result.body = ReadCapped(path, kMaxDocBytes, result.oversize, result.readable);
                return result;
            });
        },
        launchErr);
    if (launched) {
        s.loadingPath = path; // the document this read is for — the throw path has no other record
    } else {
        // Nothing was latched, so the viewer is still usable — but park `loadedPath` on this
        // selection so the per-frame kick does not retry (and re-throw) every single frame.
        // Picking another document, or re-picking this one after a rescan, kicks a fresh read.
        LOG_ERROR("plan-doc viewer: could not start reading %s: %s", path.c_str(), launchErr.c_str());
        s.body = "[Couldn't start reading this file (the system refused a worker thread): " + path + "]";
        s.loadedPath = path;
    }
}

// A file added from outside that turned out not to be readable: takes it off the picker, says so in a toast, and
// moves the selection off it. False when `path` is not such a file (a scanned doc keeps its row and its error text).
bool ForgetDroppedFile(ViewerState& s, const std::string& path) {
    const std::vector<std::string>::iterator it = std::find(s.droppedFiles.begin(), s.droppedFiles.end(), path);
    if (it == s.droppedFiles.end()) {
        return false;
    }
    const std::string selected = SelectedPath(s);
    const std::size_t at = static_cast<std::size_t>(it - s.droppedFiles.begin());
    s.droppedFiles.erase(it);
    if (selected != path) {
        s.selectedIdx = FindCombinedIndex(s, selected); // the rows after the removed one moved up
    } else if (at < s.droppedFiles.size()) {
        s.selectedIdx = static_cast<int>(s.files.size() + at); // the next file of the same drop
    } else {
        // Back to the document still in `body`, when there is one.
        s.selectedIdx = FindCombinedIndex(s, s.loadedPath);
        if (s.selectedIdx < 0 && CombinedCount(s) > 0) {
            s.selectedIdx = 0;
        }
    }
    LOG_WARN("plan-doc viewer: could not read %s; removed from the picker", path.c_str());
    // Copied before the next lookup, which may reuse the buffer.
    const std::string title = SmatchetLocalization::T("plandoc.drop.unreadable.title", "File not opened");
    const std::string body = SmatchetLocalization::Format(
        "plandoc.drop.unreadable.body", "Couldn't read %s. It may have moved, or another program has it locked.",
        fs::path(path).filename().generic_string().c_str());
    SmatchetToastManager::Instance().Push(title, body, ToastType::Warning, 6000);
    return true;
}

void PollLoadResult(ViewerState& s) {
    if (!s.loadInFlight || !s.loadFuture.valid()) {
        return;
    }
    if (s.loadFuture.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) {
        return;
    }
    // TakeFromSlot clears the latch BEFORE get(), so a worker throw cannot wedge the viewer.
    LoadResult result;
    std::string readErr;
    if (!async_load::TakeFromSlot(s.loadFuture, s.loadInFlight, result, readErr)) {
        // Not an empty catch: the read is abandoned and reported — but reported against the
        // document it actually failed on, which is `loadingPath`, NOT the live selection. The
        // throw loses `result.path`, and an earlier revision reached for `SelectedPath(s)` here.
        // When the user moved the selection during the failed read that named the wrong file AND
        // parked `loadedPath` on the NEW selection, which is the same wedge this seam exists to
        // prevent: `ShouldKickLoad` then sees target == loaded and never reads the new document,
        // while the body guard happily renders the other file's error under its name.
        const std::string attempted = s.loadingPath;
        s.loadingPath.clear();
        LOG_ERROR("plan-doc viewer: read failed for %s: %s", attempted.c_str(), readErr.c_str());
        if (ForgetDroppedFile(s, attempted)) {
            return;
        }
        if (async_load::ResultIsCurrent(attempted, SelectedPath(s))) {
            // Still the live selection: surface it, and park so the per-frame kick does not
            // re-run the failing read every frame.
            s.body = "[Couldn't read this file: " + attempted + "]";
            s.loadedPath = attempted;
        }
        // Otherwise the selection moved on: the failure describes a document the user is no
        // longer looking at, so there is nothing to show and nothing to park — the per-frame
        // kick reads whatever is selected now.
        return;
    }
    s.loadingPath.clear(); // the read landed; the slot no longer describes an in-flight document
    if (!async_load::ResultIsCurrent(result.path, SelectedPath(s))) {
        // Selection moved (or the index was rescanned) mid-read — drop this body and let
        // the caller's re-kick load whatever is selected now.
        StartLoadSelected(s);
        return;
    }
    if (!result.readable && ForgetDroppedFile(s, result.path)) {
        return; // a dropped file: a toast says so, and the picker no longer lists it
    }
    std::string body = std::move(result.body);
    if (body.empty()) {
        // P2-L12: an unreadable (or genuinely empty) file used to render a silently
        // blank body — indistinguishable from a working viewer on an empty doc.
        body = "[Couldn't read this file (it may have moved, or be empty): " + result.path + "]";
        LOG_WARN("plan-doc viewer: empty/unreadable file %s", result.path.c_str());
    }
    if (result.oversize) {
        body.append("\n\n---\n[truncated at 1 MiB — open the file directly to view the full content]\n");
        LOG_WARN("plan-doc viewer: truncated oversized file %s", result.path.c_str());
    }
    s.body = std::move(body);
    s.loadedPath = result.path;
}

// Derive a display label from an absolute path:
//   "C:/dev/Smatchet/docs/plans/active/foo.md" -> "design/foo.md"
//   "C:/dev/Smatchet/docs/adr/0001-bar.md" -> "adr/0001-bar.md"
std::string DisplayLabel(const fs::path& repoRoot, const std::string& absPath) {
    const std::string root = repoRoot.generic_string();
    if (!root.empty() && absPath.size() > root.size() && absPath.compare(0, root.size(), root) == 0) {
        std::size_t off = root.size();
        if (absPath[off] == '/') {
            ++off;
        }
        const std::string rel = absPath.substr(off);
        const std::string docsPrefix = "docs/";
        if (rel.compare(0, docsPrefix.size(), docsPrefix) == 0) {
            return rel.substr(docsPrefix.size());
        }
        return rel;
    }
    return absPath;
}

// Combo label for a combined-index entry: scanned docs keep their repo-relative
// label; dropped/opened files live anywhere on disk, so show the filename.
std::string EntryLabel(const ViewerState& s, int idx) {
    const std::string path = PathAtIndex(s, idx);
    if (idx >= 0 && static_cast<std::size_t>(idx) < s.files.size()) {
        return DisplayLabel(s.repoRoot, path);
    }
    return fs::path(path).filename().generic_string();
}

} // namespace

void DrawPlanDocViewer(UiDrawSession& d) {
    if (!d.showPlanDocViewer) {
        return;
    }

    ViewerState& s = State();
    if (!s.indexed && !s.indexInFlight) {
        StartRescanIndex(s);
    }
    PollIndexResult(s);
    PollLoadResult(s);
    StartLoadSelected(s);

    // No-op when the bottom panel is gone — see EnsureDockSlotAlive.
    SmatchetDockNodeIds::DockNextWindowOnFirstUse(SmatchetDockNodeIds::kBottomPanel);
    ImGui::SetNextWindowSize(ImVec2(720.0f, 540.0f), ImGuiCond_FirstUseEver);
    const bool wantFocus = d.requestPlanDocViewerFocus;
    if (wantFocus) {
        // Raises the window when it floats; a docked tab behind a sibling also needs its tab selected,
        // which ServiceDockedFocusRequest does (#2274). Post-Begin SetWindowFocus is belt-and-braces.
        ImGui::SetNextWindowFocus();
    }
    d.requestPlanDocViewerFocus = SmatchetWindowExpand::ServiceDockedFocusRequest(d, "Plan Docs", wantFocus);
    bool open = d.showPlanDocViewer;
    SmatchetWindowExpand::BeginWindow(d, "Plan Docs");
    // The same title transform ServiceDockedFocusRequest looks the window up by, so the tab is still found once
    // "Plan Docs" gets a translation.
    if (!ImGui::Begin(SmatchetLocalization::WindowTitleFromSource("Plan Docs"), &open)) {
        d.showPlanDocViewer = open;
        ImGui::End();
        return;
    }
    SmatchetWindowExpand::DrawToggle(d);
    if (wantFocus) {
        ImGui::SetWindowFocus();
        LOG_DEBUG("Plan docs window: focused via menu request");
    }

    if (s.indexInFlight) {
        ImGui::TextDisabled("Scanning plan docs...");
    } else {
        if (!s.indexError.empty()) {
            // Ahead of the empty-list message on purpose: a failed scan also leaves `files` empty,
            // and "No plan docs found under docs/design or docs/adr" would then state as fact
            // something the viewer never managed to check.
            ImGui::TextDisabled("%s", s.indexError.c_str());
        } else if (CombinedCount(s) == 0) {
            ImGui::TextDisabled(
                "No plan docs found under docs/design or docs/adr."); // P2-L12: the dirs actually scanned
        }
        // The picker renders whenever ANY doc exists — scanned or dropped — so a
        // failed scan never strands externally opened docs unreachable.
        if (CombinedCount(s) > 0) {
            const int combinedCount = CombinedCount(s);
            const int curIdx = (s.selectedIdx >= 0 && s.selectedIdx < combinedCount) ? s.selectedIdx : 0;
            const std::string curLabel = EntryLabel(s, curIdx);
            ImGui::SetNextItemWidth(d.openFileDialogAvailable ? -180.0f : -110.0f);
            if (ImGui::BeginCombo("##plan_doc_picker", curLabel.c_str())) {
                for (int i = 0; i < combinedCount; ++i) {
                    const std::string label = EntryLabel(s, i);
                    const bool isSel = (i == curIdx);
                    // Dropped files can share a filename label — PushID keeps ids unique.
                    ImGui::PushID(i);
                    if (ImGui::Selectable(label.c_str(), isSel)) {
                        // The read is kicked from the per-frame StartLoadSelected at the top of
                        // Draw — never inline here (Pillar 2: no file I/O on the render thread).
                        s.selectedIdx = i;
                    }
                    if (isSel) {
                        ImGui::SetItemDefaultFocus();
                    }
                    ImGui::PopID();
                }
                ImGui::EndCombo();
            }
            ImGui::SameLine();
        }
        // "Open..." only where a host open-file handler exists (Win32 today —
        // see SmatchetUI.cpp); a button that could never produce a dialog would
        // just look broken. Drag-and-drop works everywhere regardless.
        if (d.openFileDialogAvailable) {
            if (ImGui::Button("Open...")) {
                d.requestPlanDocOpenFileDialog = true; // dialog runs at the host draw site — see SmatchetUI.cpp
            }
            ImGui::SameLine();
        }
        if (ImGui::Button("Rescan")) {
            StartRescanIndex(s);
        }
        if (s.loadInFlight) {
            // Visible cue for the off-thread read (Pillar 2 cue contract — see Source/Core/src/Ui/AGENTS.md).
            ImGui::SameLine();
            ImGui::TextDisabled("Loading...");
        }
    }
    ImGui::Separator();

    // Rich render + selection overlay. Scrolling lives on the inner BeginChild
    // so the body can be longer than the window; HorizontalScrollbar handles
    // wide fenced-code blocks. selectableId opens a fresh SelectableText
    // Context per frame inside the render — the doc is one logical surface so
    // one Context per render is right.
    ImGui::BeginChild("##plan_doc_body", ImVec2(0.0f, 0.0f), false, ImGuiWindowFlags_HorizontalScrollbar);
    // Draw the cached body only while it still describes the selection. `body` outlives a
    // selection change until the worker's read lands, so an unguarded render would show the
    // previous document's contents under the newly picked document's name; the pane goes blank
    // behind the "Loading..." cue instead.
    if (!s.body.empty() && async_load::ResultIsCurrent(s.loadedPath, SelectedPath(s))) {
        MarkdownPreviewRender::Options opts;
        opts.mode = MarkdownPreviewRender::Mode::Full;
        opts.clickableLinks = true;
        opts.selectableId = "##PlanDocViewerSel";
        MarkdownPreviewRender::Render(s.body, opts);
    }
    ImGui::EndChild();

    ImGui::End();
    d.showPlanDocViewer = open;
}

void PlanDocViewerOpenExternalFile(UiDrawSession& d, const std::string& absPathUtf8) {
    std::vector<std::string> one;
    one.push_back(absPathUtf8);
    PlanDocViewerOpenExternalFiles(d, one);
}

namespace {

// Returns whether the viewer opened. With `keepCaret` it does not while a text field has the caret: a toast offers to.
bool OpenExternalFiles(UiDrawSession& d, const std::vector<std::string>& absPathsUtf8, bool keepCaret) {
    ViewerState& s = State();
    int firstIdx = -1;
    for (std::size_t i = 0; i < absPathsUtf8.size(); ++i) {
        if (absPathsUtf8[i].empty()) {
            continue;
        }
        // Generic form matches how BuildIndex stores scanned paths, so the dedup
        // in FindCombinedIndex also catches a drop of a doc the scan already
        // lists. No existence check here (that is file I/O on the render thread
        // — Pillar 2); the per-frame async load takes an unreadable path off
        // the picker again and says so (ForgetDroppedFile).
        const std::string normalized = fs::path(absPathsUtf8[i]).generic_string();
        int idx = FindCombinedIndex(s, normalized);
        if (idx < 0) {
            s.droppedFiles.push_back(normalized);
            idx = CombinedCount(s) - 1;
        }
        if (firstIdx < 0) {
            firstIdx = idx;
        }
        LOG_INFO("plan-doc viewer: opening external markdown %s", normalized.c_str());
    }
    if (firstIdx < 0) {
        return false; // nothing usable in the batch — leave the window state alone
    }
    s.selectedIdx = firstIdx; // the first path is the active doc; the rest wait in the picker
    // A drop while the caret is in a text field must not take the caret away: the document waits in the viewer,
    // and the toast opens it.
    if (keepCaret && ImGui::GetCurrentContext() != nullptr && ImGui::GetIO().WantTextInput) {
        const std::string title = SmatchetLocalization::T("plandoc.drop.waiting.title", "File ready to read");
        const std::string body =
            SmatchetLocalization::Format("plandoc.drop.waiting.body", "%s is in Plan Docs. Click here to open it.",
                                         fs::path(SelectedPath(s)).filename().generic_string().c_str());
        const std::string path = SelectedPath(s);
        UiDrawSession* session = &d; // the app's one session, which outlives every toast
        SmatchetToastManager::Instance().PushClickable(title, body, ToastType::Info, 8000, [session, path] {
            ViewerState& viewer = State();
            const int idx = FindCombinedIndex(viewer, path); // another drop may have moved the selection since
            if (idx >= 0) {
                viewer.selectedIdx = idx;
            }
            session->showPlanDocViewer = true;
            session->requestPlanDocViewerFocus = true;
        });
        return false;
    }
    d.showPlanDocViewer = true;
    d.requestPlanDocViewerFocus = true;
    return true;
}

} // namespace

void PlanDocViewerOpenExternalFiles(UiDrawSession& d, const std::vector<std::string>& absPathsUtf8) {
    OpenExternalFiles(d, absPathsUtf8, false);
}

#if defined(SMATCHET_BUILD_UI_TESTS)
std::string PlanDocViewerSelectedPathForTest() { return SelectedPath(State()); }
#endif

namespace {

// Case-insensitive markdown extension check on a UTF-8 path (the OS hands drop
// paths as UTF-8). ASCII lowering is enough — the extensions matched are ASCII.
bool HasMarkdownExtension(const std::string& pathUtf8) {
    std::string ext = fs::path(pathUtf8).extension().generic_string();
    for (std::size_t i = 0; i < ext.size(); ++i) {
        if (ext[i] >= 'A' && ext[i] <= 'Z') {
            ext[i] = static_cast<char>(ext[i] - 'A' + 'a');
        }
    }
    return ext == ".md" || ext == ".markdown";
}

// One notice for a drop that held files the viewer does not open. Never an Error toast:
// those stay until dismissed, and a refused drop is not a fault. Each localized string is
// copied before the next lookup, which may reuse the buffer.
// `viewerOpened` is false when the accepted files wait in the picker because a text field had the caret.
void NotifyDropNotOpened(int opened, int ignored, bool viewerOpened) {
    if (opened == 0) {
        const std::string title = SmatchetLocalization::T("plandoc.drop.rejected.title", "File not opened");
        const std::string body =
            ignored == 1 ? std::string(SmatchetLocalization::T("plandoc.drop.rejected.one",
                                                               "Only .md and .markdown files open here."))
                         : std::string(SmatchetLocalization::Format(
                               "plandoc.drop.rejected.many",
                               "None of the %d files were opened: only .md and .markdown files open here.", ignored));
        SmatchetToastManager::Instance().Push(title, body, ToastType::Warning, 6000);
        return;
    }
    const std::string title = SmatchetLocalization::T("plandoc.drop.mixed.title", "Some files not opened");
    const std::string body =
        viewerOpened
            ? SmatchetLocalization::Format("plandoc.drop.mixed.body",
                                           "Opened %d of %d files. The rest are not .md or .markdown files.", opened,
                                           opened + ignored)
            : SmatchetLocalization::Format("plandoc.drop.mixed.waiting",
                                           "%d of %d files are in Plan Docs. The rest are not .md or .markdown files.",
                                           opened, opened + ignored);
    SmatchetToastManager::Instance().Push(title, body, ToastType::Info, 6000);
}

} // namespace

void PlanDocViewerOpenDroppedPaths(UiDrawSession& d, const std::vector<std::string>& pathsUtf8) {
    std::vector<std::string> markdown;
    int ignored = 0;
    for (const std::string& p : pathsUtf8) {
        if (p.empty()) {
            continue;
        }
        if (HasMarkdownExtension(p)) {
            markdown.push_back(p);
        } else {
            ++ignored;
        }
    }
    // Every match joins the picker and the first becomes the active doc. No-op on an empty batch.
    const bool opened = OpenExternalFiles(d, markdown, true);
    if (ignored == 0) {
        return; // the viewer opening is the feedback
    }
    LOG_INFO("file drop: %d non-markdown file(s) not opened — only .md/.markdown open in the Plan Docs viewer",
             ignored);
    NotifyDropNotOpened(static_cast<int>(markdown.size()), ignored, opened);
}

} // namespace smatchet
