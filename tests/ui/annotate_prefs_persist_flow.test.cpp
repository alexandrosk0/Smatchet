// annotate_prefs_persist_flow.test.cpp — bucket-E coverage for the Annotate
// Preferences tab's edit → persist → reload round-trip (follow-up "item 5"
// from the Annotate prefs cleanup; the last manual-residue verification after
// the N14 async-save cutover).
//
// What the data layer ALREADY covers (tests/Core/AnnotateAnalysisConfig.test.cpp,
// doctest): clamp, show_raw_callstack, multi-rule path_remaps Save/Load
// round-trip; plus a [high-risk] concurrent-write valid-JSON gate. What is NOT
// covered there is the UI-interaction → persistence → reload path, and in
// particular the N14 timing change: a prefs edit routes the save
// through a DETACHED worker thread (value-snapshot → ConfigManager::
// SaveAnnotateAnalysis), so persistence is ASYNCHRONOUS — the test must
// bounded-wait for the write to land, never assume a synchronous save.
//
// Drift warning — IF YOU CHANGE any of these host surfaces, UPDATE THE REPLICA /
// HOST-COUPLED CHECKS below to match:
//   - Source/Core/src/Ui/AnnotateAnalysisUi_Preferences.cpp:16-22
//       (PersistAnnotateCfg → ScheduleAnnotateConfigSaveDetached), and the
//       cl-cache commit site :181-190 (ChangelistCacheMaxEntries clamp).
//   - Source/Core/src/Ui/AnnotateAnalysisUi_Config.cpp:24-34
//       (ScheduleAnnotateConfigSaveDetached: value-snapshot + detached
//       std::thread → ConfigManager::SaveAnnotateAnalysis, catch-all swallow).
//   - Source/Core/src/Config/ConfigManager.cpp:463-532 (LoadAnnotateAnalysis,
//       incl. the [16,8192] cl_cache_max clamp) and :534+ (SaveAnnotateAnalysis).
//
// Why a TU-local replica of the detach (not a direct call into
// AnnotateInternal::ScheduleAnnotateConfigSaveDetached): that symbol lives
// behind AnnotateAnalysisUi_Internal.h, which `#define ImGui
// SmatchetLocalizedImGui` and pulls the full private AnnotateState type — not
// includable from a generic test TU without ODR / macro hazards. The replica
// here is a byte-faithful mirror of AnnotateAnalysisUi_Config.cpp:24-34: a
// value snapshot handed to a detached std::thread that calls the SAME static
// persistence seam (ConfigManager::SaveAnnotateAnalysis) the production path
// uses. The deterministic core therefore exercises the real Save/Load code +
// the real async timing; only the ~10-line thread-launch shim is mirrored, and
// the drift-warning above keeps it in lock-step.
//
// Host-coupling note (why NOT a temp-dir redirect): an earlier draft repointed
// ConfigManager::SetUserDataDirectory at a private temp dir for the test
// window. In the LIVE host process that races the UI thread's own config
// reads (the host briefly sees a config file missing all its keys) and made
// the engine frame loop flake (~1-in-4). The process-wide ConfigManager
// singleton must not be repointed mid-run. Instead we snapshot the host's
// real config-file BYTES, run the real Save/Load round-trip against the actual
// config path (single file — the host only ever sees a valid config with the
// `annotate_analysis.cl_cache_max` value transiently changed, which is benign
// and self-healing), then restore the original bytes verbatim. No dir swap, no
// missing-keys window.
//
// Two persistence variants (both deterministic, same seam); the other cases describe themselves below:
//   1. EditPersistsAndReloads (PRIMARY) — drive a replica Annotate cl-cache
//      InputText through the engine to an in-range value, fire the N14 detached
//      save on commit, bounded-wait for the file write, then InvalidateCache +
//      LoadAnnotateAnalysis and assert the reloaded value.
//   2. EditClampsThenPersists (SECONDARY) — same path with an over-max edit;
//      asserts the UI-layer clamp to 8192 round-trips (load also re-clamps, so
//      the value is stable).
// Both skip-with-log if the host config path can't be resolved/snapshotted
// (host-coupling guard).

