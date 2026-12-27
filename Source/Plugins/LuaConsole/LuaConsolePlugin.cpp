#include "LuaConsolePlugin.h"
#include "LuaConsolePlugin_detail.h"
#include "AppController.h"
#include <nlohmann/json.hpp> // fan-in Phase 2: AppController.h closed the transitive json door (json_fwd); this TU uses nlohmann::json directly.
#include "ConfigManager.h"
#include "ConfigSaveWorker.h"
#include "Logger.h"
#include "LuaScriptConsent.h"
#include "SmatchetThemedTextEditorPalette.h"
#include "SmatchetUiSession.h"
#include "SmatchetWindowExpand.h"
#include "Ui/GestureKeys.h"
#include "Ui/SmatchetScriptsKeyboard.h"
#include "Ui/SmatchetSubmitKeys.h"
#include "Ui/SmatchetToolWindowLayout.h"
#include "imgui.h"
// SetKeyOwner (keeps the popup's keys from the editor). Must come before the ImGui macro below.
#include "imgui_internal.h"
#include "Ui/SmatchetDialogScope.h"
#include "SmatchetLocalizedImGui.h"
// Routes all ImGui::* calls in this TU through the localization/wrapper namespace.
#define ImGui SmatchetLocalizedImGui
#include <algorithm>
#include <cctype>
#include <iterator>
#include <chrono>
#include <cmath>
#include <fstream>
#include <future>
#include <string>
#include <vector>

namespace {

constexpr const char* kRunLua = "RunLua.lua";

// Frames OnDraw keeps checking for a scripts root that was missing at OnEarlyInit (#2144). Every
// host publishes its runtime asset directory during bootstrap, so in practice the very first
// frame already succeeds; the budget only bounds the pathological case where it never arrives.
constexpr int kEarlyScriptLoadRetryFrames = 300;

void SaveLuaLayoutDebounced(float scriptPaneHeightPx) {
    static std::chrono::steady_clock::time_point s_lastWrite{};
    static float s_lastSaved = -1.0f;
    const auto now = std::chrono::steady_clock::now();
    // Skip writes when the change is negligible (the 350 ms time-check was a redundant guard
    // subsumed by this condition — the second if always fired before the timed one could not).
    if (s_lastSaved >= 0.0f && std::fabs(scriptPaneHeightPx - s_lastSaved) <= 0.75f &&
        now - s_lastWrite < std::chrono::milliseconds(350)) {
        return;
    }
    // Called during the splitter drag on the UI thread: the write runs on the config-save worker.
    smatchet::config_save::EnqueueConfigJsonKey("lua_scripts_panel_height_px", scriptPaneHeightPx);
    s_lastSaved = scriptPaneHeightPx;
    s_lastWrite = now;
}

const SmatchetToolWindowLayout::Spec kScriptingWindow = {
    "scripting",            // LayoutKey
    ImVec2(0.42f, 0.82f),   // ViewportShare
    ImVec2(520.0f, 520.0f), // MinSize
    ImVec2(700.0f, 780.0f), // MaxSize
    ImVec2(650.0f, 720.0f), // NoViewportSize
    ImVec2(420.0f, 360.0f), // RepairBelow
    false,                  // FollowsLayoutReset
};

void ReloadSmatchetHooksSetupScript(AppController& app) { app.RunLuaSetupScript("SmatchetHooks.lua"); }

// Pillar 2 (Issue #1925): runs on the std::async worker owned by LuaConsolePlugin::scriptLoadFuture_,
// never on the UI thread. Scripts are small (typically < 100 KB) and the read is sub-ms typical, but
// the LATENCY of a single open/read is unbounded on a network share or an antivirus-filtered path —
// which is the reason it had to leave the render thread regardless of size.
LuaScriptReadStatus ReadFileAll(const std::string& path, std::string& out) {
    // Same 8 MiB ceiling AppController_LuaScriptFiles.cpp applies to script loads (SECURITY_AUDIT
    // #33 class — no unbounded slurp). Sizing off seekg/tellg and reading into an exactly-sized
    // buffer, rather than draining rdbuf() into a stringstream, is what makes the cap load-bearing:
    // the stringstream form allocates the whole file before anything can check its size.
    constexpr std::streamoff kMaxLuaScriptBytes = 8ll * 1024 * 1024;
    /* PILLAR2_WORKER_ONLY */ // est-latency: ~1ms — script read on the std::async worker owned by
                              // LuaConsolePlugin::scriptLoadFuture_; no frame budget applies.
    std::ifstream f(path, std::ios::binary);
    if (!f) {
        // Ambiguous here: no file (a new script the user is about to write) or a real file we
        // cannot open right now (share violation / AV / ACL / network blip). The worker cannot
        // tell them apart without a filesystem probe, and this TU is C++14 with no <filesystem>
        // and no ghc:: on its include path. PollScriptLoad resolves it on the UI thread against
        // the enumerated script list, which is a better signal than a probe anyway.
        return LuaScriptReadStatus::OpenFailed;
    }
    f.seekg(0, std::ios::end);
    const std::streamoff size = f.tellg();
    if (size < 0) {
        return LuaScriptReadStatus::ReadFailed;
    }
    if (size > kMaxLuaScriptBytes) {
        return LuaScriptReadStatus::TooLarge;
    }
    f.seekg(0, std::ios::beg);
    out.assign(static_cast<std::size_t>(size), '\0');
    if (size > 0 && !f.read(&out[0], size)) {
        // A real, sized, non-empty file that read short. Never a stub candidate.
        return LuaScriptReadStatus::ReadFailed;
    }
    return LuaScriptReadStatus::Ok;
}

static std::vector<std::string> BuildAutocompleteCandidates(const std::vector<std::string>& scriptNames) {
    std::vector<std::string> out;
    const TextEditor::LanguageDefinition& def = TextEditor::LanguageDefinition::Lua();
    std::copy_if(def.mKeywords.begin(), def.mKeywords.end(), std::back_inserter(out),
                 [](const std::string& kw) { return !kw.empty(); });
    static const char* kApi[] = {"smatchet",     "tracker",
                                 "ui",           "log_info",
                                 "create_issue", "process_ticket",
                                 "ticket",       "register_global_action",
                                 "require",      "pairs",
                                 "ipairs",       "type",
                                 "tostring",     "tonumber",
                                 "string",       "table",
                                 "math",         "os",
                                 "io",           "error",
                                 "pcall",        "xpcall"};
    std::transform(std::begin(kApi), std::end(kApi), std::back_inserter(out),
                   [](const char* s) { return std::string(s); });
    std::copy(scriptNames.begin(), scriptNames.end(), std::back_inserter(out));
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    return out;
}

} // namespace

bool LuaConsolePlugin::IsHooksFile(const std::string& rel) { return rel == "SmatchetHooks.lua"; }

int LuaConsolePlugin::TryParseLuaErrorLine(const std::string& err) {
    // Hand-parser replaces std::regex_search (§5.2): avoids backtracking stall on malformed input
    // on the UI thread. Lua errors are "<source>:<line>: <message>"; we scan for ":<digits>:".
    const size_t n = err.size();
    for (size_t i = 0; i < n; ++i) {
        if (err[i] == ':') {
            size_t j = i + 1;
            if (j >= n || err[j] < '0' || err[j] > '9')
                continue;
            size_t k = j;
            while (k < n && err[k] >= '0' && err[k] <= '9')
                ++k;
            if (k < n && err[k] == ':' && k > j) {
                try {
                    return std::stoi(err.substr(j, k - j));
                } catch (...) { // catch-all-ok: stoi on untrusted error string
                }
            }
        }
    }
    return -1;
}

