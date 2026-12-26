// The Annotate window's own state machine, driven through the real AnnotateAnalysisUi in a headless ImGui
// context (the posix-core-check archive links the Ui code; no renderer, no Perforce). Covers:
//   #3194  letting go of a file that is still loading never waits for it on the UI thread
//   #3200  a day-to-changelist answer is dropped once the issue, the field or the window it was for is gone
//   #3201  Esc in the assign dialog closes the dialog, not the whole window

#include <doctest/doctest.h>

#include "../support/HeadlessImGui.h"
#include "../support/OfflineQueueTestEnv.h"

#include "AppController.h"
#include "Ui/P4vLaunch.h"
#include "Ui/SmatchetToast.h"

#include "imgui.h"
#include "imgui_internal.h"

// The module's private header, for its state. It redefines `ImGui` to the localized wrapper for the rest of the
// file, so it comes last and the raw namespace is reached through `RawImGui`.
namespace RawImGui = ImGui;
#include "../../Source/Core/src/Ui/AnnotateAnalysisUi_Internal.h"

#include <atomic>
#include <chrono>
#include <future>
#include <functional>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {

/// A std::async task that stays "running" until it is released. Its future blocks in the destructor of the last
/// reference, exactly like a p4 call that has not come back. A time limit keeps a regression from hanging the run.
class HeldTask {
  public:
    template <typename T> std::shared_future<T> Start(T value) {
        std::shared_ptr<Shared> s = shared_;
        return std::async(std::launch::async,
                          [s, value]() {
                              const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
                              while (!s->Release.load() && std::chrono::steady_clock::now() < deadline) {
                                  std::this_thread::sleep_for(std::chrono::milliseconds(1));
                              }
                              s->Finished.store(true);
                              return value;
                          })
            .share();
    }
    void Release() { shared_->Release.store(true); }
    bool Finished() const { return shared_->Finished.load(); }
    ~HeldTask() { Release(); }

  private:
    struct Shared {
        std::atomic<bool> Release{false};
        std::atomic<bool> Finished{false};
    };
    std::shared_ptr<Shared> shared_ = std::make_shared<Shared>();
};

using ClAnswer = std::pair<std::string, std::string>;

/// The Annotate window open on an issue, with whatever state a test puts into it.
struct AnnotateFixture {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    smatchet_tests::HeadlessImGui gui;
    AppController app;
    AnnotateAnalysisUi ui;
    bool open = true;

    void Draw(const std::string& issueKey) {
        gui.Frame([&]() {
            ui.SetAnnotatePanelOpen(open);
            ui.ServiceBackground();
            ui.DrawWindow(app, &open, issueKey);
        });
    }
    void OpenOn(const std::string& issueKey) {
        for (int i = 0; i < 3; ++i) {
            Draw(issueKey);
        }
        REQUIRE(open);
    }
    /// One row whose annotated file is still loading.
    void PutLoadingRow(HeldTask& load) {
        State().displayRows.assign(1, AnnotateRow());
        State().detailFuts.assign(1, load.Start(DetailPack()));
        State().detailPhase.assign(1, 1);
        State().detailData.assign(1, DetailPack());
        State().detailScrolled.assign(1, false);
    }
    void StartDayLookup(HeldTask& scan) {
        State().beforeClFut = scan.Start(ClAnswer("111", ""));
        State().beforeClResolving = true;
        State().lastUiStatus = "Resolving first submitted changelist for that day...";
    }
    /// Puts the caret into the "before changelist" field.
    void FocusChangelistField(const std::string& issueKey) {
        ImGuiWindow* const window = RawImGui::FindWindowByName("Annotate###AnnotateAnalysisModal");
        REQUIRE(window != nullptr);
        // The field sits inside the "Callstack" tab of the tab bar; ImGui pushes both onto the id stack.
        const ImGuiID tabBar = window->GetID("annotate_main_tabs");
        const ImGuiID tab = ImHashStr(SmatchetLocalization::LabelFromSource("Callstack"), 0, tabBar);
        const ImGuiID field = ImHashStr("##before_cl_optional", 0, tab);
        gui.Frame([&]() {
            RawImGui::ActivateItemByID(field);
            ui.DrawWindow(app, &open, issueKey);
        });
        Draw(issueKey);
        REQUIRE(gui.ctx->ActiveId == field);
    }
    /// Lets the scan end and gives the window every chance to apply its answer.
    void FinishDayLookup(HeldTask& scan, const std::string& issueKey) {
        scan.Release();
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (!scan.Finished() && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        for (int i = 0; i < 20; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            Draw(issueKey);
        }
    }
};

} // namespace

