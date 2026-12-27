#ifndef SMATCHET_P4V_LAUNCH_H
#define SMATCHET_P4V_LAUNCH_H

#include "ConfigManager.h"

#include <functional>
#include <string>

class IAppThreading;

/**
 * p4v / p4vc launcher, shared by the Annotate and User Info windows. Direct
 * `p4vc timelapse|change` by default; custom command templates require the
 * `annotate_allow_custom_commands` config opt-in. A program given by name is
 * looked up in the trusted folders and App Paths, never in the current
 * directory, and a file or changelist that the program would read as an option
 * or a command is refused. Windows-only (returns false elsewhere).
 */
namespace P4vLaunch {

/**
 * Launch p4vc (or the configured custom command) for a timelapse or change view.
 * `timelapseTemplate` / `changeTemplate` may contain `{file}` / `{line}` / `{cl}`
 * placeholders; empty templates fall back to direct p4vc. Returns true when the
 * launch was handed to the shell successfully. On false, `outFailureReason` (when given) holds a localized
 * sentence naming the cause and the fix; it is never left empty on a failure. Reads files and starts a program, so it
 * is for a worker; a click handler calls LaunchP4VcLikeReporting.
 */
bool LaunchP4VcLike(const AnnotateAnalysisConfig& cfg, const std::string& timelapseTemplate,
                    const std::string& changeTemplate, bool isTimelapse, const std::string& file, int line,
                    const std::string& cl, std::string* outFailureReason = nullptr);

/**
 * LaunchP4VcLike on a worker of `app`; it returns at once. A failure is shown on the UI thread: a toast with the cause
 * and the fix, and "Error: <reason>" handed to `onFailure` (when given) for the Annotate window's status line
 * (INPUT_UX_AUDIT.md #127). `onFailure` may run after its window is gone. UI thread only; `app` joins its workers
 * before it goes.
 */
void LaunchP4VcLikeReporting(IAppThreading& app, const AnnotateAnalysisConfig& cfg,
                             const std::string& timelapseTemplate, const std::string& changeTemplate, bool isTimelapse,
                             const std::string& file, int line, const std::string& cl,
                             std::function<void(const std::string&)> onFailure = nullptr);

} // namespace P4vLaunch

#endif