#if defined(SMATCHET_BUILD_UI_TESTS)

#include "AppController.h"
#include "Commands/Scenarios/UiTestScenario.h" // SmatchetActiveUiTestAppController
#include "ConfigManager.h"
#include "DictationInsertionRouter.h"
#include "SmatchetLocalizedImGui.h" // ApplyPendingDictationReload
#include "SmatchetThemeIds.h"
#include "SmatchetUiSession.h"
#include "Ui/CppSyntaxHighlight.h"
#include "Ui/SmatchetTheme.h"
#include "_helpers/BucketEItem.h"

#include <ghc/filesystem.hpp>

#include "imgui.h"
#include "imgui_internal.h" // ImGuiWindow / GImGui->Windows
#include "imgui_te_context.h"
#include "imgui_te_engine.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <system_error>
#include <thread>

// Seams in Ui/AnnotateAnalysisUi_Preferences.cpp (SMATCHET_BUILD_UI_TESTS only).
extern "C" void SmatchetUiTestDrawAnnotatePerforceFields(IAppThreading* threading, const char* pickedPath);
extern "C" void SmatchetUiTestAnnotateP4ExeBegin(const char* path);
extern "C" void SmatchetUiTestAnnotateP4ExeEnd();
extern "C" const char* SmatchetUiTestAnnotateP4PickerStartDir();
extern "C" const char* SmatchetUiTestAnnotateP4Exe();
extern "C" const char* SmatchetUiTestAnnotateP4ExeVerdict();
extern "C" void SmatchetUiTestAnnotateP4ExeSetText(const char* text);
extern "C" void SmatchetUiTestDrawAnnotateAnalysisFields();
extern "C" void SmatchetUiTestAnnotateIgnoreBegin(const char* saved, const char* shown);
extern "C" void SmatchetUiTestAnnotateIgnoreEnd();
extern "C" int SmatchetUiTestAnnotateIgnoreCount();