void LuaConsolePlugin::EnsureLuaLanguageDef() {
    if (luaLangReady_) {
        return;
    }
    luaLangWithApi_ = TextEditor::LanguageDefinition::Lua();
    TextEditor::Identifier id;
    id.mDeclaration = "Smatchet / Lua API";
    static const char* kExtra[] = {"smatchet",     "tracker",        "ui",     "log_info",
                                   "create_issue", "process_ticket", "ticket", "register_global_action",
                                   "imgui",        "require"};
    for (const char* s : kExtra) {
        luaLangWithApi_.mIdentifiers[std::string(s)] = id;
    }
    luaEditor_.SetLanguageDefinition(luaLangWithApi_);
    // Initial palette — Render() re-applies every frame so the live SmatchetTheme
    // tracks. See SmatchetThemedTextEditorPalette.h for why we don't use
    // TextEditor::GetDarkPalette() directly (it's a static-const palette and
    // does not follow theme switches).
    luaEditor_.SetPalette(SmatchetTheme::GetThemedLuaConsolePalette());
    luaEditor_.SetTabSize(4);
    luaLangReady_ = true;
}

void LuaConsolePlugin::RefreshScriptList(const AppController& app, bool forceRescan) {
    const double now = ImGui::GetTime();
    if (!forceRescan) {
        constexpr double kMinIntervalSec = 0.35;
        if ((now - lastScriptListRefreshImGuiTime_) < kMinIntervalSec) {
            return;
        }
    }
    lastScriptListRefreshImGuiTime_ = now;

    scriptList_ = app.ListLuaScriptFiles();
    static const char* kEnsure[] = {"Automation.lua", "SmatchetHooks.lua", kRunLua};
    for (const char* n : kEnsure) {
        const std::string name(n);
        if (std::find(scriptList_.begin(), scriptList_.end(), name) == scriptList_.end()) {
            scriptList_.push_back(name);
        }
    }
    std::sort(scriptList_.begin(), scriptList_.end());
    scriptList_.erase(std::unique(scriptList_.begin(), scriptList_.end()), scriptList_.end());
    SyncSelectionToList();
}

void LuaConsolePlugin::SyncSelectionToList() {
    if (lua_console_detail::ResolveSelectedScriptIndex(scriptList_, selectedScriptName_) >= 0) {
        return;
    }
    if (selectedScriptName_.empty() && !scriptList_.empty()) {
        selectedScriptName_ = scriptList_.front();
        return;
    }
    selectedScriptName_.clear();
}

void LuaConsolePlugin::KickScriptLoad(const AppController& app, const std::string& name) {
    // ResolveLuaScriptPath is a pure string operation (traversal rejection + directory join) —
    // no filesystem hit — so resolving on the UI thread before the launch is Pillar-2 safe.
    const std::string path = app.ResolveLuaScriptPath(name);
    // A fresh read supersedes any earlier refusal; only an outcome that lands can re-raise it.
    scriptLoadRefusedReason_.clear();
    if (path.empty()) {
        // Caller already blanked the editor, so a load that never starts must still block Save —
        // otherwise the blank buffer writes over whatever the name resolves to later.
        scriptLoadRefusedReason_ = "Could not resolve the script path — reselect the script.";
        return;
    }
    std::future<ScriptLoadResult> pending;
    try {
        pending = std::async(std::launch::async, [name, path]() {
            ScriptLoadResult result;
            result.name = name;
            result.status = ReadFileAll(path, result.content);
            if (result.status == LuaScriptReadStatus::Ok) {
                result.sha256 = smatchet::lua_consent::FingerprintLuaScript(result.content);
                result.content = lua_console_detail::EditorTextForScript(result.content, result.hasEscapes);
            }
            return result;
        });
    } catch (const std::exception& ex) {
        // A launch can throw before any future exists — system_error when threads are exhausted,
        // or bad_alloc. Latching scriptLoadInFlight_ ahead of the launch would be unrecoverable:
        // the future stays invalid, so PollScriptLoad early-outs and nothing ever clears the flag,
        // leaving Save blocked for the rest of the session.
        LOG_ERROR("Lua script load could not start: %s", ex.what());
        g_ui.gridEditError = "Could not start reading the script.";
        scriptLoadRefusedReason_ = "The script never loaded — reselect it before saving.";
        reloadNoticeName_.clear();
        return;
    }
    // Both flag and future are set only once the launch has succeeded.
    scriptLoadFuture_ = std::move(pending);
    scriptLoadInFlight_ = true;
}

bool LuaConsolePlugin::StartLoadSelectedScriptIntoEditor(const AppController& app, std::string& outErr) {
    if (selectedScriptName_.empty()) {
        outErr = "No script selected.";
        return false;
    }
    const std::string path = app.ResolveLuaScriptPath(selectedScriptName_);
    if (path.empty()) {
        outErr = "Invalid script path.";
        return false;
    }
    // Blank the editor for the in-flight window and re-baseline the snapshot with it. Leaving the
    // previous file's text visible would be worse than a blank pane (it looks like the new script's
    // content), and leaving diskSnapshot_ stale would make the dirty check fire a spurious
    // unsaved-switch modal against a buffer that is about to be replaced anyway.
    luaEditor_.SetText(std::string());
    // The buffer no longer holds any file's content — drop its provenance so Save cannot write it
    // back over whatever the selection points at when the read fails to land (#2042).
    SetEditorProvenance(std::string(), std::string());
    // SetText() strips '\r'; compare dirty state against editor text, not raw file bytes.
    diskSnapshot_ = luaEditor_.GetText();
    ClearErrorMarkers();
    if (scriptLoadInFlight_) {
        // Do NOT re-assign scriptLoadFuture_ here — for a std::async future operator= blocks until
        // the old task completes. Queue the name; PollScriptLoad re-kicks once the stale read lands.
        queuedLoadName_ = selectedScriptName_;
        return true;
    }
    KickScriptLoad(app, selectedScriptName_);
    (void)outErr;
    return true;
}

void LuaConsolePlugin::SetEditorProvenance(const std::string& name, const std::string& loadedSha) {
    editorContentName_ = name;
    editorLoadedSha_ = loadedSha;
    editorSavedSinceLoad_ = false;
    editorHasEscapes_ = false;
    luaEditor_.SetReadOnly(false);
    shownText_.OnTextReplaced();
}

