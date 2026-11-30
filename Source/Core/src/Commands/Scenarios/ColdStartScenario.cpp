// ColdStartScenario — launch-to-first-frame and cache-open-to-publish timings.
// Reads the process-wide StartupTimeline (Source/Core/include/StartupTimeline.h) in OnFinish and reports three
// result rows, and only these:
//   launch_to_first_frame_ms   — ProcessStart → FirstFramePresented
//   launch_to_cache_publish_ms — ProcessStart → CacheOpenPublished
//   cache_open_ms              — CacheOpenBegin → CacheOpenPublished
// The numbers only mean "cold start" in a fresh process: scripts/dev/perf-run.sh always runs `scenario.run --spawn`,
// so each run is one. In a long-lived process the marks still hold that process's launch.
// The cache opens on a worker, so the run waits (up to --maxFrames) for the publish before it finishes. A mark that is
// still unset at the end gets no row (a -1 row would read as a huge improvement); it is listed in `missingMarks`.
// The startup rows carry `name`, `lastTotalMs` and `calls: 1` only: no p99Ms / maxMs / avgPerCallMs, because the
// per-frame Pillar-1 ceilings in perf-compare.py do not apply to a once-per-process span, and calls < the
// min_baseline_calls floor keeps them out of the relative gate until a baseline policy for them exists.
// No UiPerfMonitor rows: under --spawn the run starts at boot, so every per-frame scope's ring would hold the first
// draw, the font atlas build and the cache-publish frame, and their p99 / max would trip the Pillar-1 ceilings on
// startup frames. The steady-state frame after the open is the idle scenario's job.
// A launch open that degraded to a session-only cache sets no CacheOpenPublished mark, so its cache rows are omitted
// (a fast fallback to ':memory:' would read as an improvement) and the mark is listed in `missingMarks`.

#include "Commands/Scenarios/IScenario.h"
#include "StartupTimeline.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <string>

namespace smatchet {
namespace cmd {

namespace {

struct StartupSpan {
    const char* rowName;
    StartupMark from;
    StartupMark to;
};

const StartupSpan kStartupSpans[] = {
    {"launch_to_first_frame_ms", StartupMark::ProcessStart, StartupMark::FirstFramePresented},
    {"launch_to_cache_publish_ms", StartupMark::ProcessStart, StartupMark::CacheOpenPublished},
    {"cache_open_ms", StartupMark::CacheOpenBegin, StartupMark::CacheOpenPublished},
};

const char* MarkName(StartupMark mark) {
    switch (mark) {
    case StartupMark::ProcessStart:
        return "ProcessStart";
    case StartupMark::CacheOpenBegin:
        return "CacheOpenBegin";
    case StartupMark::CacheOpenPublished:
        return "CacheOpenPublished";
    case StartupMark::FirstFramePresented:
        return "FirstFramePresented";
    }
    return "Unknown";
}

} // namespace

class ColdStartScenario : public IScenario {
  public:
    std::string Name() const override { return "cold-start"; }

    void OnStart(IAppScenarioHost& /*app*/, const nlohmann::json& args, std::string& /*outErr*/) override {
        minFrames_ = (std::max)(1, args.value("frames", 1));
        maxFrames_ = (std::max)(minFrames_, args.value("maxFrames", 600));
    }

    void OnFrame(IAppScenarioHost& /*app*/, int /*frameIndex*/) override {
        // No-op: the marks are set by the boot path; this only waits for the cache publish.
    }

    bool IsDone(int frameIndex) const override {
        if (frameIndex < minFrames_) {
            return false;
        }
        return frameIndex >= maxFrames_ || (StartupTimeline::IsMarked(StartupMark::CacheOpenPublished) &&
                                            StartupTimeline::IsMarked(StartupMark::FirstFramePresented));
    }

    nlohmann::json OnFinish(IAppScenarioHost& /*app*/) override {
        nlohmann::json rowsJson = nlohmann::json::array();
        nlohmann::json timings = nlohmann::json::object();
        nlohmann::json missing = nlohmann::json::array();
        for (const StartupSpan& span : kStartupSpans) {
            const double ms = StartupTimeline::ElapsedMs(span.from, span.to);
            if (ms < 0.0) {
                timings[span.rowName] = nullptr;
                continue;
            }
            timings[span.rowName] = ms;
            nlohmann::json row = nlohmann::json::object();
            row["name"] = span.rowName;
            row["lastTotalMs"] = ms;
            row["calls"] = 1;
            rowsJson.push_back(std::move(row));
        }
        for (int i = 0; i < StartupTimeline::kMarkCount; ++i) {
            const StartupMark mark = static_cast<StartupMark>(i);
            if (!StartupTimeline::IsMarked(mark)) {
                missing.push_back(MarkName(mark));
            }
        }

        nlohmann::json out;
        out["minFrames"] = minFrames_;
        out["maxFrames"] = maxFrames_;
        out["timings"] = std::move(timings);
        out["missingMarks"] = std::move(missing);
        out["rows"] = std::move(rowsJson);
        return out;
    }

  private:
    int minFrames_ = 1;
    int maxFrames_ = 600;
};

} // namespace cmd
} // namespace smatchet

std::unique_ptr<smatchet::cmd::IScenario> MakeColdStartScenario() {
    return std::make_unique<smatchet::cmd::ColdStartScenario>();
}