namespace {

// --- Replica pref-form state ---------------------------------------------
//
// Mirrors the slice of AnnotateAnalysisUi AnnotateState relevant to the
// cl-cache InputInt commit path (AnnotateAnalysisUi_Preferences.cpp:181-190):
// an edit buffer + a save-fire counter. The persisted value lives in the real
// config file via the production Save/Load seam.

struct PersistState {
    char clCacheBuf[16] = {0}; // text edit buffer for the InputInt-equivalent field
    int saveCalls = 0;         // number of detached saves fired this run
    // Host config-file byte snapshot, captured at test start and restored at
    // end so the live host's real config is left byte-identical.
    std::string configPath;
    std::string savedBytes;
    bool savedHadFile = false;
    bool snapshotOk = false; // false → host-coupling skip
};

PersistState g_persistState;

bool ReadWholeFile(const std::string& path, std::string& out) {
    /* PILLAR2_WORKER_ONLY */ // est-latency: 1ms - test harness (TestFunc coroutine), not the product UI thread
    std::ifstream f(path, std::ios::binary);
    if (!f) {
        return false;
    }
    std::ostringstream ss;
    ss << f.rdbuf();
    out = ss.str();
    return true;
}

bool WriteWholeFile(const std::string& path, const std::string& bytes) {
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    if (!f) {
        return false;
    }
    if (!bytes.empty()) {
        f.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    }
    return static_cast<bool>(f);
}

// Snapshot the host config file bytes so the round-trip can be undone exactly.
bool BeginConfigSnapshot(PersistState& s) {
    s.configPath = ConfigManager::GetConfigPath();
    if (s.configPath.empty()) {
        return false;
    }
    s.savedBytes.clear();
    s.savedHadFile = ReadWholeFile(s.configPath, s.savedBytes);
    return true;
}

// Restore the host config file to its exact pre-test bytes (or remove it if it
// did not exist before) and drop the cache so the host re-reads the original.
void EndConfigSnapshot(PersistState& s) {
    if (s.savedHadFile) {
        WriteWholeFile(s.configPath, s.savedBytes);
    } else {
        std::remove(s.configPath.c_str());
    }
    ConfigManager::InvalidateCache();
}

// Byte-faithful mirror of AnnotateAnalysisUi_Config.cpp:24-34
// ScheduleAnnotateConfigSaveDetached — value-snapshot handed to a detached
// std::thread calling the SAME static persistence seam. Returns immediately;
// the caller bounded-waits on the file write.
void FireDetachedSaveReplica(const AnnotateAnalysisConfig& cfg) {
    AnnotateAnalysisConfig snapshot = cfg;
    std::thread([snapshot]() {
        try {
            ConfigManager::SaveAnnotateAnalysis(snapshot);
        } catch (...) { // catch-all-ok: mirrors the detached-worker swallow so a
                        // worker exit can't terminate the process.
        }
    }).detach();
}

// Bounded poll: re-hydrate from disk until the persisted cl-cache value equals
// `expected`, or the deadline elapses. Returns true if it landed. Mirrors the
// N14 reality that the save is asynchronous — never assumes it's done on
// return from the commit.
bool WaitForPersistedClCache(ImGuiTestContext* ctx, int expected, int timeoutMs) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    while (std::chrono::steady_clock::now() < deadline) {
        ConfigManager::InvalidateCache();
        if (ConfigManager::LoadAnnotateAnalysis().ChangelistCacheMaxEntries == expected) {
            return true;
        }
        ctx->Yield(); // keep the engine frame loop alive while the worker writes
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return false;
}

// Replica of the Annotate cl-cache InputInt commit (Preferences.cpp:181-190):
// edit-commit clamps into [16,8192], assigns the cfg field, and fires the
// detached save. Driven via a text buffer so the engine's KeyChars works
// uniformly; parses to int on commit like InputInt does. Reads the current
// config first (LoadAnnotateAnalysis) so only the cl-cache key changes.
void DrawPersistReplica(PersistState& s) {
    ImGui::SetNextWindowSize(ImVec2(360, 100), ImGuiCond_Appearing);
    if (ImGui::Begin("SmatchetTest::AnnotatePrefsPersist", nullptr,
                     ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoSavedSettings)) {
        ImGui::InputText("Changelist cache size", s.clCacheBuf, sizeof(s.clCacheBuf), ImGuiInputTextFlags_CharsDecimal);
        if (ImGui::IsItemDeactivatedAfterEdit()) {
            int v = std::atoi(s.clCacheBuf);
            v = (std::max)(16, (std::min)(8192, v)); // mirrors the production clamp
            AnnotateAnalysisConfig cfg = ConfigManager::LoadAnnotateAnalysis();
            cfg.ChangelistCacheMaxEntries = v;
            FireDetachedSaveReplica(cfg);
            ++s.saveCalls;
        }
    }
    ImGui::End();
}

// Shared body for both variants: drive a commit to `typed`, then bounded-wait
// for the persisted value to equal `expectPersisted`.
void RunEditPersistReload(ImGuiTestContext* ctx, const char* typed, int expectPersisted) {
    auto* s = static_cast<PersistState*>(ctx->Test->UserData);
    std::memset(s->clCacheBuf, 0, sizeof(s->clCacheBuf));
    s->saveCalls = 0;

    s->snapshotOk = BeginConfigSnapshot(*s);
    if (!s->snapshotOk) {
        ctx->LogInfo("SKIP: could not resolve/snapshot host config path (host-coupling)");
        return;
    }

    // Seed an on-disk pre-value DISTINCT from expectPersisted so the wait below can only succeed if
    // THIS edit's write actually lands — guards against a false positive where the value already
    // happened to be on disk from a prior run (CR: false-positive persistence check).
    {
        const int preValue = (expectPersisted != 64) ? 64 : 128; // in-range [16,8192], != expectPersisted
        AnnotateAnalysisConfig pre = ConfigManager::LoadAnnotateAnalysis();
        pre.ChangelistCacheMaxEntries = preValue;
        ConfigManager::SaveAnnotateAnalysis(pre);
        ConfigManager::InvalidateCache();
        IM_CHECK_EQ(ConfigManager::LoadAnnotateAnalysis().ChangelistCacheMaxEntries, preValue);
    }

    ctx->SetRef("SmatchetTest::AnnotatePrefsPersist");
    ctx->Yield();
    ctx->Yield();

    ctx->ItemClick("Changelist cache size");
    ctx->KeyChars(typed);
    ctx->KeyPress(ImGuiKey_Enter); // commit → IsItemDeactivatedAfterEdit fires the detached save
    ctx->Yield();
    IM_CHECK_EQ(s->saveCalls, 1);

    // N14: the save is on a detached worker — bounded-wait for it, never assume
    // it's already on disk.
    const bool landed = WaitForPersistedClCache(ctx, expectPersisted, /*timeoutMs=*/3000);
    IM_CHECK(landed);
    IM_CHECK_EQ(ConfigManager::LoadAnnotateAnalysis().ChangelistCacheMaxEntries, expectPersisted);

    EndConfigSnapshot(*s);
}

void RegisterEditPersistsAndReloadsVariant(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AnnotatePrefs", "EditPersistsAndReloads");
    t->UserData = &g_persistState;
    t->GuiFunc = [](ImGuiTestContext* ctx) { DrawPersistReplica(*static_cast<PersistState*>(ctx->Test->UserData)); };
    t->TestFunc = [](ImGuiTestContext* ctx) { RunEditPersistReload(ctx, "777", 777); };
}

void RegisterRealFormClampVariant(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AnnotatePrefs", "EditClampsThenPersists");
    t->UserData = &g_persistState;
    t->GuiFunc = [](ImGuiTestContext* ctx) { DrawPersistReplica(*static_cast<PersistState*>(ctx->Test->UserData)); };
    t->TestFunc = [](ImGuiTestContext* ctx) { RunEditPersistReload(ctx, "100000", 8192); };
}

// --- p4 executable row: existence check and Browse (INPUT_UX_AUDIT #82) ---------------------------------------
// The REAL Perforce block in a floating host, with the app as the worker host and a picker that answers a fixed
// path. A path with a folder that is not there reads "File not found" (checked on the worker, never this
// thread); Browse puts the picked file in the row and checks it in turn.
const char* const kMissingP4 = "C:/smatchet-ui-test-missing/p4.exe";
const char* const kPickedP4 = "C:/smatchet-ui-test-picked/p4.exe";

void SubmitPerforceHost(ImGuiTestContext*) {
    AppController* app = SmatchetActiveUiTestAppController();
    if (app == nullptr) {
        return;
    }
    ImGui::SetNextWindowSize(ImVec2(720.0f, 320.0f), ImGuiCond_Appearing);
    if (ImGui::Begin("SmatchetTest::AnnotatePerforceHost", nullptr, ImGuiWindowFlags_NoSavedSettings)) {
        SmatchetUiTestDrawAnnotatePerforceFields(app, kPickedP4);
    }
    ImGui::End();
}

template <typename Pred> bool YieldUntilTrue(ImGuiTestContext* ctx, Pred pred, int maxFrames) {
    for (int i = 0; i < maxFrames; ++i) {
        if (pred()) {
            return true;
        }
        ctx->Yield();
    }
    return pred();
}

bool VerdictStartsWith(const char* prefix) {
    return std::strncmp(SmatchetUiTestAnnotateP4ExeVerdict(), prefix, std::strlen(prefix)) == 0;
}

void RegisterExecutableRowCheck(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AnnotatePrefs", "ExecutableRowChecksPathAndBrowses");
    t->GuiFunc = SubmitPerforceHost;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (SmatchetActiveUiTestAppController() == nullptr) {
            ctx->LogInfo("SKIP: SmatchetActiveUiTestAppController() returned nullptr — app not booted");
            return;
        }
        SmatchetUiTestAnnotateP4ExeBegin(kMissingP4);
        ctx->SetRef("//SmatchetTest::AnnotatePerforceHost");
        const bool missing = YieldUntilTrue(ctx, [] { return VerdictStartsWith("File not found"); }, 600);
        IM_CHECK_NO_RET(missing);

        ctx->ItemClick("**/Browse...##p4exe");
        const bool picked =
            YieldUntilTrue(ctx, [] { return std::strcmp(SmatchetUiTestAnnotateP4Exe(), kPickedP4) == 0; }, 60);
        IM_CHECK_NO_RET(picked);
        // The saved path was not found, so the picker got no start folder (looking one up could hold the UI thread).
        IM_CHECK_STR_EQ_NO_RET(SmatchetUiTestAnnotateP4PickerStartDir(), "");
        const bool pickedChecked = YieldUntilTrue(
            ctx,
            [] {
                return VerdictStartsWith("File not found") &&
                       std::strstr(SmatchetUiTestAnnotateP4ExeVerdict(), "smatchet-ui-test-picked") != nullptr;
            },
            600);
        IM_CHECK_NO_RET(pickedChecked);

        // Unsaved text in the field: the verdict on the saved path is not shown next to it. Browse to the path that is
        // already saved puts that path back in the field.
        SmatchetUiTestAnnotateP4ExeSetText("not saved yet");
        IM_CHECK_STR_EQ_NO_RET(SmatchetUiTestAnnotateP4ExeVerdict(), "");
        ctx->ItemClick("**/Browse...##p4exe");
        ctx->Yield(2);
        IM_CHECK_NO_RET(VerdictStartsWith("File not found"));

        // A file the check found: Browse opens in its folder. A name other than p4 is found, never run.
        const ghc::filesystem::path dir = ghc::filesystem::temp_directory_path() / "smatchet-ui-test-p4-found";
        ghc::filesystem::create_directories(dir);
        const std::string found = (dir / "p4v.exe").string();
        std::ofstream(found) << "not a program";
        SmatchetUiTestAnnotateP4ExeBegin(found.c_str());
        IM_CHECK_NO_RET(YieldUntilTrue(ctx, [] { return VerdictStartsWith("Found."); }, 600));
        ctx->ItemClick("**/Browse...##p4exe");
        ctx->Yield(2);
        IM_CHECK_STR_EQ_NO_RET(SmatchetUiTestAnnotateP4PickerStartDir(), dir.string().c_str());
        std::error_code ec;
        ghc::filesystem::remove_all(dir, ec);
        SmatchetUiTestAnnotateP4ExeEnd();
    };
}

