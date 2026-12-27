// lua_approve_click.test.cpp — what "Approve and run" in the Scripting window does in each state the editor can be in
// when it is clicked: it runs only the version the editor shows (#2901). The approval rules behind it are bucket A
// (LuaScriptLibraryService.test.cpp); only the real window decides whether the click is sent, and with which version.

#if defined(SMATCHET_BUILD_UI_TESTS) && defined(SMATCHET_WITH_LUA_AUTOMATION)

#include "AppController.h"
#include "LuaScriptConsent.h"
#include "SmatchetDefaults.h"
#include "SmatchetUiSession.h"

#include "imgui.h"
#include "imgui_internal.h"
#include "imgui_te_context.h"
#include "imgui_te_engine.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <thread>
#include <vector>

AppController* SmatchetActiveUiTestAppController();

namespace {

// A fixed name, so the next run removes what a killed run left behind.
constexpr const char* kScript = "smatchet_ui_test_approve_click.lua";
#if defined(_WIN32)
constexpr const char* kScriptOtherCase = "SMATCHET_UI_TEST_APPROVE_CLICK.lua"; // the same file here
#endif
// Each version registers a ticket action with its own name: scripts run in separate sandboxes, so a global would not
// show.
constexpr const char* kVersionA = "ui.register_ticket_action('approve_click_A', 'none')\n";
constexpr const char* kVersionB = "ui.register_ticket_action('approve_click_B', 'none')\n";
constexpr const char* kVersionC = "ui.register_ticket_action('approve_click_C', 'none')\n";
// Not UTF-8: the editor shows the last byte as an escape.
constexpr const char* kVersionNotText = "ui.register_ticket_action('approve_click_A', 'none') -- caf\xE9";
constexpr const char* kActionA = "approve_click_A";
constexpr const char* kActionB = "approve_click_B";
constexpr const char* kActionC = "approve_click_C";

// Wall clock, not frames: a worker reads the file and writes the config while the run is not frame-limited.
template <typename Pred> bool YieldUntil(ImGuiTestContext* ctx, Pred pred) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (std::chrono::steady_clock::now() < deadline) {
        ctx->Yield();
        if (pred()) {
            return true;
        }
    }
    return false;
}

/// The rig writes to the profile's config, so it runs only in the throwaway profile the drivers set up.
bool CanRun() {
#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4996) // getenv: cross-platform — _dupenv_s is MSVC-only
#endif
    const char* profile = std::getenv("SMATCHET_USER_DATA");
#ifdef _MSC_VER
#pragma warning(pop)
#endif
    return profile != nullptr && profile[0] != '\0' && SmatchetActiveUiTestAppController() != nullptr;
}

ImGuiWindow* EditorWindow() {
    for (ImGuiWindow* w : GImGui->Windows) {
        if (w->Active && std::strstr(w->Name, "##lua_text_editor") != nullptr) {
            return w;
        }
    }
    return nullptr;
}

/// The Scripting window open on Automation.lua, with a script no approval covers. Puts everything back at the end.
class ApproveClickRig {
  public:
    explicit ApproveClickRig(ImGuiTestContext* ctx)
        : ctx_(ctx), app_(*SmatchetActiveUiTestAppController()), path_(app_.ResolveLuaScriptPath(kScript)),
          others_(app_.PendingLuaScriptApprovals()), windowWasOpen_(g_ui.showLuaAutomationWindow),
          error_(g_ui.gridEditError) {
        const char* clip = ImGui::GetClipboardText();
        clipboard_ = clip != nullptr ? clip : "";
        Reset(); // a run that was killed can leave the file or its approval behind
        // One row, so the button's wildcard ref has one match.
        for (const std::string& name : others_) {
            app_.ClearPendingLuaScriptApproval(name);
        }
        g_ui.showLuaAutomationWindow = true;
        ready_ = YieldUntil(ctx_, [] {
            g_ui.requestLuaAutomationFocus = true;
            return EditorWindow() != nullptr;
        });
        ctx_->Yield(5);
        ctx_->SetRef("Scripting");
        if (ready_) {
            DropLeftoverEdits();
        }
    }
    ~ApproveClickRig() {
        if (ready_ && !ctx_->IsError()) {
            Pick("Automation.lua");
            ctx_->Yield(5);
        }
        Reset();
        for (const std::string& name : others_) {
            app_.NotePendingLuaScriptApproval(name);
        }
        ImGui::SetClipboardText(clipboard_.c_str());
        g_ui.gridEditError = error_;
        g_ui.showLuaAutomationWindow = windowWasOpen_;
        ctx_->Yield(2);
    }
    ApproveClickRig(const ApproveClickRig&) = delete;
    ApproveClickRig& operator=(const ApproveClickRig&) = delete;

    bool Ready() const { return ready_ && !path_.empty(); }