void LuaConsolePlugin::PollScriptLoad(AppController& app) {
    if (!scriptLoadInFlight_ || !scriptLoadFuture_.valid()) {
        return;
    }
    if (scriptLoadFuture_.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) {
        return;
    }
    // Clear the flag BEFORE get(): the future is consumed either way, so an exception thrown by
    // the worker and rethrown here must not leave scriptLoadInFlight_ latched true — that would
    // wedge Save behind a load that can never land, for the rest of the session.
    scriptLoadInFlight_ = false;
    ScriptLoadResult result;
    try {
        result = scriptLoadFuture_.get();
    } catch (const std::exception& ex) {
        // Not an empty catch: a worker throw (bad_alloc on the sized buffer, an ifstream
        // exception) is reported and the load abandoned. queuedLoadName_ is dropped with it —
        // re-selecting the script kicks a fresh read.
        LOG_ERROR("Lua script load failed: %s", ex.what());
        g_ui.gridEditError = "Could not read the script.";
        // The editor is blank and diskSnapshot_ was re-baselined onto that blank — exactly the
        // TooLarge hazard, so Save has to be gated here too. Without this the next Save writes the
        // empty buffer over a script that is intact on disk.
        scriptLoadRefusedReason_ = "The script could not be read — reselect it before saving.";
        queuedLoadName_.clear();
        reloadNoticeName_.clear();
        return;
    }
    if (reloadNoticeName_ != selectedScriptName_) {
        // The user moved off the script they asked to reload — its banner is moot. Checked
        // before the branches below so a superseded reload cannot report against a later load.
        reloadNoticeName_.clear();
    }
    if (!queuedLoadName_.empty()) {
        const std::string next = queuedLoadName_;
        queuedLoadName_.clear();
        KickScriptLoad(app, next); // selection moved mid-read — this body is stale
        return;
    }
    if (result.name != selectedScriptName_) {
        // Selection cleared or retargeted without a queued kick, so this body is dropped — but the
        // editor is still the blank placeholder StartLoadSelectedScriptIntoEditor installed, with
        // diskSnapshot_ re-baselined onto it. Latch the refusal like every other non-applying
        // outcome here does, otherwise Save is wide open over whichever script the selection landed
        // on (#2042).
        scriptLoadRefusedReason_ = "The script never loaded — reselect it before saving.";
        reloadNoticeName_.clear();
        return;
    }
    if (result.status == LuaScriptReadStatus::TooLarge) {
        // Deliberately NOT the "-- New file" stub: the file exists and has content, so stubbing it
        // would re-baseline diskSnapshot_ on the placeholder and the next Save would truncate the
        // real script. Leave the editor blank and gate Save instead.
        scriptLoadRefusedReason_ = "Script is too large to edit here — open it in an external editor.";
        g_ui.gridEditError = "Script too large to open in the editor (8 MiB cap): " + result.name;
        reloadNoticeName_.clear();
        return;
    }
    if (result.status == LuaScriptReadStatus::OpenFailed) {
        // Resolve the ambiguity the worker left: a name the enumerator listed IS a real file on
        // disk, so a failed open means we could not read it — never stub over it. A name that was
        // never enumerated is a genuinely new script, and the stub is its intended content.
        // Conservative by construction: a file deleted after enumeration is still refused, and
        // only an unknown name can reach the stub.
        const bool knownOnDisk = std::find(scriptList_.begin(), scriptList_.end(), result.name) != scriptList_.end();
        result.status = knownOnDisk ? LuaScriptReadStatus::ReadFailed : LuaScriptReadStatus::NotFound;
    }
    if (result.status == LuaScriptReadStatus::ReadFailed) {
        // Same argument as TooLarge above, and the other half of #2042: a real file is on disk and
        // we could not read it. Stubbing "-- New file" here would arm Save over a placeholder and
        // truncate the user's script — the precise failure the provenance check exists to stop.
        // The provenance check cannot save us, because provenance is armed below, before it runs.
        scriptLoadRefusedReason_ = "Couldn't read the script (it may be open elsewhere) — reload before saving.";
        g_ui.gridEditError = "Couldn't read the script from disk: " + result.name;
        reloadNoticeName_.clear();
        return;
    }
    // Only Ok (real content) and NotFound (nothing on disk — the stub IS the intended content)
    // reach here, so this is the one place a read genuinely lands.
    luaEditor_.SetText(result.status == LuaScriptReadStatus::Ok ? result.content : std::string("-- New file\n"));
    // Buffer provenance: this is the one place a read actually lands (Ok content, or the intended
    // "-- New file" stub for a name with no file behind it), so it is the one place Save is armed.
    SetEditorProvenance(result.name, result.sha256);
    editorHasEscapes_ = result.hasEscapes;
    luaEditor_.SetReadOnly(result.hasEscapes);
    diskSnapshot_ = luaEditor_.GetText();
    ClearErrorMarkers();
    if (!reloadNoticeName_.empty() && reloadNoticeName_ == result.name) {
        // Only an explicit "Reload from disk" reports an outcome. A read failure is silent for
        // every other path because the "-- New file" stub above is the intended result there
        // (picking a name with no file on disk starts a new script) — but the user who pressed
        // Reload asked about a file that is supposed to exist, so a failure is an error to them.
        reloadNoticeName_.clear();
        if (result.status == LuaScriptReadStatus::Ok) {
            g_ui.gridEditSuccess = "Reloaded " + result.name;
            g_ui.gridEditError.clear();
        } else {
            g_ui.gridEditError = "Could not read " + result.name;
        }
    }
}

bool LuaConsolePlugin::SaveBeforeRun(const AppController& app, std::string& outErr) {
    if (editorHasEscapes_ &&
        lua_console_detail::EditorBufferMatchesSelection(editorContentName_, selectedScriptName_)) {
        return true;
    }
    return SaveCurrentScript(app, outErr);
}

bool LuaConsolePlugin::SaveCurrentScript(const AppController& app, std::string& outErr) {
    if (selectedScriptName_.empty()) {
        outErr = "No script selected.";
        return false;
    }
    if (scriptLoadInFlight_) {
        // The editor is blanked while the async load is in flight (Issue #1925) — writing it now
        // would truncate the file on disk. Every Run path saves first, so this one guard covers
        // Save, Run, and the unsaved-switch modal.
        outErr = "Still loading the script — try again in a moment.";
        return false;
    }
    if (!scriptLoadRefusedReason_.empty()) {
        // Same hazard as the in-flight case, but persistent: the editor is blank because the read
        // was refused or never landed, not because the file is empty. Writing the buffer back would
        // truncate a real script. The reason string carries the remedy for whichever cause it was.
        outErr = scriptLoadRefusedReason_;
        return false;
    }
    // Positive provenance check, not another negative guard: write the buffer only when it is the
    // buffer that was loaded FOR this selection. The reason-string guards above each cover one
    // known way a load can fail to land; this one covers every way at once — including a selection
    // retargeted behind the editor's back by SyncSelectionToList after a dropped result (#2042).
    // The predicate is the pure, bucket-A-tested one (this TU is ImGui-bound and not in the Linux
    // compile lane, so the decision itself lives where a test can reach it).
    if (!lua_console_detail::EditorBufferMatchesSelection(editorContentName_, selectedScriptName_)) {
        outErr = "The script never loaded — reselect it before saving.";
        return false;
    }
    if (editorHasEscapes_) {
        outErr = selectedScriptName_ + " has bytes that are not text, shown here as \\xHH, so it cannot be saved from "
                                       "this editor. Change them in another editor, then use Reload from disk.";
        return false;
    }
    // Target the tracked script by identity, never by list index: RefreshScriptList
    // re-sorts every ~0.35s and an index would point at whichever file now sits
    // there, silently clobbering it (DR11).
    const std::string path = app.ResolveLuaScriptPath(selectedScriptName_);
    if (path.empty()) {
        outErr = "Invalid path.";
        return false;
    }
    const std::string body = luaEditor_.GetText();
    if (!lua_console_detail::WriteFileAll(path, body, outErr)) {
        return false;
    }
    diskSnapshot_ = body;
    editorSavedSinceLoad_ = true;
    RefreshScriptList(app, true);
    return true;
}

void LuaConsolePlugin::ApplyErrorMarkersFromMessage(const std::string& errMsg) {
    const int line = TryParseLuaErrorLine(errMsg);
    TextEditor::ErrorMarkers markers;
    if (line > 0) {
        markers[line] = errMsg;
    }
    luaEditor_.SetErrorMarkers(markers);
}

