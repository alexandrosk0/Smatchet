#pragma once

// Presses the mouse on a toast. A toast from elsewhere (the background sync pushes some) can move it while the mouse
// is on its way or in the frame of the press, so aiming once can miss: these aim again, and tell whether it landed.

#include "Ui/SmatchetToast.h"

#include "imgui.h"
#include "imgui_internal.h"
#include "imgui_te_context.h"
#include "imgui_te_engine.h"

#include <cmath>
#include <string>

namespace toast_ui_test {

// Where on the item to press.
enum class ToastAim {
    Center,
    CloseCross // of the item "/body": the cross is drawn there and is no item of its own
};

// Starts a test with no toast on screen and takes the test's own toasts down at its end, also when a check returns
// early: they would cover what later tests click.
class ToastTestScope {
  public:
    explicit ToastTestScope(ImGuiTestContext* ctx) {
        SmatchetToastManager::Instance().DismissAllLive();
        ctx->Yield(2);
    }
    ~ToastTestScope() { SmatchetToastManager::Instance().DismissAllLive(); }
    ToastTestScope(const ToastTestScope&) = delete;
    ToastTestScope& operator=(const ToastTestScope&) = delete;
};

inline bool IsLiveToastWindow(const std::string& window) {
    const SmatchetToastManager& toasts = SmatchetToastManager::Instance();
    for (std::size_t i = 0; i < toasts.LiveCount(); ++i) {
        if (toasts.HitWindowName(i) == window) {
            return true;
        }
    }
    return false;
}

// The hit window of the newest toast. Right after a push that is the pushed one, and it keeps the name.
inline std::string NewestToastWindow() {
    SmatchetToastManager& toasts = SmatchetToastManager::Instance();
    return toasts.LiveCount() == 0 ? std::string() : toasts.HitWindowName(toasts.LiveCount() - 1);
}

// A point that a toast covers whenever one is on screen: the newest one is the lowest, ends 20 px above the end of the
// work area and is at least 28 px high (a title alone at the smallest font, 8). A toast that arrives later takes that
// place and moves the others up, so a point higher up can end in the 10 px between two. Not measured from the display:
// the status bar lies between its end and the work area's, and its height follows the font.
inline ImVec2 PointUnderNewestToast() {
    const ImGuiViewport* const viewport = ImGui::GetMainViewport();
    return ImVec2(viewport->WorkPos.x + viewport->WorkSize.x - 180.0f,
                  viewport->WorkPos.y + viewport->WorkSize.y - 36.0f);
}

// Ends the slide-in (0.25 s) of the toasts on screen in one long frame. Waiting it out gives toasts from elsewhere time
// to push the oldest one out at the live cap.
inline void FinishToastSlideIn(ImGuiTestContext* ctx) {
    float& fixedDelta = ctx->EngineIO->ConfigFixedDeltaTime;
    const float before = fixedDelta;
    fixedDelta = 0.25f;
    ctx->Yield(2);
    fixedDelta = before;
    ctx->Yield();
}

// Presses `item` ("/body" or "/**/undo") of the toast window `window` and leaves the button down. True when the press
// landed on that item, where it was aimed; false, with the button up, when it did not or the item is gone. A toast
// that moved, ended or is not under the mouse is tried again. One that is under it, stays and does not take the press
// is a fault of the app.
inline bool PressToast(ImGuiTestContext* ctx, const std::string& window, const char* item,
                       ToastAim aim = ToastAim::Center) {
    const std::string target = "//" + window + item;
    for (int attempt = 0; attempt < 10; ++attempt) {
        const ImGuiTestItemInfo info = ctx->ItemInfo(target.c_str(), ImGuiTestOpFlags_NoError);
        const ImGuiWindow* const hitWindow = ImGui::FindWindowByName(window.c_str());
        if (info.ID == 0 || hitWindow == nullptr) {
            return false;
        }
        const ImVec2 point = aim == ToastAim::Center ? info.RectFull.GetCenter()
                                                     : ImVec2(info.RectFull.Max.x - 14.0f, info.RectFull.Min.y + 14.0f);
        const ImVec2 windowPos = hitWindow->Pos;
        const auto inPlace = [&] {
            return std::fabs(hitWindow->Pos.x - windowPos.x) < 4.0f && std::fabs(hitWindow->Pos.y - windowPos.y) < 4.0f;
        };
        ctx->MouseMoveToPos(point);
        ctx->Yield();
        if (ImGui::GetHoveredID() != info.ID || !inPlace()) {
            continue;
        }
        ctx->MouseDown();
        if (ImGui::GetActiveID() == info.ID && inPlace()) {
            return true;
        }
        const bool ignored = inPlace() && IsLiveToastWindow(window);
        // Off the toast before the release, so that the release clicks nothing. What lies under a toast that moved,
        // such as a grid cell, still got the press.
        ctx->MouseMoveToPos(ImVec2(point.x - 400.0f, point.y));
        ctx->MouseUp();
        if (ignored) {
            ctx->LogError("The toast item '%s' did not take a press although it did not move", target.c_str());
            return false;
        }
    }
    return false;
}

// The hit window of the newest toast on screen that has an Undo button. A plain toast from elsewhere can be newer.
// Empty when there is none.
inline std::string NewestUndoToastWindow(ImGuiTestContext* ctx) {
    const SmatchetToastManager& toasts = SmatchetToastManager::Instance();
    for (std::size_t i = toasts.LiveCount(); i > 0; --i) {
        if (i > toasts.LiveCount()) {
            continue; // a toast ended while the last one was looked up
        }
        const std::string window = toasts.HitWindowName(i - 1);
        if (ctx->ItemInfo(("//" + window + "/**/undo").c_str(), ImGuiTestOpFlags_NoError).ID != 0) {
            return window;
        }
    }
    return std::string();
}

// Clicks `item` of that toast. False when there is none or it did not take the press.
inline bool ClickNewestUndoToast(ImGuiTestContext* ctx, const char* item) {
    const std::string window = NewestUndoToastWindow(ctx);
    if (window.empty() || !PressToast(ctx, window, item)) {
        return false;
    }
    ctx->MouseUp();
    return true;
}

} // namespace toast_ui_test