#if defined(SMATCHET_WITH_WHISPER)
// The REAL analysis settings. Text dictated into the ignore list is saved when the caret leaves the field, like typed
// text. A visit that changes nothing saves nothing, so a list longer than the field holds is not cut short.
void RegisterIgnoreListSavesDictation(ImGuiTestEngine* engine) {
    static std::string s_dictateBeforeDraw;
    static bool s_leaveBeforeDraw = false;
    // Another field drawn after the settings, whose own edit ends in the frame that shows the dictated text.
    static char s_other[16] = "other";
    static bool s_endOtherBeforeDraw = false;
    static bool s_otherEnded = false;
    static int s_countAsOtherEnded = 0;
    static ImGuiID s_otherId = 0;
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AnnotatePrefs", "IgnoreListSavesDictatedText");
    t->GuiFunc = [](ImGuiTestContext*) {
        // The desktop loop's order: the drained transcription splices, the reload runs, then the panels draw.
        if (!s_dictateBeforeDraw.empty()) {
            SmatchetLocalizedImGui::InsertDictatedText(s_dictateBeforeDraw);
            SmatchetLocalizedImGui::ApplyPendingDictationReload();
            s_dictateBeforeDraw.clear();
            if (s_endOtherBeforeDraw) {
                s_endOtherBeforeDraw = false;
                ImGui::SetActiveID(s_otherId, ImGui::FindWindowByName("SmatchetTest::AnnotateAnalysisHost"));
                ImGui::MarkItemEdited(s_otherId);
                ImGui::ClearActiveID();
            }
            if (s_leaveBeforeDraw) {
                s_leaveBeforeDraw = false;
                ImGui::ClearActiveID(); // as when a control drawn earlier takes the caret in this very frame
            }
        }
        ImGui::SetNextWindowSize(ImVec2(720.0f, 420.0f), ImGuiCond_Appearing);
        if (ImGui::Begin("SmatchetTest::AnnotateAnalysisHost", nullptr, ImGuiWindowFlags_NoSavedSettings)) {
            SmatchetUiTestDrawAnnotateAnalysisFields();
            ::ImGui::InputText("##Other", s_other, sizeof(s_other));
            s_otherId = ImGui::GetItemID();
            if (ImGui::IsItemDeactivatedAfterEdit() && !s_otherEnded) {
                s_otherEnded = true;
                s_countAsOtherEnded = SmatchetUiTestAnnotateIgnoreCount();
            }
        }
        ImGui::End();
    };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        SmatchetUiTestAnnotateIgnoreBegin("one,two,three", "one,two");
        ctx->SetRef("//SmatchetTest::AnnotateAnalysisHost");
        ctx->Yield(2);
        const char* const field = "Ignore keywords (comma or newline)";
        ctx->ItemClick(field);
        ctx->Yield(2);
        ctx->ItemClick("Max frames"); // leaves the field
        ctx->Yield(2);
        IM_CHECK_EQ_NO_RET(SmatchetUiTestAnnotateIgnoreCount(), 3); // untouched: the saved list stays

        ctx->ItemClick(field);
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_End);
        ctx->Yield(2);
        s_dictateBeforeDraw = ",four,five";
        ctx->Yield(2);
        IM_CHECK_EQ_NO_RET(SmatchetUiTestAnnotateIgnoreCount(), 3); // saved on leaving, not before
        ctx->ItemClick("Max frames");
        ctx->Yield(2);
        IM_CHECK_EQ_NO_RET(SmatchetUiTestAnnotateIgnoreCount(), 4); // one, two, four, five

        // Also when the caret leaves before the field has drawn the text once.
        ctx->ItemClick(field);
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_End);
        ctx->Yield(2);
        s_leaveBeforeDraw = true;
        s_dictateBeforeDraw = ",six";
        ctx->Yield(3);
        IM_CHECK_EQ_NO_RET(SmatchetUiTestAnnotateIgnoreCount(), 5);

        // And when the field has only the keyboard cursor, as after Esc: no edit is under way that could end later.
        ctx->ItemClick(field);
        ctx->KeyPress(ImGuiKey_Escape);
        ctx->Yield(2);
        IM_CHECK_EQ_NO_RET(ImGui::GetActiveID(), 0u);
        IM_CHECK_EQ_NO_RET(ImGui::GetFocusID(), ctx->GetID(field));
        s_dictateBeforeDraw = ",seven";
        ctx->Yield(3);
        IM_CHECK_EQ_NO_RET(SmatchetUiTestAnnotateIgnoreCount(), 6);

        // When another field's edit ends in that frame, both are reported: the other first, the dictated one after it.
        s_otherEnded = false;
        s_endOtherBeforeDraw = true;
        s_dictateBeforeDraw = ",eight";
        ctx->Yield(4);
        IM_CHECK_NO_RET(s_otherEnded);
        IM_CHECK_EQ_NO_RET(s_countAsOtherEnded, 6);
        IM_CHECK_EQ_NO_RET(SmatchetUiTestAnnotateIgnoreCount(), 7);
        SmatchetUiTestAnnotateIgnoreEnd();
    };
}
#endif