void LuaConsolePlugin::ClearErrorMarkers() { luaEditor_.SetErrorMarkers(TextEditor::ErrorMarkers()); }

namespace {
constexpr const char* kAcPopupId = "##lua_ac_popup";

// Locks `key` for this frame so the text editor does not also act on a key the popup used.
void ClaimKey(ImGuiKey key) { ImGui::SetKeyOwner(key, ImGuiKeyOwner_Any, ImGuiInputFlags_LockThisFrame); }
} // namespace

void LuaConsolePlugin::HandleAutocompleteKeys() {
    if (!acState_.open || !luaEditor_.WasFocusedAtLastRender() || (acRows_.empty() && !acState_.manual)) {
        return;
    }
    const ImGuiIO& io = ImGui::GetIO();
    if (io.KeyCtrl || io.KeyAlt || io.KeyShift || io.KeySuper) {
        return; // Shift+arrows select, Ctrl+Enter runs, Shift+Tab outdents: all stay the editor's
    }
    lua_console_ac::KeyInput k;
    k.up = ImGui::IsKeyPressed(ImGuiKey_UpArrow);
    k.down = ImGui::IsKeyPressed(ImGuiKey_DownArrow);
    k.tab = ImGui::IsKeyPressed(ImGuiKey_Tab);
    k.enter = ImGui::IsKeyPressed(ImGuiKey_Enter) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter);
    k.esc = ImGui::IsKeyPressed(ImGuiKey_Escape);
    const lua_console_ac::KeyOutcome out =
        lua_console_ac::ResolveKeys(static_cast<int>(acRows_.size()), acState_.selected, acState_.navigated, k);
    if (!out.consumeKeys) {
        return;
    }
    if (k.up)
        ClaimKey(ImGuiKey_UpArrow);
    if (k.down)
        ClaimKey(ImGuiKey_DownArrow);
    if (k.tab)
        ClaimKey(ImGuiKey_Tab);
    if (k.enter) {
        ClaimKey(ImGuiKey_Enter);
        ClaimKey(ImGuiKey_KeypadEnter);
    }
    if (k.esc)
        ClaimKey(ImGuiKey_Escape);
    acState_.selected = out.selected;
    acState_.navigated = out.navigated;
    acScrollToSelected_ = out.action == lua_console_ac::KeyAction::Move;
    if (out.action == lua_console_ac::KeyAction::Accept) {
        AcceptCompletion(static_cast<size_t>(out.selected));
    } else if (out.action == lua_console_ac::KeyAction::Dismiss) {
        lua_console_ac::Dismiss(acState_);
    }
}

void LuaConsolePlugin::AcceptCompletion(size_t row) {
    if (!luaEditor_.IsReadOnly()) { // a read-only editor keeps its text, which is still the text on screen
        luaEditor_.ReplaceTextBeforeCaret(acState_.lastPrefix.size(), acRows_[row]);
        shownText_.OnTextReplaced();
    }
    lua_console_ac::Dismiss(acState_);
}

void LuaConsolePlugin::DrawAutocompletePopup() {
    const bool want = acState_.open && (!acRows_.empty() || acState_.manual);
    const bool isOpen = ImGui::IsPopupOpen(kAcPopupId);
    if (acPopupWasOpen_ && !isOpen && acState_.open) {
        lua_console_ac::Dismiss(acState_); // ImGui closed it (a click elsewhere): stay shut
        acPopupWasOpen_ = false;
        return;
    }
    if (want && !isOpen) {
        ImGui::OpenPopup(kAcPopupId);
    }
    acPopupWasOpen_ = false;
    if (!want && !isOpen) {
        return;
    }
    bool caretValid = false;
    const ImVec2 caret = luaEditor_.GetCaretScreenPosition(&caretValid);
    if (caretValid) {
        ImGui::SetNextWindowPos(ImVec2(caret.x, caret.y + 2.0f));
    }
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav |
                                   ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                                   ImGuiWindowFlags_AlwaysAutoResize;
    if (!ImGui::BeginPopup(kAcPopupId, flags)) {
        return;
    }
    if (!want) {
        ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
        return;
    }
    acPopupWasOpen_ = true;
    // ImGui acts on Esc at the start of a frame, before HandleAutocompleteKeys can claim it, and would move the focus
    // out of the editor. Owned from the frame before, the key only closes this popup.
    ImGui::SetKeyOwner(ImGuiKey_Escape, ImGui::GetID("##lua_ac_escape"));
    int accepted = -1;
    if (acRows_.empty()) {
        ImGui::TextDisabled("(no matches)");
    } else {
        const float rowH = ImGui::GetTextLineHeightWithSpacing();
        const int visible = (std::min)(static_cast<int>(acRows_.size()), lua_console_ac::kVisibleRows);
        float textW = ImGui::CalcTextSize("Up/Down, Tab: insert, Esc: close").x;
        for (const std::string& row : acRows_) {
            textW = (std::max)(textW, ImGui::CalcTextSize(row.c_str()).x);
        }
        ImGui::BeginChild("##lua_ac_rows",
                          ImVec2(textW + 2.0f * ImGui::GetStyle().FramePadding.x + ImGui::GetStyle().ScrollbarSize,
                                 rowH * static_cast<float>(visible)),
                          false, ImGuiWindowFlags_NoNav);
        // A click on a row must not take focus: ButtonBehavior focuses the rows' child window on mouse-down,
        // the editor then reads as unfocused next frame, Advance() closes the popup and the release that
        // would insert the row never lands. NoFocus keeps the editor focused through the click.
        ImGui::PushItemFlag(ImGuiItemFlags_NoFocus, true);
        for (int i = 0; i < static_cast<int>(acRows_.size()); ++i) {
            ImGui::PushID(i);
            const bool sel = (i == acState_.selected);
            // Raw: the rows are Lua identifiers (code), never UI text to translate; the width above is
            // measured on the same untranslated text.
            if (ImGui::SelectableRaw(acRows_[static_cast<size_t>(i)].c_str(), sel)) {
                accepted = i;
            }
            if (sel && acScrollToSelected_) {
                ImGui::SetScrollHereY();
                acScrollToSelected_ = false;
            }
            ImGui::PopID();
        }
        ImGui::PopItemFlag();
        ImGui::EndChild();
        ImGui::TextDisabled("Up/Down, Tab: insert, Esc: close");
    }
    ImGui::EndPopup();
    if (accepted >= 0) {
        AcceptCompletion(static_cast<size_t>(accepted));
    }
}

LuaConsolePlugin::~LuaConsolePlugin() {
    if (!scriptLoadFuture_.valid()) {
        return;
    }
    // The member's own destructor would block here anyway (std::async shared state joins on
    // destruction) — draining explicitly turns that into a wait we can explain. A script read is
    // one bounded file slurp, so the grace period is generous; exceeding it means the path is
    // slow/remote/AV-filtered, and the log line is what turns an unexplained teardown hang into a
    // diagnosable one. The wait is not skippable: the task borrows nothing from `this`, but its
    // shared state must be released before the future member goes away.
    if (scriptLoadFuture_.wait_for(std::chrono::seconds(2)) != std::future_status::ready) {
        LOG_WARN("LuaConsole: script read still running at plugin teardown; blocking until it completes");
    }
}

