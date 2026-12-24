#pragma once

#include "IPlugin.h"
#include "LuaAutocompletePure.h"
#include "LuaConsole.h"
#include "LuaConsolePlugin_detail.h"
#include "TextEditor.h"
#include <future>
#include <memory>
#include <string>
#include <vector>

class LuaConsolePlugin : public IPlugin {
  public:
    /// Drains an in-flight script read before the members go away. A std::async future's
    /// destructor already blocks until its task completes, so tearing the plugin down mid-read
    /// (hot-reload, shutdown) would stall the destroying thread with no explanation; draining
    /// here makes that wait explicit, bounded in reporting, and diagnosable via LOG_WARN.
    /// Detaching the task instead is not an option (`no-detach` is an absolute lint rule, and the
    /// task's result feeds members that are being destroyed).
    ~LuaConsolePlugin();

    const char* Id() const override { return "lua_console"; }
    void OnEarlyInit(AppController& app) override;
    void OnDraw(AppController& app) override;

  private:
    const std::shared_ptr<LuaConsole> console_ = std::make_shared<LuaConsole>();
    TextEditor luaEditor_;
    /// Suggestion popup (audit #105): open/close state, the rows drawn this frame, and whether the ImGui
    /// popup was up last frame (so a click elsewhere that closed it is not undone by reopening it).
    lua_console_ac::PopupState acState_;
    std::vector<std::string> acRows_;
    bool acPopupWasOpen_ = false;
    bool acScrollToSelected_ = false; ///< scroll the highlighted row into view on the next draw
    TextEditor::LanguageDefinition luaLangWithApi_;
    bool luaLangReady_ = false;

    std::vector<std::string> scriptList_;
    /// The folder scan (Pillar 2: a folder on a network share can take seconds). One at a time; a rescan asked for
    /// meanwhile starts when it lands.
    std::future<std::vector<std::string>> scriptScanFuture_;
    bool scriptScanInFlight_ = false;
    bool scriptScanQueued_ = false;
    /// Identity of the selected script (its list name/path). Source of truth for
    /// the selection so a background re-sort of `scriptList_` can never retarget
    /// a save at an unrelated file (DR11). The combo re-derives its display index
    /// from this name each frame via ResolveSelectedScriptIndex.
    std::string selectedScriptName_;
    /// Pending selection while the unsaved-switch modal is open. Tracked by name
    /// (not index) because a refresh can reorder the list before the user picks.
    std::string pendingScriptName_;
    std::string diskSnapshot_;
    /// Identity of the script whose content the editor buffer actually holds; empty whenever the
    /// buffer is the blank placeholder installed for an in-flight read. This is the buffer's
    /// PROVENANCE, distinct from `selectedScriptName_` (the user's current target): the two can
    /// diverge with no read in flight and no refusal latched — a result dropped by the
    /// name-mismatch bail in PollScriptLoad leaves the editor blank, and a later
    /// SyncSelectionToList auto-selects an unrelated script (#2042). StartScriptSync writes only
    /// when the two agree, so a buffer that never loaded can never be written over a real file.
    std::string editorContentName_;

