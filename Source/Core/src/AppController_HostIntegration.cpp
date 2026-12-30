// AppController_HostIntegration.cpp — host-integration cluster extracted from
// AppController.cpp (behavior-preserving TU split, plan
// docs/plans/appcontroller-clusters-followup.md). Method DECLARATIONS stay in
// AppController.h; only the definitions moved, so linkage and behavior are identical.
// The cluster is the surface an embedding shell registers (the host-callback setters)
// plus the actions that invoke it: closing the embedded UI, requesting app quit,
// opening URLs (delegated to Ui/ExternalUrlOpen, which owns the scheme policy and the
// per-platform system launch), the automation sink registration wired up at early init,
// and the file-open-dialog request. Includes are curated from what the moved bodies
// actually use. No winsock preamble — this TU pulls no cpr/curl header.
// clang-format off
// SMATCHET_DEVIATION(rule=app-controller-fan-in; reason=behavior-preserving TU split of AppController.cpp, a companion TU defining the AppController host-integration methods needs the full class definition and adds no new coupling; owner=orchestrator; revisit=when AppController.h is narrowed per ADR-0020 / debt.md)
#include "AppController.h"
// clang-format on
#include "AppControllerImpl.h"
// The pImpl inline constructor instantiates the destructor of every unguarded owned member in
// each including TU, so the Lua automation host must be complete here — and the automation
// sink delegators below also call through it. Mirrors the sibling companion TUs that include
// the impl header.
#include "LuaAutomationHost.h"

#include "Ui/ExternalUrlOpen.h"

#include <atomic>
#include <functional>
#include <string>
#include <utility>
#include <vector>

void AppController::SetOpenUrlHandler(std::function<void(const std::string&)> handler) {

    hostCallbacks_.OpenUrl = std::move(handler);
}

void AppController::SetCloseEmbeddedUiHandler(std::function<void()> handler) {

    hostCallbacks_.CloseEmbeddedUi = std::move(handler);
}

void AppController::CloseEmbeddedUi() {

    if (hostCallbacks_.CloseEmbeddedUi) {

        hostCallbacks_.CloseEmbeddedUi();
    }
}

void AppController::SetRequestAppQuitHandler(std::function<void()> handler) {
    hostCallbacks_.RequestAppQuit = std::move(handler);
}

#if defined(SMATCHET_BUILD_UI_TESTS)
namespace {
// Quit requests counted while a UI test holds them; negative when none does.
std::atomic<int> s_heldQuitRequests{-1};
} // namespace

// While on, a quit request is counted and the app the test runs in goes on. Returns the count so far.
extern "C" int SmatchetUiTestHoldQuitRequests(bool on) {
    const int before = s_heldQuitRequests.exchange(on ? 0 : -1);
    return before < 0 ? 0 : before;
}

// True while a UI test holds quit requests. For a caller that would do something else before
// it asks to quit (the Preferences restart button starts a second instance first).
extern "C" bool SmatchetUiTestQuitRequestsHeld() { return s_heldQuitRequests.load() >= 0; }
#endif

void AppController::RequestAppQuit() const {
#if defined(SMATCHET_BUILD_UI_TESTS)
    int held = s_heldQuitRequests.load();
    while (held >= 0) { // counted in one step: a release in between must not be undone
        if (s_heldQuitRequests.compare_exchange_weak(held, held + 1)) {
            return;
        }
    }
#endif

    if (hostCallbacks_.RequestAppQuit) {

        hostCallbacks_.RequestAppQuit();
    }
}

void AppController::SetRuntimePluginHost(PluginHost* host) { runtimePluginHost_ = host; }

void AppController::OpenUrl(const std::string& url) const { TryOpenUrl(url); }

bool AppController::TryOpenUrl(const std::string& url) const {
    if (url.empty()) {
        ExternalUrlOpen::NotifyNoLink("AppController::OpenUrl");
        return false;
    }
    // The shared policy (ExternalUrlPolicyPure.h) allows only http(s) and mailto, parsed strictly; a refusal is
    // logged and toasted there. The host handler, when set, receives only URLs that passed it.
    if (hostCallbacks_.OpenUrl) {
        std::string launchUrl;
        if (!ExternalUrlOpen::PrepareOrNotify(url, "AppController::OpenUrl", launchUrl)) {
            return false;
        }
        hostCallbacks_.OpenUrl(launchUrl);
        return true;
    }
    return ExternalUrlOpen::Open(url, "AppController::OpenUrl");
}

// AddAutomationLogSink / ClearAutomationLogSinks moved to LuaAutomationHost in Phase 1A of
// the item 14 extraction. Thin delegators below.

void AppController::AddAutomationLogSink(std::function<void(const std::string&)> sink) {
    if (impl_->luaHost_) {
        impl_->luaHost_->AddAutomationLogSink(std::move(sink));
    } else {
        // OnEarlyInit fires before Initialize constructs the Lua host, so the sink is
        // buffered here and drained into the host immediately after construction.
        if (sink) {
            pendingLogSinks_.push_back(std::move(sink));
        }
    }
}

void AppController::ClearAutomationLogSinks() {
    if (impl_->luaHost_) {
        impl_->luaHost_->ClearAutomationLogSinks();
    }
    // The error sinks capture plugins too (LuaConsolePlugin's `[this]`), and the automation worker can still
    // report a Lua error after the plugins are gone and before ~AppController joins it. Both clears wait for a
    // sink still running on that worker, so none outlives the plugins destroyed after this returns.
    errorSinks_.ClearAndWait();
}

void AppController::AddAutomationErrorSink(std::function<void(const std::string&)> sink) {
    errorSinks_.Add(std::move(sink));
}

bool AppController::ConsumeScriptingWindowRequest() { return scriptingWindowOpenRequested_.exchange(false); }

void AppController::SetAttachmentViewerHandler(AttachmentViewerHandler handler) {

    hostCallbacks_.AttachmentViewer = std::move(handler);
}

void AppController::SetAttachmentPreviewHandler(AttachmentPreviewHandler handler) {

    hostCallbacks_.AttachmentPreview = std::move(handler);
}

void AppController::SetAttachmentCollectionHandler(AttachmentCollectionHandler handler) {

    hostCallbacks_.AttachmentCollection = std::move(handler);
}

void AppController::SetOpenFilePathsHandler(OpenFilePathsHandler handler) {

    hostCallbacks_.OpenFilePaths = std::move(handler);
}

void AppController::RequestOpenFilePaths(bool allowMultiple, const std::string& initialDirectoryUtf8,

                                         std::function<void(std::vector<std::string>)> onComplete) const {

    if (!onComplete) {

        return;
    }

    if (hostCallbacks_.OpenFilePaths) {

        hostCallbacks_.OpenFilePaths(allowMultiple, initialDirectoryUtf8, std::move(onComplete));

        return;
    }

    onComplete({});
}
