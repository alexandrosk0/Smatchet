#include "AnnotateAnalysisUi_Internal.h"

#include "CallstackParser.h"
#include "Logger.h"
#include "P4Annotate.h"
#include "Tracker/TrackerInputNormalisePure.h"
#include "Ui/P4ClPreview.h"

#include <chrono>
#include <string>
#include <utility>
#include <vector>

namespace AnnotateInternal {

void JoinWorkerIfNeeded() {
    if (State().worker.Thread.joinable() && !State().worker.Running.load()) {
        State().worker.Thread.join();
    }
}

void MirrorWorkerToDisplay() {
    std::lock_guard<std::mutex> lkW(State().worker.Mutex);
    if (State().worker.Rows.empty() && !State().worker.Running.load()) {
        return;
    }
    std::lock_guard<std::mutex> lkD(State().displayMutex);
    State().displayRows = State().worker.Rows;
}

void ResetDetailAfterRunComplete() {
    if (!State().worker.PendingPublish.exchange(false)) {
        return;
    }
    std::lock_guard<std::mutex> lkD(State().displayMutex);
    const size_t n = State().displayRows.size();
    State().detailFuts.assign(n, std::shared_future<DetailPack>());
    State().detailPhase.assign(n, 0);
    State().detailData.assign(n, DetailPack{});
    State().detailScrolled.assign(n, false);
}

void WorkerThreadMain(size_t n) {
    AnnotateAnalysisConfig cfg = State().worker.Cfg;
    const std::string atCl = State().worker.AtChangelist;
    P4ChangelistDescribeCache* cache = State().worker.Cache.get();
    LOG_INFO("Annotate worker: started rows=%zu atCl=\"%s\" p4_exe=\"%s\"", n, atCl.c_str(), cfg.P4Executable.c_str());
    try {
        int failures = 0;
        for (size_t i = 0; i < n; ++i) {
            if (State().worker.Cancel.load()) {
                LOG_INFO("Annotate worker: cancelled at row %zu/%zu (failures=%d)", i, n, failures);
                break;
            }
            AnnotateRow row;
            {
                std::lock_guard<std::mutex> lk(State().worker.Mutex);
                if (i >= State().worker.Rows.size()) {
                    break;
                }
                row = State().worker.Rows[i];
            }
            P4LineAnnotate b = P4AnnotateLine(cfg, row.PathForP4, row.Parsed.LineNumber, atCl);
            if (!b.Error.empty()) {
                LOG_WARN("Annotate worker: row=%zu path=%s line=%d err=%s", i + 1, row.PathForP4.c_str(),
                         row.Parsed.LineNumber, b.Error.c_str());
                ++failures;
            }
            if (!b.Changelist.empty() && cache) {
                P4ChangelistDetails d = cache->GetOrFetch(cfg, b.Changelist);
                if (!d.Date.empty()) {
                    b.Date = d.Date;
                }
                if (!d.Author.empty() && b.User.empty()) {
                    b.User = d.Author;
                }
            }
            {
                std::lock_guard<std::mutex> lk(State().worker.Mutex);
                if (i < State().worker.Rows.size()) {
                    State().worker.Rows[i].Annotate = std::move(b);
                }
            }
            State().worker.Progress = static_cast<int>(i + 1);
        }
        if (!State().worker.Cancel.load()) {
            LOG_INFO("Annotate worker: finished rows=%zu failures=%d", n, failures);
        }
    } catch (const std::exception& ex) {
        LOG_ERROR("Annotate worker: exception: %s", ex.what());
    } catch (...) {
        LOG_ERROR("Annotate worker: unknown exception");
    }
    State().worker.PendingPublish = true;
    State().worker.Running = false;
}

void StartWorker(std::vector<AnnotateRow> rows, AnnotateAnalysisConfig cfg, std::string atCl) {
    JoinWorkerIfNeeded();
    LOG_INFO("Annotate: StartWorker rows=%zu atCl=\"%s\"", rows.size(), atCl.c_str());
    State().worker.Cancel = false;
    State().worker.Progress = 0;
    State().worker.PendingPublish = false;
    State().worker.Cfg = std::move(cfg);
    State().worker.AtChangelist = std::move(atCl);
    const int cap =
        State().worker.Cfg.ChangelistCacheMaxEntries > 0 ? State().worker.Cfg.ChangelistCacheMaxEntries : 512;
    State().worker.Cache = std::make_unique<P4ChangelistDescribeCache>(cap);
    const size_t n = rows.size();
    State().worker.Total = n;
    {
        std::lock_guard<std::mutex> lk(State().worker.Mutex);
        State().worker.Rows = std::move(rows);
    }
    {
        std::lock_guard<std::mutex> lkW(State().worker.Mutex);
        std::lock_guard<std::mutex> lkD(State().displayMutex);
        State().displayRows = State().worker.Rows;
        State().detailFuts.assign(n, std::shared_future<DetailPack>());
        State().detailPhase.assign(n, 0);
        State().detailData.assign(n, DetailPack{});
        State().detailScrolled.assign(n, false);
    }
    State().worker.Running = true;
    State().worker.Thread = std::thread(WorkerThreadMain, n);
}

void RunAnnotateProcessFromBuffers() {
    State().lastUiStatus.clear();
    // The checked fields keep the last value that worked while they show an error: text they refused is not
    // carried into the config here either, where the next save of any setting would write it to disk.
    auto& cfg = State().annotateCfg;
    cfg.P4Executable = TrackerInputNormalise::AcceptedOr(TrackerInputNormalise::NormaliseExecutablePath(State().p4Exe),
                                                         cfg.P4Executable);
    cfg.P4VcExecutable = TrackerInputNormalise::AcceptedOr(
        TrackerInputNormalise::NormaliseExecutablePath(State().p4vcExe), cfg.P4VcExecutable);
    cfg.TimelapseCommandTemplate = State().timeTpl;
    cfg.ChangeCommandTemplate = State().changeTpl;
    cfg.AiChatUrl =
        TrackerInputNormalise::AcceptedOr(TrackerInputNormalise::ValidateHttpUrl(State().aiUrl), cfg.AiChatUrl);
    // PathRemaps are owned directly by the multi-rule editor (it writes cfg.PathRemaps +
    // persists on each row edit), so no buffer→cfg rebuild is needed here.
    LogAnnotateP4PathsIfChanged("process");
    std::vector<std::string> keywords = SplitIgnoreKeywords(std::string(State().ignoreBuf.data()));
    if (keywords.empty()) {
        keywords = State().annotateCfg.DefaultIgnoreKeywords;
    }
    std::vector<ParsedCallstackFrame> parsed = ParseCallstackText(std::string(State().callstackBuf));
    std::vector<AnnotateRow> rows;
    for (auto& p : parsed) {
        if (FrameMatchesIgnoreKeywords(p, keywords)) {
            continue;
        }
        AnnotateRow br;
        br.Parsed = std::move(p);
        br.PathForP4 = ApplyPathRemaps(br.Parsed.FilePath, State().annotateCfg.PathRemaps);
        rows.push_back(std::move(br));
        if (static_cast<int>(rows.size()) >= State().maxFramesVal) {
            break;
        }
    }
    {
        std::lock_guard<std::mutex> lk(State().displayMutex);
        State().displayRows.clear();
        State().detailFuts.clear();
        State().detailPhase.clear();
        State().detailData.clear();
        State().detailScrolled.clear();
    }
    if (rows.empty()) {
        State().lastUiStatus = "No stack frames parsed (check format and ignore list).";
    } else {
        StartWorker(std::move(rows), State().annotateCfg, std::string(State().atClBuf));
    }
}

void EnsureDetailLoading(size_t idx, const AnnotateAnalysisConfig& cfg, const std::string& atCl) {
    std::lock_guard<std::mutex> lk(State().displayMutex);
    if (idx >= State().displayRows.size()) {
        return;
    }
    if (idx >= State().detailPhase.size() || State().detailPhase[idx] != 0) {
        return;
    }
    State().detailPhase[idx] = 1;
    const std::string path = State().displayRows[idx].PathForP4;
    LOG_DEBUG("Annotate detail: async load start idx=%zu path=%s", idx, path.c_str());
    std::future<DetailPack> fut = std::async(std::launch::async, [cfg, path, atCl]() {
        DetailPack p;
        Result<std::vector<P4AnnotatedLine>> annotated = P4AnnotateFile(cfg, path, atCl);
        if (annotated.has_value()) {
            p.Lines = std::move(annotated.value());
        } else {
            p.Error = std::move(annotated.error());
        }
        for (auto& ln : p.Lines) {
            if (!ln.Changelist.empty()) {
                P4ChangelistDetails d = P4ClPreview::Cache().GetOrFetch(cfg, ln.Changelist);
                if (!d.Date.empty()) {
                    ln.Date = d.Date;
                }
                if (!d.Author.empty() && ln.User.empty()) {
                    ln.User = d.Author;
                }
            }
        }
        return p;
    });
    State().detailFuts[idx] = fut.share();
}

void PollDetails() {
    for (size_t i = 0; i < State().detachedDetailFuts.size();) {
        if (!State().detachedDetailFuts[i].valid() ||
            State().detachedDetailFuts[i].wait_for(std::chrono::milliseconds(0)) == std::future_status::ready) {
            State().detachedDetailFuts.erase(
                State().detachedDetailFuts.begin() +
                static_cast<std::vector<std::shared_future<DetailPack>>::difference_type>(i));
        } else {
            ++i;
        }
    }
    P4ClPreview::ReapDetached();

    // Issue #1459 — reap day→CL resolve futures detached on calendar re-confirm. Drop only ready
    // ones (wait_for(0) never blocks) so an unready scan's blocking destructor never runs here.
    for (size_t i = 0; i < State().detachedBeforeClFuts.size();) {
        if (!State().detachedBeforeClFuts[i].valid() ||
            State().detachedBeforeClFuts[i].wait_for(std::chrono::milliseconds(0)) == std::future_status::ready) {
            State().detachedBeforeClFuts.erase(
                State().detachedBeforeClFuts.begin() +
                static_cast<std::vector<std::shared_future<std::pair<std::string, std::string>>>::difference_type>(i));
        } else {
            ++i;
        }
    }

    std::lock_guard<std::mutex> lk(State().displayMutex);
    for (size_t i = 0; i < State().detailFuts.size(); ++i) {
        if (i >= State().detailPhase.size() || State().detailPhase[i] != 1) {
            continue;
        }
        if (!State().detailFuts[i].valid()) {
            continue;
        }
        if (State().detailFuts[i].wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
            continue;
        }
        std::string pathForLog;
        if (i < State().displayRows.size()) {
            pathForLog = State().displayRows[i].PathForP4;
        }
        try {
            State().detailData[i] = State().detailFuts[i].get();
        } catch (const std::exception& ex) {
            LOG_WARN("Annotate detail: idx=%zu path=%s async exception=%s", i, pathForLog.c_str(), ex.what());
            State().detailData[i].Error = std::string("detail load failed: ") + ex.what();
        } catch (...) {
            LOG_WARN("Annotate detail: idx=%zu path=%s async unknown exception", i, pathForLog.c_str());
            State().detailData[i].Error = "detail load failed";
        }
        if (!State().detailData[i].Error.empty()) {
            LOG_WARN("Annotate detail: idx=%zu path=%s err=%s", i, pathForLog.c_str(),
                     State().detailData[i].Error.c_str());
        }
        State().detailPhase[i] = 2;
    }
}

#if defined(SMATCHET_BUILD_UI_TESTS)
// Bucket-E seams for the Entry tab (tests/ui/annotate_entry_scroll.test.cpp): show a loaded file of `lineCount` lines
// without p4, draw its tab, and tell whether the one scroll to the target line is done. End clears the rows.
extern "C" void SmatchetUiTestAnnotateEntryTabBegin(int lineCount, int targetLine) {
    AnnotateRow row;
    row.PathForP4 = "//depot/ui_test.cpp";
    row.Parsed.LineNumber = targetLine;
    DetailPack pack;
    for (int i = 1; i <= lineCount; ++i) {
        P4AnnotatedLine line;
        line.SourceLine = i;
        line.Code = "int value" + std::to_string(i) + " = 0;";
        pack.Lines.push_back(std::move(line));
    }
    std::lock_guard<std::mutex> lk(State().displayMutex);
    State().displayRows.assign(1, row);
    State().detailFuts.assign(1, std::shared_future<DetailPack>());
    State().detailPhase.assign(1, 2);
    State().detailData.assign(1, std::move(pack));
    State().detailScrolled.assign(1, false);
}

extern "C" void SmatchetUiTestDrawAnnotateEntryTab(AppController* app) {
    std::vector<AnnotateRow> rows;
    {
        std::lock_guard<std::mutex> lk(State().displayMutex);
        rows = State().displayRows;
    }
    if (app == nullptr || rows.empty()) {
        return;
    }
    const std::string noIssue;
    AnnotateDrawCtx ctx{*app, nullptr, noIssue, State().annotateCfg.UiColors, rows, rows.size(), false, 0};
    DrawAnnotateEntryTab(ctx, 0);
}

extern "C" bool SmatchetUiTestAnnotateEntryTabScrolled() {
    return !State().detailScrolled.empty() && State().detailScrolled[0];
}

extern "C" void SmatchetUiTestAnnotateEntryTabEnd() {
    std::lock_guard<std::mutex> lk(State().displayMutex);
    State().displayRows.clear();
    State().detailFuts.clear();
    State().detailPhase.clear();
    State().detailData.clear();
    State().detailScrolled.clear();
}
#endif

} // namespace AnnotateInternal