    bool Write(const std::string& bytes) const {
        std::ofstream out(path_, std::ios::binary | std::ios::trunc);
        out << bytes;
        return out.good();
    }
    std::string Read() const {
        /* PILLAR2_WORKER_ONLY */ // est-latency: 1ms - test harness (TestFunc coroutine), not the product UI thread
        std::ifstream in(path_, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    }
    void Delete() const { std::remove(path_.c_str()); }

    /// Writes `bytes` and loads the setup script, so the approval check holds that version back.
    bool HoldBack(const std::string& bytes, const char* name = kScript) const {
        return Write(bytes) && HoldBackFile(name);
    }
    /// The same for the bytes the file holds now.
    bool HoldBackFile(const char* name = kScript) const {
        app_.RunLuaSetupScript(name);
        return IsPending(name);
    }
    bool IsPending(const char* name = kScript) const {
        const std::vector<std::string> pending = app_.PendingLuaScriptApprovals();
        return std::find(pending.begin(), pending.end(), name) != pending.end();
    }
    bool IsApproved() const {
        const std::vector<std::string> approved = app_.ListApprovedLuaScriptPaths();
        return std::find(approved.begin(), approved.end(), path_) != approved.end();
    }
    bool Ran(const char* action) const {
        const std::vector<std::string> names = app_.GetLuaTicketActionNames();
        return std::find(names.begin(), names.end(), action) != names.end();
    }
    bool WaitRan(const char* action) const {
        return YieldUntil(ctx_, [&] { return Ran(action); });
    }

    /// The file list rescans at most every 0.35 s.
    void WaitForRescan() const { ctx_->SleepNoSkip(0.5f, 0.05f); }

    /// Deletes the picked script and waits until the list has moved on: one rescan clears the selection and the next
    /// one selects the first script in the list. The wait covers both, so the click never lands between them.
    void DeletePicked() const {
        Delete();
        ctx_->SleepNoSkip(1.0f, 0.05f);
    }

    void OpenFileList() const {
        // BeginCombo does not report its label to the test engine, so a wildcard ref cannot find it: hash the path
        // from the editor's parent window (##lua_script_pane) down to the combo.
        const ImGuiWindow* editor = EditorWindow();
        IM_CHECK(editor != nullptr);
        const ImGuiID tabs = ImHashStr("##lua_main_tabs", 0, editor->ParentWindow->ID);
        ctx_->ItemClick(ImHashStr("##script_pick", 0, ImHashStr("Scripts", 0, tabs)));
    }
    void Pick(const char* name) const {
        OpenFileList();
        ctx_->ItemClick((std::string("//$FOCUSED/") + name).c_str());
    }
    /// Loads the script again after the list moved on, so the editor text belongs to the picked script.
    void PickAgain(const char* text) const {
        WaitForRescan();
        Pick(kScript);
        IM_CHECK(EditorShows(text));
    }
    void ClickApprove() const { ctx_->ItemClick("**/Approve and run"); }
    /// Clicks, and waits for the approve worker to refuse: the row comes back, and nothing ran. A click the window
    /// blocks itself leaves a message in gridEditError; the worker reports in the window's own error panel.
    bool ClickIsRefusedByWorker() const {
        g_ui.gridEditError.clear();
        ClickApprove();
        ctx_->Yield(2); // the click was handled
        return YieldUntil(ctx_, [&] { return IsPending(); }) && g_ui.gridEditError.empty() && !Ran(kActionA) &&
               !Ran(kActionB);
    }

    /// Approves `shown` as the editor's version and holds `newer` back before the approved run starts. No Yield in
    /// between: the run waits for the next frame.
    bool ApproveThenHoldBack(const char* shown, const char* newer) const {
        smatchet::lua_consent::EditorScriptVersion version;
        version.Source = smatchet::lua_consent::EditorScriptVersion::Kind::LoadedFile;
        version.ScriptName = kScript;
        version.Sha256 = smatchet::lua_consent::FingerprintLuaScript(shown);
        app_.ApproveAndRunLuaSetupScriptAsync(kScript, version);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (!IsApproved()) {
            if (std::chrono::steady_clock::now() > deadline) {
                return false;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        (void)HoldBack(newer); // its row stays hidden until the approve is done
        return true;
    }

    /// The editor belongs to the plugin, so read it as a user would: focus it, select all, copy.
    std::string EditorText() const {
        const ImGuiWindow* editor = EditorWindow();
        if (editor == nullptr) {
            return std::string();
        }
        // The approval rows can push the editor below the visible pane, and only text on screen can be approved. Scroll
        // back after: a "**/" ref finds only what is in view.
        ImGuiWindow* const pane = editor->ParentWindow;
        const float scrollY = pane->Scroll.y;
        ImGui::SetScrollY(pane, pane->ScrollMax.y);
        ctx_->Yield(2);
        ctx_->WindowFocus(editor->ID);
        ImGui::SetClipboardText("");
        ctx_->KeyPress(ImGuiMod_Ctrl | ImGuiKey_A);
        ctx_->KeyPress(ImGuiMod_Ctrl | ImGuiKey_C);
        ImGui::SetScrollY(pane, scrollY);
        ctx_->Yield(2);
        const char* clip = ImGui::GetClipboardText();
        return clip != nullptr ? clip : "";
    }
    bool EditorShows(const char* text) const {
        return YieldUntil(ctx_, [&] { return EditorText().find(text) != std::string::npos; });
    }
    /// Replaces the text; the editor must be focused, as EditorShows leaves it. Selects the text again: when a load
    /// landed between the two keys of EditorText, nothing is selected and Copy took the caret's line.
    void Paste(const char* text) const {
        ImGui::SetClipboardText(text);
        ctx_->KeyPress(ImGuiMod_Ctrl | ImGuiKey_A);
        ctx_->KeyPress(ImGuiMod_Ctrl | ImGuiKey_V);
    }

  private:
    /// A case that failed can leave its edits or an open popup behind: the test engine ignores clicks once a check has
    /// failed, so its own cleanup could not remove them.
    void DropLeftoverEdits() const {
        ctx_->PopupCloseAll();
        Pick("Automation.lua");
        ctx_->Yield(5);
        if (GImGui->OpenPopupStack.Size > 0) { // it asks what to do with the unsaved edits
            ctx_->ItemClick("//$FOCUSED/Discard");
            ctx_->Yield(5);
        }
        // Picking the script that is already selected does nothing, so drop the edits there too.
        ctx_->ItemClick("**/Reload from disk");
        ctx_->Yield(5);
    }
    /// Waits for an approve that is still in progress: it could put its row back after the cleanup. Its row stays
    /// hidden until then, and its run removes the row, so add the row until it shows.
    void WaitForApprove(const char* name) const {
        IM_CHECK_NO_RET(YieldUntil(ctx_, [&] {
            app_.NotePendingLuaScriptApproval(name);
            return IsPending(name);
        }));
    }
    void Reset() const {
        WaitForApprove(kScript);
#if defined(_WIN32)
        WaitForApprove(kScriptOtherCase);
#endif
        Delete();
        app_.ClearPendingLuaScriptApproval(kScript);
        (void)app_.RevokeLuaScript(kScript);
#if defined(_WIN32)
        app_.ClearPendingLuaScriptApproval(kScriptOtherCase);
        (void)app_.RevokeLuaScript(kScriptOtherCase);
#endif
        std::string err;
        std::string summary;
        // An empty callback unregisters the action.
        IM_CHECK_NO_RET(app_.ExecuteLuaConsoleSnippet("ui.register_ticket_action('approve_click_A', '') "
                                                      "ui.register_ticket_action('approve_click_B', '') "
                                                      "ui.register_ticket_action('approve_click_C', '')",
                                                      err, summary));
    }

    ImGuiTestContext* ctx_;
    AppController& app_;
    std::string path_;
    std::vector<std::string> others_;
    std::string clipboard_;
    bool windowWasOpen_;
    std::string error_;
    bool ready_ = false;
};

// Another script is open in the editor.
void NotOpen(ImGuiTestContext* ctx) {
    IM_CHECK(CanRun());
    const ApproveClickRig rig(ctx);
    IM_CHECK(rig.Ready());
    rig.Pick("Automation.lua");
    IM_CHECK(rig.HoldBack(kVersionA));
    // An earlier case in this process may have loaded another version, which would block this click.
    SmatchetActiveUiTestAppController()->NoteLuaScriptVersionInEditor(
        kScript, smatchet::lua_consent::FingerprintLuaScript(kVersionA));
    ctx->Yield(2);

    rig.ClickApprove();
    IM_CHECK(rig.WaitRan(kActionA));
}

void LoadedUnchanged(ImGuiTestContext* ctx) {
    IM_CHECK(CanRun());
    const ApproveClickRig rig(ctx);
    IM_CHECK(rig.Ready());
    IM_CHECK(rig.HoldBack(kVersionA));
    rig.WaitForRescan();
    rig.Pick(kScript);
    IM_CHECK(rig.EditorShows(kActionA));

    rig.ClickApprove();
    IM_CHECK(rig.WaitRan(kActionA));
}

// The file changed after the editor loaded it, and the new version was held back.
void FileChangedAfterLoad(ImGuiTestContext* ctx) {
    IM_CHECK(CanRun());
    const ApproveClickRig rig(ctx);
    IM_CHECK(rig.Ready());
    IM_CHECK(rig.HoldBack(kVersionA));
    rig.WaitForRescan();
    rig.Pick(kScript);
    IM_CHECK(rig.EditorShows(kActionA));
    IM_CHECK(rig.HoldBack(kVersionB));

    IM_CHECK(rig.ClickIsRefusedByWorker()); // the held-back version is not the one on screen
}

// The script is picked, but its file could not be loaded: the editor is blank.
void ReadFailed(ImGuiTestContext* ctx) {
    IM_CHECK(CanRun());
    const ApproveClickRig rig(ctx);
    IM_CHECK(rig.Ready());
    IM_CHECK(rig.HoldBack(kVersionA));
    IM_CHECK(rig.Write(std::string(8u * 1024u * 1024u + 1u, ' '))); // one byte over the editor's limit
    rig.WaitForRescan();
    g_ui.gridEditError.clear();
    rig.Pick(kScript);
    IM_CHECK(YieldUntil(ctx, [] { return g_ui.gridEditError.find("too large") != std::string::npos; }));
    IM_CHECK(rig.Write(kVersionA));

    rig.ClickApprove();
    ctx->Yield(2);
    IM_CHECK(rig.IsPending()); // the click was not sent
    IM_CHECK(g_ui.gridEditError.find("could not be read") != std::string::npos);
}

// The script is picked and its read has not landed: the editor is blank.
void StillLoading(ImGuiTestContext* ctx) {
    IM_CHECK(CanRun());
    const ApproveClickRig rig(ctx);
    IM_CHECK(rig.Ready());
    IM_CHECK(rig.HoldBack(kVersionA));
    rig.WaitForRescan();
    const ImGuiID approve = ctx->ItemInfo("**/Approve and run").ID;
    const ImGuiID reload = ctx->ItemInfo("**/Reload from disk").ID;
    IM_CHECK(approve != 0 && reload != 0);

    // One frame picks the script and presses Reload. The second read queues behind the first and starts when that one
    // lands, so whatever the disk does, a read is in progress on the next frame, where Approve is pressed.
    rig.OpenFileList();
    g_ui.gridEditError = "not reloaded"; // Reload clears it, picking a script does not
    ctx->MouseMove((std::string("//$FOCUSED/") + kScript).c_str());
    ctx->MouseDown();
    ImGui::ActivateItemByID(reload);
    ctx->MouseUp();
    ImGui::ActivateItemByID(approve);
    ctx->Yield();
    IM_CHECK(rig.IsPending()); // that frame did not send the click
    IM_CHECK(g_ui.gridEditError.find("is still loading") != std::string::npos);
    IM_CHECK(rig.EditorShows(kActionA)); // the script was picked: its text landed
}

void UnsavedEdits(ImGuiTestContext* ctx) {
    IM_CHECK(CanRun());
    const ApproveClickRig rig(ctx);
    IM_CHECK(rig.Ready());
    IM_CHECK(rig.HoldBack(kVersionA));
    rig.WaitForRescan();
    rig.Pick(kScript);
    IM_CHECK(rig.EditorShows(kActionA));
    rig.Paste("-- edited");

    rig.ClickApprove();
    ctx->Yield(2);
    IM_CHECK(rig.IsPending()); // the click was not sent
    IM_CHECK(g_ui.gridEditError.find("has unsaved edits") != std::string::npos);

    ctx->ItemClick("**/Reload from disk"); // drops the edits
    IM_CHECK(rig.EditorShows(kActionA));
}

// The picked file disappears, so the list selects another script, but the deleted one's text stays on screen.
void NoLongerPicked(ImGuiTestContext* ctx) {
    IM_CHECK(CanRun());
    const ApproveClickRig rig(ctx);
    IM_CHECK(rig.Ready());
    IM_CHECK(rig.HoldBack(kVersionA));
    rig.WaitForRescan();
    rig.Pick(kScript);
    IM_CHECK(rig.EditorShows(kActionA));
    rig.DeletePicked();
    IM_CHECK(rig.HoldBack(kVersionB));
    IM_CHECK(rig.EditorShows(kActionA));

    IM_CHECK(rig.ClickIsRefusedByWorker()); // the held-back version is not the one on screen
    rig.PickAgain(kActionB);
}

void UnsavedEditsNoLongerPicked(ImGuiTestContext* ctx) {
    IM_CHECK(CanRun());
    const ApproveClickRig rig(ctx);
    IM_CHECK(rig.Ready());
    IM_CHECK(rig.HoldBack(kVersionA));
    rig.WaitForRescan();
    rig.Pick(kScript);
    IM_CHECK(rig.EditorShows(kActionA));
    rig.Paste("-- edited");
    rig.DeletePicked();
    IM_CHECK(rig.Write(kVersionA));
    IM_CHECK(rig.EditorShows("-- edited"));

    rig.ClickApprove();
    ctx->Yield(2);
    IM_CHECK(rig.IsPending()); // the click was not sent: the edits are still on screen
    IM_CHECK(g_ui.gridEditError.find("has unsaved edits") != std::string::npos);

    // Put the loaded text back, so picking a script does not ask about unsaved edits.
    IM_CHECK(rig.EditorShows("-- edited"));
    rig.Paste(kVersionA);
    rig.PickAgain(kActionA);
}

#if defined(_WIN32)
// The pending row and the file list spell the same file differently.
void UnsavedEditsOtherCase(ImGuiTestContext* ctx) {
    IM_CHECK(CanRun());
    const ApproveClickRig rig(ctx);
    IM_CHECK(rig.Ready());
    IM_CHECK(rig.HoldBack(kVersionA, kScriptOtherCase));
    rig.WaitForRescan();
    rig.Pick(kScript);
    IM_CHECK(rig.EditorShows(kActionA));
    rig.Paste("-- edited");
    IM_CHECK(rig.EditorShows("-- edited"));

    rig.ClickApprove();
    ctx->Yield(2);
    IM_CHECK(rig.IsPending(kScriptOtherCase)); // the click was not sent: names compare without case
    IM_CHECK(g_ui.gridEditError.find("has unsaved edits") != std::string::npos);

    ctx->ItemClick("**/Reload from disk"); // drops the edits
    IM_CHECK(rig.EditorShows(kActionA));
}
#endif

void AfterSave(ImGuiTestContext* ctx) {
    IM_CHECK(CanRun());
    const ApproveClickRig rig(ctx);
    IM_CHECK(rig.Ready());
    IM_CHECK(rig.HoldBack(kVersionA));
    rig.WaitForRescan();
    rig.Pick(kScript);
    IM_CHECK(rig.EditorShows(kActionA));
    rig.Paste(kVersionB);
    ctx->ItemClick("**/Save");

    // The held-back version is still A, but the editor shows the text it saved: one click approves that.
    rig.ClickApprove();
    IM_CHECK(rig.WaitRan(kActionB));
    IM_CHECK(!rig.Ran(kActionA));
}

// Lua ends a line at a lone '\r', so the editor shows a line break there.
void CarriageReturns(ImGuiTestContext* ctx) {
    IM_CHECK(CanRun());
    const ApproveClickRig rig(ctx);
    IM_CHECK(rig.Ready());
    IM_CHECK(rig.Write("-- one\r-- two\r\n-- three\n"));
    rig.WaitForRescan();
    rig.Pick(kScript);
    IM_CHECK(rig.EditorShows("-- one\n-- two\n-- three"));
}

// The whole flow: refused until Reload shows the new version, then approved; the user's own Save needs no Reload.
void OnlyTheVersionTheEditorShows(ImGuiTestContext* ctx) {
    IM_CHECK(CanRun());
    const ApproveClickRig rig(ctx);
    IM_CHECK(rig.Ready());
    // Raw bytes the editor does not keep: the fingerprint must come from the file, not from the text on screen.
    IM_CHECK(rig.HoldBack("-- note\rui.register_ticket_action('approve_click_A', 'none')\r\n"));
    rig.WaitForRescan();
    rig.Pick(kScript);
    IM_CHECK(rig.EditorShows("-- note\nui.register_ticket_action('approve_click_A'"));

    // Another program writes B and the hooks reload: B is the version held back, the editor still shows A.
    IM_CHECK(rig.HoldBack("ui.register_ticket_action('approve_click_B', 'none')\r\n"));
    for (int click = 0; click < 2; ++click) {
        IM_CHECK(rig.ClickIsRefusedByWorker());
        IM_CHECK(!rig.IsApproved());
        ctx->Yield(2); // the row is back on screen
    }

    ctx->ItemClick("**/Reload from disk");
    IM_CHECK(rig.EditorShows(kActionB));
    rig.ClickApprove();
    IM_CHECK(rig.WaitRan(kActionB));
    IM_CHECK(rig.IsApproved());
    IM_CHECK(!rig.IsPending());

    IM_CHECK(rig.EditorShows(kActionB));
    rig.Paste(kVersionC);
    ctx->ItemClick("**/Save");
    IM_CHECK(rig.HoldBackFile());
    ctx->Yield(2);
    rig.ClickApprove();
    IM_CHECK(rig.WaitRan(kActionC));
}

// The hooks reload while an approve is finishing: the version held back then still needs its own row.
void NewerVersionHeldBackMeanwhile(ImGuiTestContext* ctx) {
    IM_CHECK(CanRun());
    const ApproveClickRig rig(ctx);
    IM_CHECK(rig.Ready());
    IM_CHECK(rig.HoldBack(kVersionA));
    IM_CHECK(rig.ApproveThenHoldBack(kVersionA, kVersionB));
    IM_CHECK(rig.WaitRan(kActionA));
    IM_CHECK(!rig.Ran(kActionB));
    IM_CHECK(YieldUntil(ctx, [&] { return rig.IsPending(); }));
}

// The same when that version is the one held back at the click: the editor approved another.
void SameVersionHeldBackAgainMeanwhile(ImGuiTestContext* ctx) {
    IM_CHECK(CanRun());
    const ApproveClickRig rig(ctx);
    IM_CHECK(rig.Ready());
    IM_CHECK(rig.HoldBack(kVersionA));
    IM_CHECK(rig.Write(kVersionB));
    IM_CHECK(rig.ApproveThenHoldBack(kVersionB, kVersionA));
    IM_CHECK(rig.WaitRan(kActionB));
    IM_CHECK(!rig.Ran(kActionA));
    IM_CHECK(YieldUntil(ctx, [&] { return rig.IsPending(); }));
}

// Text that is not the file's own bytes can be reviewed and approved, but not edited, saved or run from the editor.
void EscapedText(ImGuiTestContext* ctx) {
    IM_CHECK(CanRun());
    const ApproveClickRig rig(ctx);
    IM_CHECK(rig.Ready());
    IM_CHECK(rig.HoldBack(kVersionNotText));
    rig.WaitForRescan();
    rig.Pick(kScript);
    IM_CHECK(rig.EditorShows("-- caf\\xE9"));

    g_ui.gridEditError.clear();
    ctx->ItemClick("**/Save");
    ctx->Yield(2);
    IM_CHECK(g_ui.gridEditError.find("cannot be saved") != std::string::npos);
    IM_CHECK(rig.EditorShows("-- caf\\xE9"));
    rig.Paste(kVersionB);
    IM_CHECK(rig.EditorShows("-- caf\\xE9")); // read-only

    ctx->ItemUncheck("**/Background");
    ctx->KeyPress(ImGuiKey_F5);
    ctx->Yield(2);
    IM_CHECK(g_ui.gridEditError.find("Tick Background") != std::string::npos);
    IM_CHECK(rig.Read() == kVersionNotText);
    IM_CHECK(!rig.Ran(kActionA) && !rig.Ran(kActionB));

    rig.ClickApprove();
    IM_CHECK(rig.WaitRan(kActionA));

    // The same file as plain text can be edited and saved again.
    IM_CHECK(rig.Write(kVersionC));
    ctx->ItemClick("**/Reload from disk");
    IM_CHECK(rig.EditorShows(kActionC));
    rig.Paste(kVersionB);
    ctx->ItemClick("**/Save");
    ctx->Yield(2);
    IM_CHECK(rig.Read().find(kActionB) != std::string::npos);
}

// Once the editor has loaded B, the version held back before it is no longer one click away.
void OtherVersionReviewed(ImGuiTestContext* ctx) {
    IM_CHECK(CanRun());
    const ApproveClickRig rig(ctx);
    IM_CHECK(rig.Ready());
    IM_CHECK(rig.HoldBack(kVersionA));
    IM_CHECK(rig.Write(kVersionB));
    rig.WaitForRescan();
    rig.Pick(kScript);
    IM_CHECK(rig.EditorShows(kActionB));
    rig.Pick("Automation.lua");
    ctx->Yield(5);
    IM_CHECK(rig.Write(kVersionA));
    for (int click = 0; click < 2; ++click) {
        IM_CHECK(rig.ClickIsRefusedByWorker());
        IM_CHECK(!rig.IsApproved());
        ctx->Yield(2); // the row is back on screen
    }
}

/// Rows that fill the pane and push the editor out of view; removed also when a check fails.
class FillerRows {
  public:
    explicit FillerRows(AppController& app) : app_(app) {
        for (int i = 0; i < 40; ++i) {
            names_.push_back("smatchet_ui_test_fill_" + std::to_string(i) + ".lua");
            app_.NotePendingLuaScriptApproval(names_.back());
        }
    }
    ~FillerRows() { Remove(); }
    FillerRows(const FillerRows&) = delete;
    FillerRows& operator=(const FillerRows&) = delete;
    void Remove() const {
        for (const std::string& name : names_) {
            app_.ClearPendingLuaScriptApproval(name);
        }
    }

  private:
    AppController& app_;
    std::vector<std::string> names_;
};

/// Scrolls until the row with the file list and Reload is the last thing in view; true when the editor is below it.
bool ShowFileRowOnly(ImGuiTestContext* ctx, ImGuiID reload) {
    ImGuiWindow* const pane = EditorWindow()->ParentWindow;
    const float reloadBottom = ctx->ItemInfo(reload).RectFull.Max.y;
    ImGui::SetScrollY(pane, pane->Scroll.y + reloadBottom + 4.0f - pane->InnerClipRect.Max.y);
    ctx->Yield(2);
    return EditorWindow()->Pos.y > pane->InnerClipRect.Max.y;
}

// A version that loaded while the pane clipped the editor away was not reviewed.
void EditorOutOfView(ImGuiTestContext* ctx) {
    IM_CHECK(CanRun());
    const ApproveClickRig rig(ctx);
    IM_CHECK(rig.Ready());
    IM_CHECK(rig.HoldBack(kVersionA));
    rig.WaitForRescan();
    rig.Pick(kScript);
    IM_CHECK(rig.EditorShows(kActionA));
    IM_CHECK(rig.Write(kVersionB));

    // By ID from here on: the rows push both buttons out of view, where a "**/" ref cannot find them.
    const ImGuiID approve = ctx->ItemInfo("**/Approve and run").ID;
    const ImGuiID reload = ctx->ItemInfo("**/Reload from disk").ID;
    IM_CHECK(approve != 0 && reload != 0);
    const FillerRows rows(*SmatchetActiveUiTestAppController());
    ctx->Yield(2);
    ImGuiWindow* const pane = EditorWindow()->ParentWindow;
    IM_CHECK(ShowFileRowOnly(ctx, reload));
    g_ui.gridEditSuccess.clear();
    ctx->ItemClick(reload);
    IM_CHECK(YieldUntil(ctx, [] { return !g_ui.gridEditSuccess.empty(); }));
    IM_CHECK(EditorWindow()->Pos.y > pane->InnerClipRect.Max.y);

    g_ui.gridEditError.clear();
    ctx->ItemClick(approve);
    ctx->Yield(2);
    IM_CHECK(g_ui.gridEditError.find("not on screen") != std::string::npos);
    IM_CHECK(!rig.IsApproved());

    // Moving to another script does not turn the unseen version into a reviewed one.
    IM_CHECK(rig.HoldBackFile());
    IM_CHECK(ShowFileRowOnly(ctx, reload));
    rig.Pick("Automation.lua");
    ctx->Yield(5);
    rows.Remove();
    ImGui::SetScrollY(pane, 0.0f); // the button in view, for the "**/" ref
    ctx->Yield(2);
    for (int click = 0; click < 2; ++click) {
        IM_CHECK(rig.ClickIsRefusedByWorker());
        IM_CHECK(!rig.IsApproved());
        ctx->Yield(2); // the row is back on screen
    }

    rig.Pick(kScript);
    IM_CHECK(rig.EditorShows(kActionB));
    ctx->ItemClick(approve);
    IM_CHECK(rig.WaitRan(kActionB));
}

// Text pasted and saved while the pane clips the editor away was not on screen either.
void EditedOutOfView(ImGuiTestContext* ctx) {
    IM_CHECK(CanRun());
    const ApproveClickRig rig(ctx);
    IM_CHECK(rig.Ready());
    IM_CHECK(rig.HoldBack(kVersionA));
    rig.WaitForRescan();
    rig.Pick(kScript);
    IM_CHECK(rig.EditorShows(kActionA));

    const ImGuiID approve = ctx->ItemInfo("**/Approve and run").ID;
    const ImGuiID save = ctx->ItemInfo("**/Save").ID;
    IM_CHECK(approve != 0 && save != 0);
    const FillerRows rows(*SmatchetActiveUiTestAppController());
    ImGuiWindow* const pane = EditorWindow()->ParentWindow;
    ImGui::SetScrollY(pane, 0.0f);
    ctx->Yield(2);
    IM_CHECK(EditorWindow()->Pos.y > pane->InnerClipRect.Max.y);
    rig.Paste(kVersionB);
    ImGui::ActivateItemByID(save); // a click would scroll the editor into view
    IM_CHECK(YieldUntil(ctx, [&] { return rig.Read().find(kActionB) != std::string::npos; }));
    IM_CHECK(EditorWindow()->Pos.y > pane->InnerClipRect.Max.y);

    g_ui.gridEditError.clear();
    ctx->ItemClick(approve);
    ctx->Yield(2);
    IM_CHECK(g_ui.gridEditError.find("not on screen") != std::string::npos);
    IM_CHECK(!rig.IsApproved());

    rows.Remove();
    IM_CHECK(rig.EditorShows(kActionB));
    ctx->ItemClick(approve);
    IM_CHECK(rig.WaitRan(kActionB));
}

// The edits were on screen, the loaded version under them never was: discarding them does not make it a reviewed one.
void LoadedOutOfViewThenEdited(ImGuiTestContext* ctx) {
    IM_CHECK(CanRun());
    const ApproveClickRig rig(ctx);
    IM_CHECK(rig.Ready());
    IM_CHECK(rig.HoldBack(kVersionA));
    rig.WaitForRescan();
    rig.Pick(kScript);
    IM_CHECK(rig.EditorShows(kActionA));
    IM_CHECK(rig.Write(kVersionB));

    const ImGuiID reload = ctx->ItemInfo("**/Reload from disk").ID;
    IM_CHECK(reload != 0);
    ImGuiWindow* const pane = EditorWindow()->ParentWindow;
    {
        const FillerRows rows(*SmatchetActiveUiTestAppController());
        ctx->Yield(2);
        IM_CHECK(ShowFileRowOnly(ctx, reload));
        g_ui.gridEditSuccess.clear();
        ctx->ItemClick(reload);
        IM_CHECK(YieldUntil(ctx, [] { return !g_ui.gridEditSuccess.empty(); }));
        ctx->WindowFocus(EditorWindow()->ID);
        rig.Paste("-- mine");
        IM_CHECK(EditorWindow()->Pos.y > pane->InnerClipRect.Max.y);
    }
    ctx->Yield(2);
    IM_CHECK(rig.EditorShows("-- mine"));

    IM_CHECK(rig.HoldBackFile());
    ImGui::SetScrollY(pane, 0.0f);
    ctx->Yield(2);
    rig.Pick("Automation.lua");
    ctx->Yield(5);
    ctx->ItemClick("//$FOCUSED/Discard");
    ctx->Yield(5);
    IM_CHECK(rig.ClickIsRefusedByWorker());
    IM_CHECK(!rig.IsApproved());
}

// A row that goes away while a button is held must not turn the press into a click on another script's button.
void RowsMoveUnderHeldButton(ImGuiTestContext* ctx) {
    IM_CHECK(CanRun());
    const ApproveClickRig rig(ctx);
    IM_CHECK(rig.Ready());
    AppController& app = *SmatchetActiveUiTestAppController();
    // No such files: an approve that is sent fails, and its row comes back at the end of the list.
    const std::vector<std::string> rows = {"smatchet_ui_test_row_1.lua", "smatchet_ui_test_row_2.lua",
                                           "smatchet_ui_test_row_3.lua", "smatchet_ui_test_row_4.lua"};
    for (const std::string& name : rows) {
        app.NotePendingLuaScriptApproval(name);
    }
    ctx->Yield(2);
    ctx->MouseMove("**/smatchet_ui_test_row_2.lua/Approve and run");
    ctx->MouseDown();
    app.ClearPendingLuaScriptApproval(rows[0]); // the third row's button is now under the mouse
    ctx->Yield(2);
    ctx->MouseUp();
    ctx->SleepNoSkip(0.5f, 0.05f);
    IM_CHECK_NO_RET(app.PendingLuaScriptApprovals() == std::vector<std::string>({rows[1], rows[2], rows[3]}));

    ctx->ItemClick("**/smatchet_ui_test_row_3.lua/Approve and run"); // an ordinary click does reach its own script
    IM_CHECK_NO_RET(YieldUntil(
        ctx, [&] { return app.PendingLuaScriptApprovals() == std::vector<std::string>({rows[1], rows[3], rows[2]}); }));
    for (const std::string& name : rows) {
        app.ClearPendingLuaScriptApproval(name);
    }
}

// ImGui IDs ignore what comes before a "###", and a file name can hold one: each row still needs its own button.
void RowsWithSameIdSuffix(ImGuiTestContext* ctx) {
    IM_CHECK(CanRun());
    const ApproveClickRig rig(ctx);
    IM_CHECK(rig.Ready());
    AppController& app = *SmatchetActiveUiTestAppController();
    const std::vector<std::string> rows = {"smatchet_ui_test_a###same.lua", "smatchet_ui_test_b###same.lua"};
    for (const std::string& name : rows) {
        app.NotePendingLuaScriptApproval(name);
    }
    ctx->Yield(2);
    ImGuiTestItemList items;
    ctx->GatherItems(&items, EditorWindow()->ParentWindow->ID);
    int buttons = 0;
    for (const ImGuiTestItemInfo& item : items) { // one entry per ID
        buttons += std::strcmp(item.DebugLabel, "Approve and run") == 0 ? 1 : 0;
    }
    for (const std::string& name : rows) {
        app.ClearPendingLuaScriptApproval(name);
    }
    IM_CHECK_EQ(buttons, 2);
}

/// Scrolls the pane to its end; true when at least two lines of the editor are in view.
bool ShowEditor(ImGuiTestContext* ctx) {
    ImGuiWindow* const pane = EditorWindow()->ParentWindow;
    ImGui::SetScrollY(pane, pane->ScrollMax.y);
    ctx->Yield(2);
    return EditorWindow()->InnerClipRect.GetHeight() >= 2.0f * ImGui::GetTextLineHeightWithSpacing();
}

// The editor is in view, but only blank lines of the script are.
void OnlyBlankLinesInView(ImGuiTestContext* ctx) {
    IM_CHECK(CanRun());
    const ApproveClickRig rig(ctx);
    IM_CHECK(rig.Ready());
    IM_CHECK(rig.HoldBack(kVersionA));
    rig.WaitForRescan();
    rig.Pick(kScript);
    IM_CHECK(rig.EditorShows(kActionA));
    IM_CHECK(rig.Write(std::string(300, '\n') + kVersionB));
    const ImGuiID approve = ctx->ItemInfo("**/Approve and run").ID;
    IM_CHECK(approve != 0);
    g_ui.gridEditSuccess.clear();
    ctx->ItemClick("**/Reload from disk");
    IM_CHECK(YieldUntil(ctx, [] { return !g_ui.gridEditSuccess.empty(); }));

    IM_CHECK(ShowEditor(ctx));
    g_ui.gridEditError.clear();
    ctx->ItemClick(approve);
    ctx->Yield(2);
    IM_CHECK(g_ui.gridEditError.find("not on screen") != std::string::npos);
    IM_CHECK(!rig.IsApproved());

    IM_CHECK(ShowEditor(ctx));
    ImGui::SetScrollY(EditorWindow(), EditorWindow()->ScrollMax.y);
    ctx->Yield(2);
    ctx->ItemClick(approve);
    IM_CHECK(rig.WaitRan(kActionB));
}

/// Puts the font size back, also when a check fails.
class FontSizeGuard {
  public:
    FontSizeGuard() : before_(g_ui.cfg.FontSizePt) {}
    ~FontSizeGuard() { g_ui.cfg.FontSizePt = before_; }
    FontSizeGuard(const FontSizeGuard&) = delete;
    FontSizeGuard& operator=(const FontSizeGuard&) = delete;

  private:
    int before_;
};

// Approval rows fill the pane, so the editor has its minimum height: text must still fit at the largest font.
void EditorFitsTextAtLargestFont(ImGuiTestContext* ctx) {
    IM_CHECK(CanRun());
    const ApproveClickRig rig(ctx);
    IM_CHECK(rig.Ready());
    float textHeight = 0.0f;
    float editorHeight = 0.0f;
    {
        const FillerRows rows(*SmatchetActiveUiTestAppController());
        const FontSizeGuard font;
        g_ui.cfg.FontSizePt = SmatchetDefaults::kFontSizeMaxPt;
        ctx->Yield(3);
        textHeight = 2.0f * ImGui::GetTextLineHeightWithSpacing();
        editorHeight = EditorWindow()->Size.y;
    }
    ctx->Yield(3);                  // the usual layout again, for the rig's cleanup
    IM_CHECK_GT(textHeight, 60.0f); // the larger font was in use
    IM_CHECK_GE(editorHeight, textHeight + ImGui::GetStyle().ScrollbarSize - 1.0f);
}

/// A second script, removed also when a check fails.
class ExtraScript {
  public:
    ExtraScript(AppController& app, const char* name, const char* text) : path_(app.ResolveLuaScriptPath(name)) {
        std::ofstream out(path_, std::ios::binary | std::ios::trunc);
        out << text;
    }
    ~ExtraScript() { std::remove(path_.c_str()); }
    ExtraScript(const ExtraScript&) = delete;
    ExtraScript& operator=(const ExtraScript&) = delete;

  private:
    std::string path_;
};

// The list shows the whole name: ImGui would drop what follows "##".
void FileListShowsWholeName(ImGuiTestContext* ctx) {
    IM_CHECK(CanRun());
    const ApproveClickRig rig(ctx);
    IM_CHECK(rig.Ready());
    const ExtraScript script(*SmatchetActiveUiTestAppController(), "smatchet_ui_test_a.lua##b.lua", "-- whole name");
    rig.WaitForRescan();
    rig.Pick("smatchet_ui_test_a.lua#\\\\x23b.lua"); // the row's label: an item path needs "\\\\" for one backslash
    IM_CHECK(rig.EditorShows("-- whole name"));
}

// No second row for the version just approved, also when the editor loaded another one before the user's Save.
void ApprovedVersionHeldBackAgainMeanwhile(ImGuiTestContext* ctx) {
    IM_CHECK(CanRun());
    const ApproveClickRig rig(ctx);
    IM_CHECK(rig.Ready());
    AppController& app = *SmatchetActiveUiTestAppController();
    IM_CHECK(rig.HoldBack(kVersionB));
    app.NoteLuaScriptVersionInEditor(kScript, smatchet::lua_consent::FingerprintLuaScript(kVersionA));
    smatchet::lua_consent::EditorScriptVersion saved;
    saved.Source = smatchet::lua_consent::EditorScriptVersion::Kind::SavedText;
    saved.ScriptName = kScript;
    saved.SavedBytes = kVersionB;
    app.ApproveAndRunLuaSetupScriptAsync(kScript, saved);
    app.NotePendingLuaScriptApproval(kScript); // what a reload that holds it back does; hidden until the run
    IM_CHECK(rig.WaitRan(kActionB));
    ctx->Yield(2);
    IM_CHECK(!rig.IsPending());
}

void RegisterCase(ImGuiTestEngine* engine, const char* name, ImGuiTestTestFunc func) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "LuaConsole", name);
    t->TestFunc = func;
}

} // namespace