// --- "Show Raw Text": the read-only coloured view against the editable box ------------------------------------
// The REAL Annotate window. The raw view has no input to type into; the table view has the editable box, and the
// text typed there survives the round trip.
const char* const kAnnotateWindow = "//Annotate###AnnotateAnalysisModal";
const char* const kShowRaw = "**/Show Raw Text";
const char* const kShowTable = "**/Show Table";
const char* const kEditableBox = "**/##callstackpaste";

bool HasVertexColour(const ImDrawList& list, const float (&rgba)[4]) {
    const ImU32 want = ImGui::ColorConvertFloat4ToU32(ImVec4(rgba[0], rgba[1], rgba[2], rgba[3]));
    return std::any_of(list.VtxBuffer.begin(), list.VtxBuffer.end(),
                       [want](const ImDrawVert& v) { return v.col == want; });
}

// The raw view's scroll area, or null while it is not on screen.
const ImGuiWindow* RawView() {
    for (const ImGuiWindow* w : ImGui::GetCurrentContext()->Windows) {
        if (w->WasActive && std::strstr(w->Name, "##rawcs_scroll") != nullptr) {
            return w;
        }
    }
    return nullptr;
}

// A callstack row paints its method in the keyword colour and its file name in the number colour.
bool RawViewColoured() {
    const ImGuiWindow* raw = RawView();
    const SmatchetThemeSyntaxColors want = SmatchetTheme::BuildSyntaxColorsForTheme(g_ui.cfg.Theme);
    return raw != nullptr && HasVertexColour(*raw->DrawList, want.Keyword) &&
           HasVertexColour(*raw->DrawList, want.Number);
}