    /// Payload of one off-thread script read (Pillar 2, Issue #1925). `name` is echoed back so
    /// the poll can drop a result whose selection moved while the read was in flight.
    struct ScriptLoadResult {
        std::string name;
        std::string content;
        /// Defaults to the SAFE status, not the stub one: a result that never came back from the
        /// worker must never look like "no file here, seed the placeholder". See
        /// LuaScriptReadStatus for why only NotFound may stub.
        LuaScriptReadStatus status = LuaScriptReadStatus::ReadFailed;
        std::string fingerprint; ///< of the bytes read; empty unless `status` is Ok
    };
    std::future<ScriptLoadResult> scriptLoadFuture_;
    /// A script read is running on the std::async worker. Also gates StartScriptSync: the editor
    /// is blank during the in-flight window, so a save would truncate the file on disk.
    bool scriptLoadInFlight_ = false;
    /// Selection made WHILE a read was in flight. Re-kicked from PollScriptLoad rather than
    /// re-assigning `scriptLoadFuture_` inline — move-assigning over a live std::async future
    /// blocks the render thread until the old task's shared state is released.
    std::string queuedLoadName_;
    /// Script name whose "Reload from disk" press is still waiting on its off-thread read; empty
    /// when no reload is outstanding. Held by NAME, not a bool: the read lands frames later, so
    /// the outcome banner must be reported by PollScriptLoad, and a selection change made in the
    /// meantime must not mislabel an unrelated load as the user's reload.
    std::string reloadNoticeName_;
    /// Non-empty when the editor is blank for a script that was NOT read successfully — refused
    /// (over the size cap), a worker throw, or a launch that never started. Gates StartScriptSync
    /// for the same reason `scriptLoadInFlight_` does: writing the blank buffer back would truncate
    /// a file that has real content. A string rather than a bool because the three causes need
    /// different guidance ("too large, use an external editor" vs "reopen it"), and a wrong message
    /// here points the user at the wrong remedy. Cleared on every fresh kick.
    std::string scriptLoadRefusedReason_;

    /// Fingerprint of the bytes the editor loaded or last wrote; empty when that script has no file yet. A Save or a
    /// Run compares the file with it, so a version written by another program is never lost.
    std::string loadedFingerprint_;
    /// The Save or Run whose file work is running. One at a time: the script controls are off meanwhile. The worker
    /// owns a copy of what it needs, so this member stays valid for PollScriptSync.
    ScriptSyncRequest syncRequest_;
    std::future<ScriptSyncResult> syncFuture_;
    bool syncInFlight_ = false;
    /// The Save or Run waiting for the "changed on disk" question; `OverwriteFingerprint` holds the version found.
    ScriptSyncRequest overwriteRequest_;
    bool openOverwriteDialog_ = false;

    /// Clamped height for `BeginChild` (script pane) this frame.
    float luaAutomationScriptPaneHeightPx_ = 0.f;
    /// User/persisted intent; not overwritten when early-frame `maxScriptH` is tiny (docked layout settling).
    float luaAutomationScriptPaneUserPx_ = 0.f;
    float scriptPaneHeightBeforeToolsTab_ = 0.f;
    bool onToolsTabLastFrame_ = false;
    /// Avoid ListLuaScriptFiles/directory_iterator every frame (Windows can fault under heavy enumeration).
    bool onScriptsTabLastFrame_ = false;
    /// ImGui::GetTime() when the last directory scan started; used to cap refresh rate if tab visibility flickers.
    double lastScriptListRefreshImGuiTime_ = -1.0e30;
    bool runInBackground_ = false;

    /// Lua window tab selection (Scripts=0, Tools=1). Previously `static int s_tabSel` in OnDraw —
    /// a file-static that would corrupt state across hot-reload or multiple plugin instances.
    int tabSel_ = 0;
    /// Set when the scripting editor tab needs focus on the next draw.
    bool pendingSelectScriptsTab_ = false;

    /// Frames left to keep polling for a scripts root that OnEarlyInit could not resolve (#2144).
    /// Zero means no retry is pending — either early init resolved, the retry already ran, or it
    /// gave up. Bounded so an install with no runtime asset directory at all costs a handful of
    /// cheap string checks rather than one every frame for the session.
    int earlyScriptLoadRetryFramesLeft_ = 0;