TEST_CASE("Annotate: a callstack run that ends does not wait for a file still loading (#3194)") {
    AnnotateFixture f;
    HeldTask load;
    f.PutLoadingRow(load);
    State().worker.PendingPublish = true;

    AnnotateInternal::ResetDetailAfterRunComplete();

    CHECK_FALSE(load.Finished());
    CHECK(State().detachedDetailFuts.size() == 1);
    REQUIRE(State().detailFuts.size() == 1);
    CHECK_FALSE(State().detailFuts[0].valid());
    CHECK(State().detailPhase[0] == 0); // asked for again when its tab is drawn
}

TEST_CASE("Annotate: Process does not wait for a file still loading (#3194)") {
    AnnotateFixture f;
    HeldTask load;
    f.PutLoadingRow(load);

    AnnotateInternal::RunAnnotateProcessFromBuffers(); // the callstack box is empty: only the reset part runs

    CHECK_FALSE(load.Finished());
    CHECK(State().detachedDetailFuts.size() == 1);
    CHECK(State().detailFuts.empty());
}

TEST_CASE("Annotate: starting the row worker does not wait for a file still loading (#3194)") {
    AnnotateFixture f;
    HeldTask load;
    f.PutLoadingRow(load);

    AnnotateInternal::StartWorker(std::vector<AnnotateRow>(), AnnotateAnalysisConfig(), std::string());

    CHECK_FALSE(load.Finished());
    CHECK(State().detachedDetailFuts.size() == 1);
}

TEST_CASE("Annotate: closing does not wait for a file still loading, and the parked load is reaped (#3194)") {
    AnnotateFixture f;
    HeldTask load;
    f.PutLoadingRow(load);
    bool open = true;

    AnnotateInternal::CloseAnnotateModal(&open);

    CHECK_FALSE(load.Finished());
    CHECK_FALSE(open);
    REQUIRE(State().detachedDetailFuts.size() == 1);
    load.Release();
    State().detachedDetailFuts[0].wait();
    AnnotateInternal::PollDetails();
    CHECK(State().detachedDetailFuts.empty());
}

TEST_CASE("Annotate: a day's changelist reaches the field of the issue it was picked for") {
    AnnotateFixture f;
    f.OpenOn("PROJ-1");
    HeldTask scan;
    f.StartDayLookup(scan);
    f.FinishDayLookup(scan, "PROJ-1");
    CHECK(std::string(State().atClBuf) == "111");
    CHECK_FALSE(State().beforeClResolving);
}

TEST_CASE("Annotate: a day's changelist never lands on another issue (#3200)") {
    AnnotateFixture f;
    f.OpenOn("PROJ-1");
    HeldTask scan;
    f.StartDayLookup(scan);

    f.Draw("PROJ-2");
    CHECK_FALSE(scan.Finished()); // dropped without waiting for the scan
    AnnotateInternal::CopyToBuffer(State().atClBuf, "222");
    f.FinishDayLookup(scan, "PROJ-2");

    CHECK(std::string(State().atClBuf) == "222");
    CHECK_FALSE(State().beforeClResolving);
    CHECK(State().lastUiStatus.empty()); // no "Resolving..." left behind for a lookup nobody waits for
    CHECK(State().detachedBeforeClFuts.empty());
}