void LuaConsolePlugin::RetryEarlyScriptLoadIfNeeded(AppController& app) {
    if (earlyScriptLoadRetryFramesLeft_ <= 0) {
        return;
    }
    if (!app.HasLuaScriptsDirectory()) {
        if (--earlyScriptLoadRetryFramesLeft_ == 0) {
            LOG_WARN("LuaConsole: no Lua scripts directory was configured; the script list and "
                     "editor stay empty for this session");
        }
        return;
    }
    earlyScriptLoadRetryFramesLeft_ = 0;
    LOG_INFO("LuaConsole: scripts directory became available after early init; re-scanning scripts");

    RefreshScriptList(app, true);

    // Only take over the editor while it is still the untouched blank buffer early init left
    // behind: a read that already landed, one in flight, or anything the user has typed owns the
    // pane from here on, and the refreshed list above is all this retry may do.
    if (scriptLoadInFlight_ || !editorContentName_.empty() || luaEditor_.GetText() != diskSnapshot_) {
        return;
    }
    if (selectedScriptName_.empty()) {
        selectedScriptName_ = "Automation.lua";
        SyncSelectionToList();
    }
    std::string err;
    // Kick only — PollScriptLoad, called straight after this, lands the text on a later frame.
    (void)StartLoadSelectedScriptIntoEditor(app, err);
}

void LuaConsolePlugin::OnEarlyInit(AppController& app) {
    EnsureLuaLanguageDef();
    app.AddAutomationLogSink([this](const std::string& msg) { console_.AddLog(std::string("[LUA] ") + msg); });
    // Dedicated error sink: adds to the persistent error panel and auto-scrolls.
    app.AddAutomationErrorSink([this](const std::string& msg) { console_.AddError(msg); });
    const std::string autoPath = app.ResolveLuaScriptPath("Automation.lua");
    const std::string hooksPath = app.ResolveLuaScriptPath("SmatchetHooks.lua");
    const auto fileReadable = [](const std::string& p) -> bool {
        if (p.empty()) {
            return false;
        }
        /* PILLAR2_WORKER_ONLY */ // est-latency: ~1ms — plugin Initialize() runs at startup, not in the render loop; no
                                  // frame budget applies.
        std::ifstream f(p, std::ios::binary);
        return f.is_open();
    };
    LOG_INFO("LuaConsolePlugin: Automation.lua resolved=\"%s\" readable=%s", autoPath.c_str(),
             fileReadable(autoPath) ? "yes" : "no");
    LOG_INFO("LuaConsolePlugin: SmatchetHooks.lua resolved=\"%s\" readable=%s", hooksPath.c_str(),
             fileReadable(hooksPath) ? "yes" : "no");

    RefreshScriptList(app, true);
    selectedScriptName_ = "Automation.lua";
    SyncSelectionToList();
    std::string err;
    // Kick only — the read lands on a later frame via PollScriptLoad at the top of OnDraw.
    (void)StartLoadSelectedScriptIntoEditor(app, err);
    if (!app.HasLuaScriptsDirectory()) {
        // The host has not published its runtime asset directory yet, so everything above
        // resolved to nothing: the list holds only the synthetic placeholders and no read was
        // kicked. Poll from OnDraw instead of caching that empty result for the session (#2144).
        earlyScriptLoadRetryFramesLeft_ = kEarlyScriptLoadRetryFrames;
    }
    {
        const nlohmann::json j = ConfigManager::LoadMergedConfigJson();
        const float loadedHeight = static_cast<float>(j.value("lua_scripts_panel_height_px", 0.0));
        if (loadedHeight > 0.0f) {
            luaAutomationScriptPaneUserPx_ = loadedHeight;
        }
    }
}

bool LuaConsolePlugin::BeginLuaWindow(bool wantFocus) {
    SmatchetToolWindowLayout::Prepare(g_ui, kScriptingWindow);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(12, 12));

    SmatchetWindowExpand::BeginWindow(g_ui, "Scripting");
    if (!ImGui::Begin("Scripting", &g_ui.showLuaAutomationWindow)) {
        onScriptsTabLastFrame_ = false;
        ImGui::End();
        ImGui::PopStyleVar();
        if (wantFocus) {
            g_ui.requestLuaAutomationFocus = false;
        }
        return false;
    }

    SmatchetWindowExpand::DrawToggle(g_ui);
    if (wantFocus) {
        ImGui::SetWindowFocus();
        g_ui.requestLuaAutomationFocus = false;
    }
    SmatchetToolWindowLayout::Repair(g_ui, kScriptingWindow);

    if (g_ui.requestScriptingEditorTabFocus) {
        tabSel_ = 0;
        pendingSelectScriptsTab_ = true;
        g_ui.requestScriptingEditorTabFocus = false;
    }
    return true;
}

void LuaConsolePlugin::UpdateSplitLayout(DrawCtx& ctx) {
    if (ctx.onToolsTab) {
        if (!onToolsTabLastFrame_) {
            scriptPaneHeightBeforeToolsTab_ = luaAutomationScriptPaneUserPx_;
            if (luaAutomationScriptPaneUserPx_ <= 0.0f) {
                luaAutomationScriptPaneUserPx_ =
                    (std::max)(ctx.kMinScriptH, ctx.splitStackTotalH - ctx.kToolsLogH - ctx.kSplitGrabH);
            }
        }
        onToolsTabLastFrame_ = true;
    } else {
        if (onToolsTabLastFrame_) {
            luaAutomationScriptPaneUserPx_ = scriptPaneHeightBeforeToolsTab_;
        }
        onToolsTabLastFrame_ = false;
        const float maxScriptHScripts =
            (std::max)(ctx.kMinScriptH, ctx.splitStackTotalH - ctx.kMinLogH - ctx.kSplitGrabH);
        if (luaAutomationScriptPaneUserPx_ <= 0.f) {
            luaAutomationScriptPaneUserPx_ =
                (std::min)(maxScriptHScripts, (std::max)(ctx.kMinScriptH, ctx.splitStackTotalH * 0.42f));
        }
    }
    const float minLogH = ctx.onToolsTab ? ctx.kToolsLogH : ctx.kMinLogH;
    const float maxScriptH = (std::max)(ctx.kMinScriptH, ctx.splitStackTotalH - minLogH - ctx.kSplitGrabH);
    luaAutomationScriptPaneHeightPx_ =
        (std::min)(maxScriptH, (std::max)(ctx.kMinScriptH, luaAutomationScriptPaneUserPx_));
}

// Ctrl+Enter or F5 runs the row's button, while the Scripts window has the keyboard (not the autocomplete
// popup above it, which keeps its own keys). The text editor types no newline on Ctrl+Enter.
static bool LuaRunKeyPressed() {
    if (!ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows | ImGuiFocusedFlags_NoPopupHierarchy)) {
        return false;
    }
    // F5 refreshes the view everywhere else; the app reads this a frame late to leave F5 to the Run button here.
    smatchet::ui::NoteScriptsWindowKeyboard();
    return ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_Enter) ||
           ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_KeypadEnter) || ImGui::IsKeyChordPressed(ImGuiKey_F5);
}