extern "C" void SmatchetRegisterLuaApproveClickTests(ImGuiTestEngine* engine) {
    RegisterCase(engine, "ApproveClick_NotOpen", NotOpen);
    RegisterCase(engine, "ApproveClick_LoadedUnchanged", LoadedUnchanged);
    RegisterCase(engine, "ApproveClick_FileChangedAfterLoad", FileChangedAfterLoad);
    RegisterCase(engine, "ApproveClick_ReadFailed", ReadFailed);
    RegisterCase(engine, "ApproveClick_StillLoading", StillLoading);
    RegisterCase(engine, "ApproveClick_UnsavedEdits", UnsavedEdits);
    RegisterCase(engine, "ApproveClick_NoLongerPicked", NoLongerPicked);
#if defined(_WIN32)
    RegisterCase(engine, "ApproveClick_UnsavedEditsOtherCase", UnsavedEditsOtherCase);
#endif
    RegisterCase(engine, "ApproveClick_UnsavedEditsNoLongerPicked", UnsavedEditsNoLongerPicked);
    RegisterCase(engine, "ApproveClick_AfterSave", AfterSave);
    RegisterCase(engine, "ApproveClick_NewerVersionHeldBackMeanwhile", NewerVersionHeldBackMeanwhile);
    RegisterCase(engine, "ApproveClick_SameVersionHeldBackAgainMeanwhile", SameVersionHeldBackAgainMeanwhile);
    RegisterCase(engine, "ApproveClick_ApprovedVersionHeldBackAgainMeanwhile", ApprovedVersionHeldBackAgainMeanwhile);
    RegisterCase(engine, "ApproveClick_OtherVersionReviewed", OtherVersionReviewed);
    RegisterCase(engine, "ApproveClick_RowsMoveUnderHeldButton", RowsMoveUnderHeldButton);
    RegisterCase(engine, "ApproveClick_RowsWithSameIdSuffix", RowsWithSameIdSuffix);
    RegisterCase(engine, "ApproveClick_OnlyBlankLinesInView", OnlyBlankLinesInView);
    RegisterCase(engine, "ApproveClick_EditorFitsTextAtLargestFont", EditorFitsTextAtLargestFont);
    RegisterCase(engine, "FileList_ShowsWholeName", FileListShowsWholeName);
    RegisterCase(engine, "EditorText_CarriageReturns", CarriageReturns);
    RegisterCase(engine, "EditorText_Escaped", EscapedText);
    RegisterCase(engine, "ApproveClick_EditorOutOfView", EditorOutOfView);
    RegisterCase(engine, "ApproveClick_EditedOutOfView", EditedOutOfView);
    RegisterCase(engine, "ApproveClick_LoadedOutOfViewThenEdited", LoadedOutOfViewThenEdited);
    RegisterCase(engine, "ApproveAndRun_OnlyTheVersionTheEditorShows", OnlyTheVersionTheEditorShows);
}

#endif // SMATCHET_BUILD_UI_TESTS && SMATCHET_WITH_LUA_AUTOMATION