TEST_CASE("Annotate: closing drops the day lookup, so a reopen is not filled by it (#3200)") {
    AnnotateFixture f;
    f.OpenOn("PROJ-1");
    HeldTask scan;
    f.StartDayLookup(scan);

    AnnotateInternal::CloseAnnotateModal(&f.open);
    CHECK_FALSE(scan.Finished());
    CHECK_FALSE(State().beforeClResolving);
    f.open = true;
    f.FinishDayLookup(scan, "PROJ-1");
    CHECK(std::string(State().atClBuf).empty());
}

TEST_CASE("Annotate: a typed changelist wins over a day still being looked up (#3200)") {
    AnnotateFixture f;
    f.OpenOn("PROJ-1");
    HeldTask scan;
    f.StartDayLookup(scan);
    f.FocusChangelistField("PROJ-1");
    RawImGui::GetIO().AddInputCharacter('7');
    f.Draw("PROJ-1");
    f.Draw("PROJ-1");
    CHECK_FALSE(State().beforeClResolving);
    f.FinishDayLookup(scan, "PROJ-1");
    CHECK(std::string(State().atClBuf) == "7");
}

TEST_CASE("Annotate: a day's changelist waits while the caret is in the field, and is not lost (#3200)") {
    AnnotateFixture f;
    f.OpenOn("PROJ-1");
    HeldTask scan;
    f.StartDayLookup(scan);
    f.FocusChangelistField("PROJ-1");

    f.FinishDayLookup(scan, "PROJ-1");
    // Not announced before it is in the field: ImGui writes its own copy back while the caret is there.
    CHECK(State().beforeClResolving);
    CHECK(std::string(State().atClBuf).empty());

    RawImGui::ClearActiveID();
    f.Draw("PROJ-1");
    f.Draw("PROJ-1");
    CHECK_FALSE(State().beforeClResolving);
    CHECK(std::string(State().atClBuf) == "111");
}

TEST_CASE("Annotate: Esc in the assign dialog closes the dialog and leaves the window open (#3201)") {
    AnnotateFixture f;
    f.OpenOn("PROJ-1");
    State().openAssignModal = true;
    for (int i = 0; i < 3; ++i) {
        f.Draw("PROJ-1");
    }
    REQUIRE(f.gui.ctx->OpenPopupStack.Size == 1);

    RawImGui::GetIO().AddKeyEvent(ImGuiKey_Escape, true);
    f.Draw("PROJ-1");
    RawImGui::GetIO().AddKeyEvent(ImGuiKey_Escape, false);
    f.Draw("PROJ-1");
    CHECK(f.open);
    CHECK(f.gui.ctx->OpenPopupStack.Size == 0);

    // With the dialog gone, Esc belongs to the window again.
    f.Draw("PROJ-1");
    RawImGui::GetIO().AddKeyEvent(ImGuiKey_Escape, true);
    f.Draw("PROJ-1");
    CHECK_FALSE(f.open);
}