void LuaConsolePlugin::DrawRunButtonRow(DrawCtx& ctx, const std::string& curName) {
    AppController& app = ctx.app;
    const bool isHooks = IsHooksFile(curName);
    const bool isAutomation = (curName == "Automation.lua");
    const bool runKey = LuaRunKeyPressed();
    const char* runKeyName = smatchet::ui::CtrlEnterKeyName();
    if (isHooks) {
        ImGui::SameLine();
        if (smatchet::ui::KeyHintButton("Run", runKeyName, ImVec2(70, 0)) || runKey) {
            std::string e;
            if (SaveBeforeRun(app, e)) {
                LOG_TRACE("LuaConsole: reloading SmatchetHooks.lua from disk");
                ReloadSmatchetHooksSetupScript(app);
                // An edited hooks file is new content: the consent gate holds it back as pending
                // (quietly, with an Approve row above) instead of running it. Say so, not "reloaded".
                const std::vector<std::string> pending = app.PendingLuaScriptApprovals();
                if (std::find(pending.begin(), pending.end(), curName) != pending.end()) {
                    g_ui.gridEditError = curName + " is waiting for your approval (Approve and run, above).";
                } else {
                    g_ui.gridEditSuccess = "Hooks reloaded";
                }
                ClearErrorMarkers();
            } else {
                g_ui.gridEditError = e;
            }
        }
        return;
    }
    ImGui::SameLine();
    if (isAutomation) {
        if (smatchet::ui::KeyHintButton("Run on selected", runKeyName, ImVec2(150, 0)) || runKey) {
            std::string e;
            if (SaveBeforeRun(app, e)) {
                // Lua scripts run on the FOCUSED pane's selection (ADR-0018 focused-pane semantics).
                const std::vector<std::string> selectedIds =
                    lua_console_detail::CollectPaneSelectedTicketIds(g_ui.focusedPane());
                LOG_TRACE("LuaConsole: Run %s on %zu selected issue(s)", curName.c_str(), selectedIds.size());
                app.RunAutoScript(curName, selectedIds);
                ClearErrorMarkers();
            } else {
                g_ui.gridEditError = e;
            }
        }
        return;
    }
    ImGui::Checkbox("Background", &runInBackground_);
    ImGui::SameLine();
    if (smatchet::ui::KeyHintButton("Run", runKeyName, ImVec2(70, 0)) || runKey) {
        std::string e;
        if (SaveBeforeRun(app, e)) {
            if (runInBackground_) {
                console_.AddLog("[RUN] Submitting " + curName + " for background execution...");
                app.RunFlatScriptAsync(curName);
                g_ui.gridEditSuccess = "Submitted background job for " + curName;
                ClearErrorMarkers();
            } else if (editorHasEscapes_) {
                // This run takes the text on screen, which is not the file's content here.
                g_ui.gridEditError = curName + " has bytes that are not text. Tick Background to run the file itself.";
            } else {
                std::string err;
                std::string summary;
                console_.AddLog("[RUN] Executing " + curName + " on main thread...");
                if (!app.ExecuteLuaConsoleSnippet(luaEditor_.GetText(), err, summary)) {
                    console_.AddLog(std::string("[ERROR] ") + err);
                    g_ui.gridEditError = "Lua: " + err;
                    ApplyErrorMarkersFromMessage(err);
                } else {
                    g_ui.gridEditSuccess = curName + " run finished";
                    ClearErrorMarkers();
                    if (!summary.empty()) {
                        console_.AddLog(std::string("[RETURN] ") + summary);
                    } else {
                        console_.AddLog("[RUN] Finished (no return value).");
                    }
                }
            }
        } else {
            g_ui.gridEditError = e;
        }
    }
}

void LuaConsolePlugin::DrawRegisteredActionsRow(DrawCtx& ctx) {
    // Live registered-action row — refreshed every frame from
    // `GetLuaGlobalActionNames()`. Surfaces what user scripts have registered
    // via `ui.register_global_action(...)` without forcing a tab switch to
    // "Tools & Actions".
    const auto liveNames = ctx.app.GetLuaGlobalActionNames();
    if (liveNames.empty()) {
        ImGui::TextDisabled("Registered actions: 0");
    } else {
        const std::string joined = lua_console_detail::JoinRegisteredActionNames(liveNames);
        ImGui::TextDisabled("Registered actions (%zu):", liveNames.size());
        ImGui::TextWrapped("  %s", joined.c_str());
    }
}

void LuaConsolePlugin::RequestApproveAndRun(AppController& app, const std::string& name) {
    lua_console_detail::ApproveEditorState editor;
    editor.selectedName = selectedScriptName_;
    editor.contentName = editorContentName_;
    editor.loadedSha = editorLoadedSha_;
    editor.savedSinceLoad = editorSavedSinceLoad_;
    editor.unsavedEdits = luaEditor_.GetText() != diskSnapshot_;
    editor.loadInFlight = scriptLoadInFlight_;
    editor.shownAtPress = shownText_.ShownAtPress();
    smatchet::lua_consent::EditorScriptVersion version;
    switch (lua_console_detail::DecideApproveClick(name, editor, diskSnapshot_, version)) {
    case lua_console_detail::ApproveClick::Send:
        app.ApproveAndRunLuaSetupScriptAsync(name, version);
        break;
    case lua_console_detail::ApproveClick::UnsavedEdits:
        // Not saved here: that would write the file on the UI thread.
        g_ui.gridEditError = name + " has unsaved edits. Save them first, then approve.";
        break;
    case lua_console_detail::ApproveClick::StillLoading:
        g_ui.gridEditError = name + " is still loading. Review it, then approve.";
        break;
    case lua_console_detail::ApproveClick::NotShown:
        g_ui.gridEditError = name + " was not on screen yet, so it was not approved. Scroll to the editor or make the "
                                    "window taller, review the script, then approve.";
        break;
    case lua_console_detail::ApproveClick::NotReadable:
        g_ui.gridEditError = name + " could not be read, so it was not approved. Use Reload from disk to review it, "
                                    "then approve.";
        break;
    }
}

void LuaConsolePlugin::DrawPendingApprovalsRow(DrawCtx& ctx) {
    // Setup scripts the consent gate held back at startup (or on a reload). One line each with
    // an Approve button, so a script that is new to this machine (or to this install folder) is a
    // decision to make, not a wall of red Lua errors. The approve + re-run runs off the UI thread.
    const std::vector<std::string> pending = ctx.app.PendingLuaScriptApprovals();
    for (const std::string& name : pending) {
        // By name: the list can change while a button is held down. Not PushID: it ignores what comes before a "###".
        ImGui::PushOverrideID(ImHashData(name.data(), name.size(), ImGui::GetCurrentWindow()->IDStack.back()));
        ImGui::TextWrapped("%s has not been approved to run yet. Review it, then approve it to load it.",
                           lua_console_detail::ScriptPickerLabel(name).c_str());
        // Own line, not SameLine: after a wrapped message SameLine would place the button past the
        // pane's right edge.
        const bool clicked = ImGui::SmallButton("Approve and run");
        if (ImGui::IsItemActivated()) {
            shownText_.OnPress();
        }
        if (clicked) {
            RequestApproveAndRun(ctx.app, name);
        }
        ImGui::PopID();
    }
}