std::string EditableBoxText(ImGuiTestContext* ctx) {
    ctx->ItemClick(kEditableBox);
    const ImGuiInputTextState& state = ImGui::GetCurrentContext()->InputTextState;
    return std::string(state.TextA.Data, static_cast<std::size_t>(state.TextLen));
}

// Not ItemInputValue: that ends with Enter, which adds a line to a multiline box.
void ReplaceEditableBoxText(ImGuiTestContext* ctx, const std::string& text) {
    ctx->ItemClick(kEditableBox);
    ctx->KeyCharsReplace(text.c_str());
    ctx->Yield();
}

bool SwitchCallstackView(ImGuiTestContext* ctx, bool raw) {
    if (!smatchet_tests::RequireItem(ctx, raw ? kShowRaw : kShowTable)) {
        return false;
    }
    ctx->ItemClick(raw ? kShowRaw : kShowTable);
    return smatchet_tests::RequireItem(ctx, raw ? kShowTable : kShowRaw);
}

void RegisterRawViewIsReadOnly(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AnnotatePrefs", "RawCallstackViewIsReadOnly");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        const bool savedOpen = g_ui.showAnnotateAnalysis;
        g_ui.showAnnotateAnalysis = true;
        ctx->SetRef(kAnnotateWindow);
        ctx->Yield(3);
        ctx->WindowFocus("");
        const bool startedRaw = ctx->ItemExists(kShowTable);
        if (startedRaw ? SwitchCallstackView(ctx, false) : smatchet_tests::RequireItem(ctx, kShowRaw)) {
            const std::string original = EditableBoxText(ctx);
            const std::string typed = "Game!AActor::Tick() [Actor.cpp:42]";
            ReplaceEditableBoxText(ctx, typed);

            // Collect, put the view and the text back, then check: a failed check stops the engine finding items.
            const bool rawBefore = RawView() != nullptr;
            const bool toRaw = SwitchCallstackView(ctx, true);
            ctx->Yield(2);
            const bool rawShown = RawView() != nullptr;
            const bool rawColoured = RawViewColoured();
            const bool editableInRaw = ctx->ItemExists(kEditableBox);
            const bool toTable = SwitchCallstackView(ctx, false);
            ctx->Yield(2);
            const bool rawAfter = RawView() != nullptr;
            const std::string kept = EditableBoxText(ctx);
            ReplaceEditableBoxText(ctx, original);
            if (startedRaw) {
                SwitchCallstackView(ctx, true);
            }

            IM_CHECK_NO_RET(toRaw);
            IM_CHECK_NO_RET(toTable);
            IM_CHECK_NO_RET(!rawBefore);
            IM_CHECK_NO_RET(rawShown);
            IM_CHECK_NO_RET(rawColoured);
            IM_CHECK_NO_RET(!editableInRaw);
            IM_CHECK_NO_RET(!rawAfter);
            IM_CHECK_STR_EQ_NO_RET(kept.c_str(), typed.c_str());
        }
        g_ui.showAnnotateAnalysis = savedOpen;
        ctx->Yield(2);
    };
}