TEST_CASE("Annotate: a held Esc and one for a menu or dropdown do not reach the window (#3201)") {
    AnnotateFixture f;
    f.OpenOn("PROJ-1");
    ImGuiIO& io = RawImGui::GetIO();

    // Held down: closes the dialog once and nothing after it.
    State().openAssignModal = true;
    for (int i = 0; i < 3; ++i) {
        f.Draw("PROJ-1");
    }
    REQUIRE(f.gui.ctx->OpenPopupStack.Size == 1);
    io.AddKeyEvent(ImGuiKey_Escape, true);
    for (int i = 0; i < 60; ++i) { // a second, well past the key repeat delay
        f.Draw("PROJ-1");
    }
    io.AddKeyEvent(ImGuiKey_Escape, false);
    f.Draw("PROJ-1");
    CHECK(f.open);
    CHECK(f.gui.ctx->OpenPopupStack.Size == 0);

    // A popup that is not a dialog: ImGui itself closes it, before the window is drawn.
    const auto drawWithPopup = [&f](bool openIt) {
        f.gui.Frame([&]() {
            f.ui.DrawWindow(f.app, &f.open, "PROJ-1");
            RawImGui::Begin("Annotate###AnnotateAnalysisModal");
            if (openIt) {
                RawImGui::OpenPopup("menu");
            }
            if (RawImGui::BeginPopup("menu")) {
                RawImGui::Button("Copy");
                RawImGui::EndPopup();
            }
            RawImGui::End();
        });
    };
    drawWithPopup(true);
    drawWithPopup(false);
    drawWithPopup(false);
    REQUIRE(f.gui.ctx->OpenPopupStack.Size == 1);
    io.AddKeyEvent(ImGuiKey_Escape, true);
    drawWithPopup(false);
    io.AddKeyEvent(ImGuiKey_Escape, false);
    drawWithPopup(false);
    CHECK(f.gui.ctx->OpenPopupStack.Size == 0);
    CHECK(f.open);
}

TEST_CASE("Annotate: letting go of a loading file and of a day lookup stops their p4 (#3194)") {
    AnnotateFixture f;
    f.OpenOn("PROJ-1");
    HeldTask load;
    HeldTask scan;
    f.PutLoadingRow(load);
    State().beforeClFut = scan.Start(ClAnswer("111", ""));
    const P4CancelFlag detail = State().detailCancel;
    const P4CancelFlag day = State().beforeClCancel;
    AnnotateInternal::CloseAnnotateModal(&f.open);
    CHECK(detail->load());
    CHECK(day->load());
    // The next loads are not cancelled, and a closed window that is drawn again does not make new flags.
    const P4CancelFlag next = State().detailCancel;
    CHECK_FALSE(next->load());
    CHECK_FALSE(State().beforeClCancel->load());
    AnnotateInternal::CloseAnnotateModal(&f.open);
    CHECK(State().detailCancel == next);
}

namespace {

/// Holds what it is given until the test runs it.
struct HeldThreading final : IAppThreading {
    bool IsOnUiThread() const override { return true; }
    void PostToMainThread(std::function<void()> fn) override { posts.push_back(std::move(fn)); }
    void LaunchBackgroundTask(std::function<void()> task) override {
        if (refuse) {
            throw std::runtime_error("no thread");
        }
        tasks.push_back(std::move(task));
    }
    bool refuse = false;
    std::vector<std::function<void()>> tasks;
    std::vector<std::function<void()>> posts;
};

} // namespace

TEST_CASE("P4V is started on a worker, and a failure is shown on the UI thread") {
    SmatchetToastManager& toasts = SmatchetToastManager::Instance();
    toasts.ClearHistory();
    HeldThreading threads;
    std::string status;
    const auto click = [&]() {
        P4vLaunch::LaunchP4VcLikeReporting(threads, AnnotateAnalysisConfig(), "", "", true, "//depot/a.cpp", 3, "12",
                                           [&status](const std::string& text) { status = text; });
    };
    click();
    REQUIRE(threads.tasks.size() == 1u);
    CHECK(threads.posts.empty()); // nothing was tried on the UI thread

    threads.tasks[0](); // there is no P4V start on this platform, so it fails
    CHECK(status.empty());
    CHECK(toasts.History().empty());
    REQUIRE(threads.posts.size() == 1u);
    threads.posts[0]();
    CHECK(status == "Error: Opening P4V from here only works on Windows.");
    REQUIRE(toasts.History().size() == 1u);
    CHECK(toasts.History()[0].Message == "Opening P4V from here only works on Windows.");

    threads.refuse = true;
    status.clear();
    click();
    CHECK(status.compare(0, 7, "Error: ") == 0);
    CHECK(toasts.History().size() == 2u);
    toasts.DismissAllLive();
    toasts.ClearHistory();
}