void LuaConsolePlugin::DrawEditorAndAutocomplete(AppController& app) {
    ImGui::Spacing();
    if (editorHasEscapes_) {
        ImGui::TextWrapped("Read-only: this file has bytes that are not text. They are shown as \\xHH. A \\xHH written "
                           "in the file itself looks the same.");
    }
    // At least two lines at any font size: a script can be approved only after some of its text was visible.
    const float lineH = ImGui::GetTextLineHeightWithSpacing();
    const float minEditorH = (std::max)(80.0f, 2.0f * lineH + ImGui::GetStyle().ScrollbarSize);
    const float editorH = (std::max)(minEditorH, ImGui::GetContentRegionAvail().y - lineH);
    // Refresh palette every frame so a SmatchetTheme switch (driven by
    // SmatchetUI::Draw -> SmatchetTheme::ApplyStyle) propagates instantly.
    // See SmatchetThemedTextEditorPalette.h for the per-frame-cost
    // rationale (~84 bytes copy + 1 SetPalette per frame — negligible).
    luaEditor_.SetPalette(SmatchetTheme::GetThemedLuaConsolePalette());
    HandleAutocompleteKeys();
    luaEditor_.Render("##lua_text_editor", ImVec2(-1.0f, editorH), false);
    if (luaEditor_.IsTextChanged()) {
        shownText_.OnTextReplaced();
    }
    // The approval rows above can push the editor out of the pane, or leave only its blank end in view: count its text
    // as shown only when some of it is visible.
    if (shownText_.OnTextDrawn(ImGui::IsItemVisible() && luaEditor_.WasTextVisibleAtLastRender()) &&
        !editorContentName_.empty()) {
        // Not when the load lands: a version that was never visible must not count as reviewed. Text edited or saved
        // since the load is not the version that was loaded, so it has no fingerprint here.
        const bool asLoaded = !editorSavedSinceLoad_ && !luaEditor_.CanUndo();
        app.NoteLuaScriptVersionInEditor(editorContentName_, asLoaded ? editorLoadedSha_ : std::string());
    }

    lua_console_ac::FrameInput in;
    in.prefix = lua_console_ac::IdentifierPrefixBeforeCaret(luaEditor_.GetTextBeforeCaretInLine());
    in.textChanged = luaEditor_.IsTextChanged();
    in.caretMovedOnly = luaEditor_.IsCursorPositionChanged() && !in.textChanged;
    in.editorFocused = luaEditor_.WasFocusedAtLastRender();
    in.manualRequest = in.editorFocused && ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_Space);
    in.now = ImGui::GetTime();
    lua_console_ac::Advance(acState_, in);
    if (acState_.open) {
        acRows_ = lua_console_ac::RankCandidates(in.prefix, BuildAutocompleteCandidates(scriptList_));
        acState_.selected = acRows_.empty() ? 0 : (std::min)(acState_.selected, static_cast<int>(acRows_.size()) - 1);
    } else {
        acRows_.clear();
    }
    DrawAutocompletePopup();

    ImGui::Spacing();
    ImGui::TextDisabled("Ctrl+Enter or F5: run. Ctrl+Space: autocomplete (also opens as you type). Lua errors from Run "
                        "may mark lines when a "
                        ":line: is present.");
}

void LuaConsolePlugin::DrawScriptsTab(DrawCtx& ctx, const std::string& curName) {
    AppController& app = ctx.app;
    DrawPendingApprovalsRow(ctx);
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("File");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.55f);
    bool openUnsavedSwitchAfterCombo = false;
    if (ImGui::BeginCombo("##script_pick", lua_console_detail::ScriptPickerLabel(curName).c_str())) {
        for (int i = 0; i < static_cast<int>(scriptList_.size()); ++i) {
            const std::string& entry = scriptList_[static_cast<size_t>(i)];
            const bool sel = (entry == selectedScriptName_);
            if (ImGui::SelectableRaw(lua_console_detail::ScriptPickerLabel(entry).c_str(), sel)) {
                if (entry != selectedScriptName_) {
                    if (luaEditor_.GetText() != diskSnapshot_) {
                        pendingScriptName_ = entry;
                        // OpenPopup from inside BeginCombo is unreliable (modal vs combo popup stack).
                        // Defer until after EndCombo so BeginPopupModal runs same frame after OpenPopup.
                        openUnsavedSwitchAfterCombo = true;
                    } else {
                        // Restore the previous selection if the load never started: the only false
                        // returns happen before the editor is blanked, so the old script is still
                        // on screen and leaving selectedScriptName_ on the unloadable entry would
                        // point Save at a file the editor never showed.
                        const std::string prev = selectedScriptName_;
                        selectedScriptName_ = entry;
                        std::string e;
                        if (!StartLoadSelectedScriptIntoEditor(app, e)) {
                            selectedScriptName_ = prev;
                            g_ui.gridEditError = e;
                        }
                    }
                }
            }
        }
        ImGui::EndCombo();
    }
    if (openUnsavedSwitchAfterCombo) {
        ImGui::OpenPopup("##lua_unsaved_switch");
    }
    // Keys: smatchet::ui::ConfirmFooter. Saving is not destructive, so Enter saves and switches; Esc cancels.
    static smatchet::ui::DialogScopeState s_unsavedSwitchDialog;
    if (smatchet::ui::BeginDialog(s_unsavedSwitchDialog, "##lua_unsaved_switch", nullptr,
                                  ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextUnformatted("Save changes to the current script before switching?");
        smatchet::ui::ConfirmFooterSpec spec = smatchet::ui::UnsavedChangesFooter("Save", "Discard");
        spec.ButtonSize = ImVec2(120, 0);
        const smatchet::dialogkeys::ConfirmPick pick = smatchet::ui::ConfirmFooter(s_unsavedSwitchDialog, spec);
        if (pick == smatchet::dialogkeys::ConfirmPick::Primary) {
            std::string e;
            if (SaveCurrentScript(app, e)) {
                const std::string prev = selectedScriptName_;
                selectedScriptName_ = pendingScriptName_;
                if (!StartLoadSelectedScriptIntoEditor(app, e)) {
                    selectedScriptName_ = prev;
                    g_ui.gridEditError = e;
                }
            } else {
                g_ui.gridEditError = e;
            }
            ImGui::CloseCurrentPopup();
        } else if (pick == smatchet::dialogkeys::ConfirmPick::Alternate) {
            const std::string prev = selectedScriptName_;
            selectedScriptName_ = pendingScriptName_;
            std::string e;
            if (!StartLoadSelectedScriptIntoEditor(app, e)) {
                selectedScriptName_ = prev;
                g_ui.gridEditError = e;
            }
            ImGui::CloseCurrentPopup();
        }
        smatchet::ui::EndDialog(s_unsavedSwitchDialog);
    }

    ImGui::SameLine();
    if (ImGui::Button("Save", ImVec2(70, 0))) {
        std::string e;
        if (SaveCurrentScript(app, e)) {
            g_ui.gridEditSuccess = "Saved " + curName;
            g_ui.gridEditError.clear();
        } else {
            g_ui.gridEditError = e;
        }
    }
    ImGui::SameLine();
    if (ImGui::Button("Reload from disk", ImVec2(130, 0))) {
        std::string e;
        if (StartLoadSelectedScriptIntoEditor(app, e)) {
            // Nothing is reloaded yet — the read lands on a later frame and can still fail or be
            // superseded. PollScriptLoad reports the outcome against this name.
            reloadNoticeName_ = curName;
            g_ui.gridEditError.clear();
        } else {
            g_ui.gridEditError = e;
        }
    }
    if (scriptLoadInFlight_) {
        // Visible cue for the off-thread read (Pillar 2 cue contract — see Source/Core/src/Ui/AGENTS.md).
        ImGui::SameLine();
        ImGui::TextDisabled("Loading...");
    }

    DrawRunButtonRow(ctx, curName);
    DrawRegisteredActionsRow(ctx);
    DrawEditorAndAutocomplete(ctx.app);
}