// --- Every theme's syntax colours reach the draw list ----------------------------------------------------------
// The host applies each theme as a user's pick would, and the coloured C++ line drawn under it must hold vertices
// in that theme's own keyword, number and comment colours.
struct SyntaxPaint {
    ThemeId theme = ThemeId::SmatchetDark;
    bool keyword = false;
    bool number = false;
    bool comment = false;
};
SyntaxPaint g_syntaxPaint;

void DrawSyntaxLine(ImGuiTestContext*) {
    ImGui::SetNextWindowSize(ImVec2(480.0f, 80.0f), ImGuiCond_Always);
    if (ImGui::Begin("SmatchetTest::ThemeSyntaxPaint", nullptr,
                     ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoSavedSettings)) {
        DrawColoredCppLine("return 42; // note");
        const SmatchetThemeSyntaxColors want = SmatchetTheme::BuildSyntaxColorsForTheme(g_syntaxPaint.theme);
        const ImDrawList& list = *ImGui::GetWindowDrawList();
        g_syntaxPaint.keyword = HasVertexColour(list, want.Keyword);
        g_syntaxPaint.number = HasVertexColour(list, want.Number);
        g_syntaxPaint.comment = HasVertexColour(list, want.Comment);
    }
    ImGui::End();
}

void RegisterThemeSyntaxPaint(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AnnotatePrefs", "EveryThemePaintsItsSyntaxColours");
    t->GuiFunc = DrawSyntaxLine;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        const ThemeId saved = g_ui.cfg.Theme;
        // SmatchetDark, ModernDark and ImGuiDefaultDark share one syntax palette, so each follows a theme with
        // another: a theme that failed to set its colours would keep that one's.
        for (const ThemeId theme :
             {ThemeId::Vs2022Dark, ThemeId::SmatchetDark, ThemeId::Vs2022Light, ThemeId::ModernDark,
              ThemeId::HighContrast, ThemeId::ImGuiDefaultDark, ThemeId::NortonCommander}) {
            g_syntaxPaint.theme = theme;
            g_ui.cfg.Theme = theme; // the main menu's theme pick
            ctx->Yield(3);
            ctx->LogInfo("theme %d", static_cast<int>(theme));
            IM_CHECK_NO_RET(g_syntaxPaint.keyword);
            IM_CHECK_NO_RET(g_syntaxPaint.number);
            IM_CHECK_NO_RET(g_syntaxPaint.comment);
        }
        g_ui.cfg.Theme = saved;
        ctx->Yield(2);
    };
}

} // namespace

extern "C" void SmatchetRegisterAnnotatePrefsPersistFlowTests(ImGuiTestEngine* engine) {
    RegisterEditPersistsAndReloadsVariant(engine);
    RegisterRealFormClampVariant(engine);
    RegisterExecutableRowCheck(engine);
#if defined(SMATCHET_WITH_WHISPER)
    RegisterIgnoreListSavesDictation(engine);
#endif
    RegisterRawViewIsReadOnly(engine);
    RegisterThemeSyntaxPaint(engine);
}

#endif // SMATCHET_BUILD_UI_TESTS