    void EnsureLuaLanguageDef();
    /// Starts a scan of the Scripts folder on a worker, at most every 0.35 s unless `forceRescan`.
    void RefreshScriptList(const AppController& app, bool forceRescan = false);
    /// Per-frame non-blocking poll of that scan.
    void PollScriptScan(const AppController& app);
    void ApplyScriptList(std::vector<std::string> found);
    /// Reconcile `selectedScriptName_` with the current `scriptList_`; the rules are in
    /// lua_console_detail::SelectionAfterScan. Never moves a save to an unrelated file (DR11).
    void SyncSelectionToList();
    /// Blank the editor and kick the selected script's read onto a worker (Pillar 2: no file I/O
    /// on the render thread). Returns false only for the synchronous validation failures (no
    /// selection / unresolvable path); a read error surfaces later via PollScriptLoad.
    bool StartLoadSelectedScriptIntoEditor(const AppController& app, std::string& outErr);
    /// Launch the worker for `name`. Assumes no read is already in flight.
    void KickScriptLoad(const AppController& app, const std::string& name);
    /// Per-frame non-blocking poll of `scriptLoadFuture_`; applies the text once ready. Called at
    /// the top of OnDraw, before the window-hidden early-out, so a read kicked from OnEarlyInit
    /// (or while the window was closed) still lands.
    void PollScriptLoad(const AppController& app);
    /// Second chance for the OnEarlyInit resolve when the scripts root was not configured yet
    /// (#2144). Runs from the top of OnDraw for a bounded number of frames after a failed early
    /// init, and does its work on the first frame the root becomes available: re-scan the script
    /// list and kick the editor read that early init could not start. No-op once the retry has
    /// fired, expired, or the editor already holds a script.
    void RetryEarlyScriptLoadIfNeeded(AppController& app);
    /// Starts bringing the selected script's file and the editor together, then does `request.Then`. False with
    /// `outErr` set when the editor text may not be written; true also when a Save or Run is already running, which
    /// ignores this one.
    bool StartScriptSync(const AppController& app, ScriptSyncRequest request, std::string& outErr);
    void PollScriptSync(AppController& app);
    /// Puts the synced state into the editor. False when the follow-up must not happen.
    bool ApplyScriptSync(ScriptSyncRequest& request, ScriptSyncResult& result);
    void FinishScriptSync(AppController& app, ScriptSyncRequest& request);
    void RunScriptHere(AppController& app, const ScriptSyncRequest& request);
    void SwitchToScript(const AppController& app, const std::string& name);
    void StartSyncOrReport(const AppController& app, ScriptFollowUp then);
    void DrawOverwriteDialog(const AppController& app);
    void DrawUnsavedSwitchDialog(const AppController& app);
    void ApplyErrorMarkersFromMessage(const std::string& errMsg);
    void ClearErrorMarkers();
    /// Draws the suggestion list under the caret (rows_ ranked by acRows_) and applies a clicked row.
    void DrawAutocompletePopup();
    /// Up/Down/Tab/Enter/Esc while the suggestion list is up; runs before the editor reads its keys.
    void HandleAutocompleteKeys();
    static int TryParseLuaErrorLine(const std::string& err);
    static bool IsHooksFile(const std::string& rel);

    /// Per-frame layout values shared across the OnDraw section helpers. Holds
    /// references to the owning AppController plus the split-pane height constants
    /// computed once at the top of the frame; never re-fetched per helper.
    struct DrawCtx {
        AppController& app;
        bool onToolsTab;
        float splitStackTotalH;
        float kSplitGrabH;
        float kMinLogH;
        float kMinScriptH;
        float kToolsLogH;
    };

    bool BeginLuaWindow(bool wantFocus);
    void UpdateSplitLayout(DrawCtx& ctx);
    void DrawScriptPane(DrawCtx& ctx);
    void DrawScriptsTab(DrawCtx& ctx, const std::string& curName);
    void DrawRunButtonRow(DrawCtx& ctx, const std::string& curName);
    void DrawRegisteredActionsRow(DrawCtx& ctx);
    void DrawPendingApprovalsRow(DrawCtx& ctx);
    void DrawEditorAndAutocomplete();
    void DrawToolsTab(DrawCtx& ctx);
    void DrawSplitterAndConsole(DrawCtx& ctx);
};