void LuaConsolePlugin::DrawToolsTab(DrawCtx& ctx) {
    AppController& app = ctx.app;
    tabSel_ = 1;
    ImGui::Spacing();
    ImGui::TextColored(ImVec4(0.4f, 0.8f, 1.0f, 1.0f), "Quick Access Tools");
    ImGui::SameLine();
    ImGui::TextDisabled("(Registered via ui.register_global_action)");
    ImGui::Separator();
    ImGui::Spacing();

    const auto globalNames = app.GetLuaGlobalActionNames();
    if (globalNames.empty()) {
        ImGui::TextDisabled("No global actions registered.");
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.7f, 0.7f, 0.7f, 1.0f));
        ImGui::TextWrapped("Global actions are defined in SmatchetHooks.lua using "
                           "'ui.register_global_action(name, callback)'.");
        ImGui::PopStyleColor();
    } else {
        for (const auto& name : globalNames) {
            ImGui::PushID(name.c_str());
            if (ImGui::Button(name.c_str(), ImVec2(ImGui::GetContentRegionAvail().x * 0.48f, 32.0f))) {
                app.ExecuteLuaGlobalAction(name);
                g_ui.gridEditSuccess = "Queued: " + name;
            }
            if (ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x * 0.48f < ImGui::GetContentRegionMax().x) {
                ImGui::SameLine();
            }
            ImGui::PopID();
        }
    }
}

void LuaConsolePlugin::DrawScriptPane(DrawCtx& ctx) {
    AppController& app = ctx.app;
    ImGui::BeginChild("##lua_script_pane", ImVec2(-1.0f, luaAutomationScriptPaneHeightPx_), ImGuiChildFlags_None);
    if (ImGui::BeginTabBar("##lua_main_tabs", ImGuiTabBarFlags_None)) {
        ImGuiTabItemFlags scriptFlags = ImGuiTabItemFlags_None;
        if (pendingSelectScriptsTab_) {
            scriptFlags |= ImGuiTabItemFlags_SetSelected;
            pendingSelectScriptsTab_ = false;
        }
        if (ImGui::BeginTabItem("Scripts", nullptr, scriptFlags)) {
            tabSel_ = 0;
            RefreshScriptList(app);
            onScriptsTabLastFrame_ = true;

            const std::string curName = selectedScriptName_.empty() ? std::string("(none)") : selectedScriptName_;
            DrawScriptsTab(ctx, curName);
            ImGui::EndTabItem();
        } else {
            onScriptsTabLastFrame_ = false;
        }

        if (ImGui::BeginTabItem("Tools & Actions")) {
            DrawToolsTab(ctx);
            ImGui::EndTabItem();
        }

        ImGui::EndTabBar();
    }
    ImGui::EndChild();
}

void LuaConsolePlugin::DrawSplitterAndConsole(DrawCtx& ctx) {
    ImGui::InvisibleButton("##lua_script_log_split", ImVec2(ImGui::GetContentRegionAvail().x, ctx.kSplitGrabH));
    const bool splitHot = ImGui::IsItemHovered();
    const bool splitActive = ImGui::IsItemActive();
    if (splitHot || splitActive) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNS);
    }
    {
        // Visible splitter — `InvisibleButton` alone was unfindable, especially when the
        // window was docked short at the bottom and only a 6 px transparent strip remained
        // between editor and log.
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const ImVec2 rMin = ImGui::GetItemRectMin();
        const ImVec2 rMax = ImGui::GetItemRectMax();
        const ImU32 lineCol = ImGui::GetColorU32(splitActive ? ImGuiCol_SeparatorActive
                                                 : splitHot  ? ImGuiCol_SeparatorHovered
                                                             : ImGuiCol_Separator);
        const float midY = (rMin.y + rMax.y) * 0.5f;
        dl->AddLine(ImVec2(rMin.x + 4.0f, midY), ImVec2(rMax.x - 4.0f, midY), lineCol, 1.5f);
        const float cx = (rMin.x + rMax.x) * 0.5f;
        const ImU32 dotCol = ImGui::GetColorU32(splitHot || splitActive ? ImGuiCol_Text : ImGuiCol_TextDisabled);
        for (int i = -2; i <= 2; ++i) {
            dl->AddCircleFilled(ImVec2(cx + static_cast<float>(i) * 6.0f, midY), 1.5f, dotCol);
        }
    }
    // The divider moves with the mouse, or one step per ui.splitter.grow / ui.splitter.shrink while this
    // window has the keyboard.
    float splitDelta = 0.0f;
    // keyboard-equivalent: ui.splitter.grow, ui.splitter.shrink
    if (splitActive && ImGui::IsMouseDragging(ImGuiMouseButton_Left)) {
        splitDelta = ImGui::GetIO().MouseDelta.y;
    }
    const float splitStep = ImGui::GetTextLineHeightWithSpacing() * 2.0f;
    if (smatchet::ui::TakeGestureKeyForCurrentWindow(smatchet::ui::GestureKey::SplitterGrow)) {
        splitDelta += splitStep;
    }
    if (smatchet::ui::TakeGestureKeyForCurrentWindow(smatchet::ui::GestureKey::SplitterShrink)) {
        splitDelta -= splitStep;
    }
    if (splitDelta != 0.0f) {
        const float next = luaAutomationScriptPaneHeightPx_ + splitDelta;
        const float localMinLogH = ctx.onToolsTab ? ctx.kToolsLogH : ctx.kMinLogH;
        const float localMaxScriptH =
            (std::max)(ctx.kMinScriptH, ctx.splitStackTotalH - localMinLogH - ctx.kSplitGrabH);
        const float clamped = (std::min)(localMaxScriptH, (std::max)(ctx.kMinScriptH, next));
        if (std::fabs(clamped - luaAutomationScriptPaneHeightPx_) > 0.5f) {
            luaAutomationScriptPaneUserPx_ = clamped;
            luaAutomationScriptPaneHeightPx_ = clamped;
            SaveLuaLayoutDebounced(luaAutomationScriptPaneUserPx_);
        }
    }

    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.05f, 0.05f, 0.05f, 1.0f));
    const float logChildH = ImGui::GetContentRegionAvail().y;
    ImGui::BeginChild("##console_area", ImVec2(-1, logChildH),
                      ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding);
    console_.DrawPanelContents(true, -1.0f, true, false);
    ImGui::EndChild();
    ImGui::PopStyleColor();
}

void LuaConsolePlugin::OnDraw(AppController& app) {
    // Ahead of the window-hidden early-out below: a read kicked from OnEarlyInit (or while the
    // Scripting window was closed) must still be able to land — as must the retry of an early
    // init that ran before the scripts directory existed (#2144).
    RetryEarlyScriptLoadIfNeeded(app);
    PollScriptLoad(app);

    // Auto-open + focus the Scripting window when the background automation worker signals
    // a Lua error (set via scriptingWindowOpenRequested_ in AppController).
    if (app.ConsumeScriptingWindowRequest()) {
        g_ui.showLuaAutomationWindow = true;
        g_ui.requestLuaAutomationFocus = true;
    }

    if (!g_ui.showLuaAutomationWindow) {
        onScriptsTabLastFrame_ = false;
        app.DrawLuaWindows();
        return;
    }

    const bool wantFocus = g_ui.requestLuaAutomationFocus;
    if (wantFocus) {
        ImGui::SetNextWindowFocus();
    }

    if (!BeginLuaWindow(wantFocus)) {
        return;
    }

    DrawCtx ctx{app, (tabSel_ == 1), ImGui::GetContentRegionAvail().y, 6.0f, 72.0f, 80.0f, 56.0f};
    UpdateSplitLayout(ctx);
    DrawScriptPane(ctx);
    DrawSplitterAndConsole(ctx);

    ImGui::End();
    ImGui::PopStyleVar();

    app.DrawLuaWindows();
}
