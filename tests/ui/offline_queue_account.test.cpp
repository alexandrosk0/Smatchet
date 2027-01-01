// offline_queue_account.test.cpp - bucket-E for "Send with the current key" in the Offline Queue panel: which queued
// Linear rows offer it, what the confirmation shows, and that nothing is sent once the key, the account or the row is
// not the confirmed one. The host pane is the Jira fixture's, so no live pane ever replays the Linear rows: what the
// button did stays in the queue to be read. Run by scripts/dev/test-ui-offline-conflict-modal.sh.

#if defined(SMATCHET_BUILD_UI_TESTS)

#include "AppController.h"
#include "Commands/Scenarios/UiTestScenario.h"
#include "Config/CacheBackendKeyPure.h"
#include "DraftStore.h"
#include "GridContextDepsAdapter.h"
#include "GridPane.h"
#include "ISyncCache.h"
#include "IssueDraft.h"
#include "LeftViewHistoryService.h"
#include "LinearAccount.h"
#include "PendingActionPolicyPure.h"
#include "SmatchetCommentsModalUi.h"
#include "SmatchetGridUiSupport.h"
#include "SmatchetLocalization.h"
#include "SmatchetToast.h"
#include "SmatchetUI.h"
#include "SmatchetUiSession.h"
#include "Sync/HeldRowSend.h"
#include "Ui/SmatchetOfflineQueueAccountUi.h"
#include "ToastHistoryTestHelpers.h"
#include "UiTestWriteScope.h"

#include "prefs_test_fixture.h"
#include <nlohmann/json.hpp>
#include "imgui.h"
#include "imgui_internal.h"
#include "imgui_te_context.h"
#include "imgui_te_engine.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <future>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace {

namespace account_ui = SmatchetOfflineQueueAccountUi;
using smatchet::cache_keys::QueuedHold;

const char* const kHost = "Smatchet - Active Project";
const char* const kDialog = "Send this change?##heldaccount";
const char* const kNotSent = "Not sent";

bool YieldUntil(ImGuiTestContext* ctx, const std::function<bool()>& pred, int maxFrames = 300) {
    for (int i = 0; i < maxFrames; ++i) {
        ctx->Yield();
        if (pred()) {
            return true;
        }
    }
    return false;
}

bool EnvSet(const char* name) {
#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4996) // getenv: cross-platform; _dupenv_s is MSVC-only
#endif
    const bool set = std::getenv(name) != nullptr;
#ifdef _MSC_VER
#pragma warning(pop)
#endif
    return set;
}

bool WindowIsLive(const char* title) {
    const ImGuiWindow* const window = ImGui::FindWindowByName(title);
    return window != nullptr && window->Active;
}

/// Brings the buttons of the comments' table into view. They are its last column, which a narrow window (a 1024-pixel
/// CI desktop) cuts off, and a cell that is cut off is no item the engine can find.
bool ScrollToActionButtons(ImGuiTestContext* ctx) {
    ctx->Yield(2);                                       // a row queued just now is drawn first
    ctx->ScrollToX("//Smatchet - Active Project", 0.0f); // an earlier click may have moved the pane sideways
    ctx->ScrollToBottom("//Smatchet - Active Project");
    ctx->Yield(2); // a table outside the pane is not drawn
    for (ImGuiWindow* const window : GImGui->Windows) {
        if (window->WasActive && std::strstr(window->Name, "pendingActionsTbl") != nullptr) {
            ImGui::SetScrollX(window, window->ScrollMax.x);
            ctx->Yield(2);
            return ctx->ItemExists("**/Discard");
        }
    }
    return false;
}

/// Opens the menu of the row `ref`. Not ItemClick: it aims at the middle of the row, which spans the scrolled-out
/// columns too, and in a narrow window that point is past the table's right edge.
void OpenRowMenu(ImGuiTestContext* ctx, const char* ref) {
    ctx->ScrollToItemY(ref);
    const ImGuiTestItemInfo row = ctx->ItemInfo(ref);
    IM_CHECK(row.ID != 0 && row.Window != nullptr);
    ImRect visible = row.RectClipped;
    visible.ClipWith(row.Window->InnerClipRect);
    ctx->MouseMoveToPos(visible.GetCenter());
    ctx->Yield();
    IM_CHECK_NO_RET(GImGui->HoveredId == row.ID);
    ctx->MouseClick(ImGuiMouseButton_Right);
    ctx->Yield(2);
}

bool DialogIsOpen() { return !account_ui::QuestionForTest().Subject.empty(); }

smatchet::linear_account::LinearAccount Account(const std::string& key, const std::string& workspace,
                                                const std::string& user) {
    smatchet::linear_account::LinearAccount account;
    account.KeyHash = smatchet::linear_account::KeyHashOf(key);
    account.Host = "api.linear.app";
    account.WorkspaceHash = smatchet::linear_account::IdHashOf("workspace", workspace);
    account.UserHash = smatchet::linear_account::IdHashOf("user", user);
    account.WorkspaceName = workspace;
    return account;
}

/// The live host pane, with Linear settings whose key is known, saved and live, and empty queues of its own. The
/// previous settings and the test's rows are gone again afterwards.
class LinearQueue {
  public:
    explicit LinearQueue(ImGuiTestContext* ctx) : m_ctx(ctx), m_app(SmatchetActiveUiTestAppController()) {
        if (!EnvSet("SMATCHET_TEST_JIRA_BACKEND_FIXTURE") || !EnvSet("SMATCHET_UITEST_WITH_LOCAL_CACHE")) {
            if (EnvSet("SMATCHET_UITEST_REQUIRE_LOCAL_CACHE")) {
                IM_ERRORF("%s", "required gate missing: this group needs the fixture and the local cache");
            } else {
                ctx->LogInfo("SKIP: needs SMATCHET_TEST_JIRA_BACKEND_FIXTURE and SMATCHET_UITEST_WITH_LOCAL_CACHE");
            }
            return;
        }
        IM_CHECK_NO_RET(m_app != nullptr);
        if (m_app == nullptr) {
            return;
        }
        g_ui.cfg.WhisperSetupCompleted = true; // its banner would cover the queue
        g_ui.showNotificationCenterWindow = false;
        m_app->SyncWithBackend();
        IM_CHECK_NO_RET(YieldUntil(ctx, [this] { return !m_app->IsSyncPendingOrActive(); }));
        m_live = YieldUntil(ctx, [] {
            g_ui.requestActiveProjectFocus = true;
            return WindowIsLive(kHost);
        });
        IM_CHECK_NO_RET(m_live);
        m_cache = m_app->SyncCacheShared();
        IM_CHECK_NO_RET(m_cache != nullptr);
        m_live = m_live && m_cache != nullptr;
        m_saved = ConfigManager::Load();
        m_uiSaved = g_ui.cfg;
        IM_CHECK_NO_RET(ConfigManager::RememberLinearAccount(Account("uitest-key", "Acme", "user-1")));
        IM_CHECK_NO_RET(ConfigManager::RememberLinearAccount(Account("uitest-other", "Acme", "user-2")));
        SaveKey("uitest-key");
        ShowKey("uitest-key");
        SmatchetToastManager::Instance().DismissAllLive();
        ctx->Yield(2);
    }

    ~LinearQueue() {
        if (!m_live) {
            return;
        }
        if (DialogIsOpen()) {
            m_ctx->SetRef(kDialog);
            m_ctx->ItemClick("Cancel");
        }
        for (const PendingCreate& row : m_cache->LoadPendingCreates()) {
            m_cache->DeletePendingCreate(row.Id);
        }
        for (const PendingFieldEditRecord& row : m_cache->LoadPendingFieldEdits()) {
            m_cache->DeletePendingFieldEdit(row.Id);
        }
        for (const PendingActionRecord& row : m_cache->LoadPendingActions()) {
            m_cache->DeletePendingAction(row.Id);
        }
        m_app->RetryOfflineQueuesNow();
        ConfigManager::Save(m_saved);
        g_ui.cfg = m_uiSaved;
        g_ui.requestActiveProjectFocus = false;
        SmatchetToastManager::Instance().DismissAllLive();
        m_ctx->Yield(2);
    }
    LinearQueue(const LinearQueue&) = delete;
    LinearQueue& operator=(const LinearQueue&) = delete;

    bool Ready() const { return m_live; }
    ISyncCache& Cache() { return *m_cache; }
    AppController& App() { return *m_app; }

    /// The key in the settings file, which a worker reads.
    static void SaveKey(const std::string& key) {
        TrackerConfig cfg = ConfigManager::Load();
        SetKey(cfg, key);
        ConfigManager::Save(cfg);
    }
    /// The key the windows use.
    static void ShowKey(const std::string& key) {
        g_ui.cfg.LinearAccounts = ConfigManager::Load().LinearAccounts;
        SetKey(g_ui.cfg, key);
    }

    /// Queues a title change as an older version did, with `mark` as its account, and waits until the panel lists it.
    std::int64_t QueueEdit(const std::string& mark) {
        const std::int64_t id = m_cache->EnqueuePendingFieldEdit(
            OlderKey(), "ENG-7", "summary", R"({"title":"the queued title"})", "", "", false, mark);
        Show([this, id] { return Hold(SyncQueue::FieldEdits, id) != QueuedHold::None; });
        return id;
    }

    void Show(const std::function<bool()>& shown) {
        m_app->RetryOfflineQueuesNow();
        IM_CHECK_NO_RET(YieldUntil(m_ctx, shown));
        m_ctx->SetRef(kHost);
    }

    QueuedHold Hold(SyncQueue queue, std::int64_t id) const { return account_ui::HoldOf(queue, id); }

    bool ListsAction(std::int64_t id) const {
        const std::shared_ptr<const PendingActionsSnapshot> now = m_app->GetPendingActionsSnapshot();
        return std::any_of(now->Pending.begin(), now->Pending.end(),
                           [id](const PendingActionRecord& row) { return row.Id == id; });
    }

    static std::string OlderKey() { return smatchet::cache_keys::UnprovenLinearCacheKey(g_ui.cfg); }
    static std::string WorkspaceKey() { return smatchet::cache_keys::ResolvePaneCacheKey(g_ui.cfg, "Linear"); }

    PendingFieldEditRecord Edit() {
        const std::vector<PendingFieldEditRecord> rows = m_cache->LoadPendingFieldEdits();
        IM_CHECK_NO_RET(rows.size() == 1u);
        return rows.size() == 1u ? rows[0] : PendingFieldEditRecord();
    }

    /// Clicks the row's button and waits for the question.
    bool Ask() {
        m_ctx->SetRef(kHost);
        m_ctx->ItemClick("**/Send...##held");
        const bool open = YieldUntil(m_ctx, [] { return DialogIsOpen() && WindowIsLive(kDialog); }, 60);
        IM_CHECK_NO_RET(open);
        m_ctx->SetRef(kDialog);
        return open;
    }

  private:
    static void SetKey(TrackerConfig& cfg, const std::string& key) {
        cfg.LinearTeamKey = "ENG";
        cfg.LinearApiKey = key;
    }

    BucketE::UiTestWriteScope m_writable;
    ImGuiTestContext* m_ctx;
    AppController* m_app;
    std::shared_ptr<ISyncCache> m_cache;
    TrackerConfig m_saved;
    TrackerConfig m_uiSaved;
    bool m_live = false;
};

/// True once the toast with this text is up and the question is closed.
bool Refused(ImGuiTestContext* ctx, const char* text) {
    return YieldUntil(ctx, [text] {
        return !DialogIsOpen() && !WindowIsLive(kDialog) && SmatchetToastManager::Instance().HasLive(kNotSent, text);
    });
}

const char* const kAccountChanged = "The Linear key or account changed. Nothing was sent.";
const char* const kRowGone = "This change was modified or removed meanwhile. Nothing was sent.";

void RegisterConfirmSends(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "OfflineQueueAccount", "Edit_AsksFirstAndThenBelongsToTheCurrentAccount");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        LinearQueue queue(ctx);
        if (!queue.Ready()) {
            return;
        }
        const std::int64_t id = queue.QueueEdit("");
        IM_CHECK_NO_RET(queue.Hold(SyncQueue::FieldEdits, id) == QueuedHold::UnknownAccount);
        if (!queue.Ask()) {
            return;
        }
        const account_ui::QuestionShown shown = account_ui::QuestionForTest();
        IM_CHECK_STR_EQ_NO_RET(shown.Workspace.c_str(), "Acme");
        IM_CHECK_STR_EQ_NO_RET(shown.Subject.c_str(), "ENG-7");
        IM_CHECK_STR_EQ_NO_RET(shown.Value.c_str(), "summary: the queued title");

        ctx->KeyPress(ImGuiKey_Enter); // the keyboard starts on Cancel
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return !DialogIsOpen(); }, 60));
        ctx->Yield(10);
        IM_CHECK_STR_EQ_NO_RET(queue.Edit().BackendKey.c_str(), LinearQueue::OlderKey().c_str());

        if (!queue.Ask()) {
            return;
        }
        ctx->ItemClick("Send");
        const std::string workspace = LinearQueue::WorkspaceKey();
        IM_CHECK_NO_RET(YieldUntil(ctx, [&] { return queue.Edit().BackendKey == workspace; }));
        IM_CHECK_NO_RET(queue.Edit().QueuedAccount == smatchet::cache_keys::QueuedAccountMark(g_ui.cfg, workspace));
        IM_CHECK_NO_RET(YieldUntil(ctx, [&] { return queue.Hold(SyncQueue::FieldEdits, id) == QueuedHold::None; }));
        ctx->SetRef(kHost);
        IM_CHECK_NO_RET(!ctx->ItemExists("**/Send...##held"));
    };
}

void RegisterChangeWhileOpen(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "OfflineQueueAccount", "KeyOrRowChangedWhileAsking_NothingIsSent");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        LinearQueue queue(ctx);
        if (!queue.Ready()) {
            return;
        }
        const std::int64_t id = queue.QueueEdit("");
        const std::string before = LinearQueue::OlderKey();
        // The windows know the new key: the question closes by itself.
        if (!queue.Ask()) {
            return;
        }
        LinearQueue::ShowKey("uitest-other");
        IM_CHECK_NO_RET(Refused(ctx, kAccountChanged));
        LinearQueue::ShowKey("uitest-key");
        SmatchetToastManager::Instance().DismissAllLive();
        ctx->Yield(2);

        // Only the settings file does: the worker refuses.
        if (!queue.Ask()) {
            return;
        }
        LinearQueue::SaveKey("uitest-other");
        ctx->ItemClick("Send");
        IM_CHECK_NO_RET(Refused(ctx, kAccountChanged));
        LinearQueue::SaveKey("uitest-key");
        IM_CHECK_STR_EQ_NO_RET(queue.Edit().BackendKey.c_str(), before.c_str());
        IM_CHECK_NO_RET(queue.Edit().QueuedAccount.empty());
        SmatchetToastManager::Instance().DismissAllLive();
        ctx->Yield(2);

        // The row went while the question was open.
        if (!queue.Ask()) {
            return;
        }
        queue.Cache().DeletePendingFieldEdit(id);
        ctx->ItemClick("Send");
        IM_CHECK_NO_RET(Refused(ctx, kRowGone));
        IM_CHECK_NO_RET(queue.Cache().LoadPendingFieldEdits().empty());
    };
}

void RegisterWhichRowsOffer(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "OfflineQueueAccount", "OnlyAnUnknownAccountIsOffered");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        LinearQueue queue(ctx);
        if (!queue.Ready()) {
            return;
        }
        // Another user of the workspace wrote it: held, without a button.
        TrackerConfig other = g_ui.cfg;
        other.LinearApiKey = "uitest-other";
        const std::string workspace = LinearQueue::WorkspaceKey();
        const std::int64_t others =
            queue.Cache().EnqueuePendingFieldEdit(workspace, "ENG-8", "summary", R"({"title":"x"})", "", "", false,
                                                  smatchet::cache_keys::QueuedAccountMark(other, workspace));
        queue.Show([&] { return queue.Hold(SyncQueue::FieldEdits, others) == QueuedHold::OtherUser; });
        ctx->Yield(2);
        IM_CHECK_NO_RET(ctx->ItemExists("**/Held"));
        IM_CHECK_NO_RET(!ctx->ItemExists("**/Send...##held"));
        queue.Cache().DeletePendingFieldEdit(others);

        // Nobody asked Linear about the key yet: the button is there and does nothing.
        const std::int64_t id = queue.QueueEdit("");
        LinearQueue::ShowKey("uitest-new");
        IM_CHECK_NO_RET(
            YieldUntil(ctx, [&] { return queue.Hold(SyncQueue::FieldEdits, id) == QueuedHold::NotIdentifiedYet; }));
        ctx->Yield(2);
        const ImGuiTestItemInfo button = ctx->ItemInfo("**/Send...##held");
        IM_CHECK_NO_RET(button.ID != 0);
        IM_CHECK_NO_RET((button.ItemFlags & ImGuiItemFlags_Disabled) != 0);
        IM_CHECK_NO_RET(ctx->ItemExists("**/Waiting"));
    };
}

void RegisterCommentAndCreate(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "OfflineQueueAccount", "CommentAndCreate_AreAskedTheSameWay");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        LinearQueue queue(ctx);
        if (!queue.Ready()) {
            return;
        }
        const std::string workspace = LinearQueue::WorkspaceKey();
        const std::string mark = smatchet::cache_keys::QueuedAccountMark(g_ui.cfg, workspace);
        const std::int64_t comment = queue.Cache().EnqueuePendingAction(
            LinearQueue::OlderKey(), "comment_add", "ENG-9",
            smatchet::pendingaction::BuildCommentActionPayload("a queued comment", 1), PendingActionState::kPending);
        queue.Show([&] { return queue.Hold(SyncQueue::Actions, comment) == QueuedHold::UnknownAccount; });
        IM_CHECK_NO_RET(ScrollToActionButtons(ctx));
        if (queue.Ask()) {
            IM_CHECK_STR_EQ_NO_RET(account_ui::QuestionForTest().Subject.c_str(), "ENG-9");
            IM_CHECK_STR_EQ_NO_RET(account_ui::QuestionForTest().Value.c_str(), "a queued comment");
            ctx->ItemClick("Send");
            IM_CHECK_NO_RET(
                YieldUntil(ctx, [&] { return queue.Hold(SyncQueue::Actions, comment) == QueuedHold::None; }));
            const std::vector<PendingActionRecord> rows = queue.Cache().LoadPendingActions();
            IM_CHECK_NO_RET(rows.size() == 1u && rows[0].BackendKey == workspace &&
                            smatchet::pendingaction::QueuedAccountOf(rows[0].PayloadJson) == mark);
        }

        IssueDraft draft;
        draft.ProjectKey = "ENG";
        draft.FieldValues["summary"] = "a queued issue";
        const std::int64_t create =
            queue.Cache().EnqueuePendingCreate(LinearQueue::OlderKey(), IssueDraftHelpers::ToJson(draft));
        queue.Show([&] { return queue.Hold(SyncQueue::Creates, create) == QueuedHold::UnknownAccount; });
        if (queue.Ask()) {
            IM_CHECK_STR_EQ_NO_RET(account_ui::QuestionForTest().Subject.c_str(), "ENG");
            IM_CHECK_STR_EQ_NO_RET(account_ui::QuestionForTest().Value.c_str(), "summary: a queued issue");
            ctx->ItemClick("Send");
            IM_CHECK_NO_RET(
                YieldUntil(ctx, [&] { return queue.Hold(SyncQueue::Creates, create) == QueuedHold::None; }));
            const std::vector<PendingCreate> rows = queue.Cache().LoadPendingCreates();
            IM_CHECK_NO_RET(rows.size() == 1u && rows[0].BackendKey == workspace &&
                            rows[0].Payload.find(mark) != std::string::npos);
        }
    };
}

void RegisterNeverHalfShown(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "OfflineQueueAccount", "WhatCannotBeShownOrMayHaveArrived_IsNotSent");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        LinearQueue queue(ctx);
        if (!queue.Ready()) {
            return;
        }
        // A status known by its id only: the button is there and does nothing.
        const std::int64_t status = queue.Cache().EnqueuePendingFieldEdit(
            LinearQueue::OlderKey(), "ENG-7", "status", R"({"stateId":"0f0e0d0c-1111-2222-3333-444455556666"})", "", "",
            false, "");
        queue.Show([&] { return queue.Hold(SyncQueue::FieldEdits, status) == QueuedHold::UnknownAccount; });
        ctx->Yield(2);
        const ImGuiTestItemInfo button = ctx->ItemInfo("**/Send...##held");
        IM_CHECK_NO_RET(button.ID != 0);
        IM_CHECK_NO_RET((button.ItemFlags & ImGuiItemFlags_Disabled) != 0);

        // Once it is in conflict, that is resolved first.
        queue.Cache().MarkFieldEditConflict(status, R"({"kind":"scalar","mine":"5","theirs":"8"})");
        queue.Show([&] { return queue.Hold(SyncQueue::FieldEdits, status) == QueuedHold::None; });
        ctx->Yield(2);
        IM_CHECK_NO_RET(!ctx->ItemExists("**/Send...##held"));

        // A comment that may have arrived is never offered again under another account.
        const std::int64_t comment = queue.Cache().EnqueuePendingAction(
            LinearQueue::OlderKey(), "comment_add", "ENG-9",
            smatchet::pendingaction::BuildCommentActionPayload("a comment", 1), PendingActionState::kAmbiguous);
        queue.Show([&] { return queue.ListsAction(comment); });
        IM_CHECK_NO_RET(ScrollToActionButtons(ctx));
        IM_CHECK_NO_RET(queue.Hold(SyncQueue::Actions, comment) == QueuedHold::None);
        IM_CHECK_NO_RET(!ctx->ItemExists("**/Send...##held"));

        // Nor is a create that is being sent, or was cut off.
        IssueDraft draft;
        draft.ProjectKey = "ENG";
        draft.FieldValues["summary"] = "a new issue";
        const std::int64_t create =
            queue.Cache().EnqueuePendingCreate(LinearQueue::OlderKey(), IssueDraftHelpers::ToJson(draft));
        queue.Show([&] { return queue.Hold(SyncQueue::Creates, create) == QueuedHold::UnknownAccount; });
        ctx->Yield(2);
        IM_CHECK_NO_RET(ctx->ItemExists("**/Send...##held")); // in view, so that the check below means something
        IM_CHECK_NO_RET(queue.Cache().ClaimPendingCreate(create));
        queue.Show([&] { return queue.Hold(SyncQueue::Creates, create) == QueuedHold::None; });
        ctx->Yield(2);
        IM_CHECK_NO_RET(!ctx->ItemExists("**/Send...##held"));
    };
}

void RegisterUpdateByMenu(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "OfflineQueueAccount", "QueuedUpdate_NamesItsIssue_FromTheRowMenu");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        LinearQueue queue(ctx);
        if (!queue.Ready()) {
            return;
        }
        IssueDraft draft; // as the bulk import queues a row with an issue key
        draft.ProjectKey = "ENG";
        draft.ExistingIssueKey = "ENG-42";
        draft.FieldValues["summary"] = "a new title";
        draft.FieldValues["description"] = "a new text";
        const std::int64_t id =
            queue.Cache().EnqueuePendingCreate(LinearQueue::OlderKey(), IssueDraftHelpers::ToJson(draft));
        queue.Show([&] { return queue.Hold(SyncQueue::Creates, id) == QueuedHold::UnknownAccount; });
        ctx->Yield(2);
        OpenRowMenu(ctx, "**/Held");
        ctx->SetRef("//$FOCUSED");
        ctx->ItemClick("###sendheld");
        const bool open = YieldUntil(ctx, [] { return DialogIsOpen() && WindowIsLive(kDialog); }, 60);
        IM_CHECK_NO_RET(open);
        IM_CHECK_STR_EQ_NO_RET(account_ui::QuestionForTest().Subject.c_str(), "ENG-42");
        IM_CHECK_STR_EQ_NO_RET(account_ui::QuestionForTest().Value.c_str(),
                               "summary: a new title\ndescription: a new text");
    };
}

void RegisterFrench(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "OfflineQueueAccount", "French_AsksAndSends");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        LinearQueue queue(ctx);
        if (!queue.Ready()) {
            return;
        }
        const std::int64_t id = queue.QueueEdit("");
        SmatchetLocalization::SetLanguageWithoutOverrides("fr");
        const std::string host = SmatchetLocalization::WindowTitleFromSource(kHost);
        const std::string dialog = SmatchetLocalization::WindowTitleFromSource(kDialog);
        IM_CHECK_NO_RET(dialog != kDialog);
        const bool shown = YieldUntil(ctx, [&host] {
            g_ui.requestActiveProjectFocus = true;
            return WindowIsLive(host.c_str());
        });
        IM_CHECK_NO_RET(shown);
        if (shown) {
            ctx->SetRef(host.c_str());
            ctx->ItemClick("**/Envoyer...##held");
            const bool open = YieldUntil(ctx, [&dialog] { return WindowIsLive(dialog.c_str()); }, 60);
            IM_CHECK_NO_RET(open);
            if (open) {
                ctx->SetRef(dialog.c_str());
                ctx->ItemClick("Envoyer");
                IM_CHECK_NO_RET(
                    YieldUntil(ctx, [&] { return queue.Hold(SyncQueue::FieldEdits, id) == QueuedHold::None; }));
                IM_CHECK_STR_EQ_NO_RET(queue.Edit().BackendKey.c_str(), LinearQueue::WorkspaceKey().c_str());
            }
        }
        SmatchetLocalization::SetLanguageWithoutOverrides("en");
        ctx->Yield(2);
    };
}

void RegisterNotice(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "OfflineQueueAccount", "Notice_WhileTheWorkspaceOfTheKeyIsNotKnown");
    t->GuiFunc = [](ImGuiTestContext*) {
        ImGui::Begin("Account notice host", nullptr, ImGuiWindowFlags_NoSavedSettings);
        TrackerConfig cfg;
        cfg.TrackerType = "Linear";
        cfg.LinearTeamKey = "ENG";
        cfg.LinearApiKey = "key";
        const TrackerConnectivityState online = TrackerConnectivityState::AuthenticatedReachable;
        const TrackerConnectivityState offline = TrackerConnectivityState::TransportDown;
        const auto drawn = [&cfg](const std::string& paneKey, TrackerConnectivityState state) {
            account_ui::DrawAccountNotice(cfg, paneKey, state);
            return !account_ui::NoticeForTest().empty();
        };
        const std::string own = smatchet::cache_keys::ResolvePaneCacheKey(cfg, "Linear");
        const std::string older = smatchet::cache_keys::UnprovenLinearCacheKey(cfg);
        IM_CHECK_NO_RET(drawn(older, online)); // still the rows of before
        IM_CHECK_NO_RET(drawn(own, offline));  // offline: changes wait
        IM_CHECK_STR_EQ_NO_RET(account_ui::NoticeForTest().c_str(),
                               "Checking which Linear account this API key belongs to. Saved issues are hidden until "
                               "then. Your changes wait until Linear answers.");
        SmatchetLocalization::SetLanguageWithoutOverrides("fr");
        IM_CHECK_NO_RET(drawn(own, offline));
        IM_CHECK_NO_RET(account_ui::NoticeForTest().find("Saved issues") == std::string::npos);
        SmatchetLocalization::SetLanguageWithoutOverrides("en");
        IM_CHECK_NO_RET(!drawn(own, online)); // Linear works and does not name the account
        IM_CHECK_NO_RET(!drawn("Jira@a.example.com#0123456789ab", offline));
        IM_CHECK_NO_RET(!drawn(older, TrackerConnectivityState::ReachableAuthOrConfigError)); // the key is refused
        cfg.LinearAccounts = {Account("key", "Acme", "user-1")};
        IM_CHECK_NO_RET(!drawn(older, offline)); // known
        ImGui::End();
    };
    t->TestFunc = [](ImGuiTestContext* ctx) { ctx->Yield(2); };
}

/// What the windows show of one Linear user is gone when the settings name another, and is back with the first.
void RegisterOtherUserSeesNothing(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "OfflineQueueAccount", "AnotherLinearUser_SeesNoIssuesOfTheFirst");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        LinearQueue queue(ctx);
        if (!queue.Ready()) {
            return;
        }
        smatchet::LeftViewHistoryService* const history = queue.App().LeftViewHistory();
        IM_CHECK_NO_RET(history != nullptr);
        if (history == nullptr) {
            return;
        }
        smatchet::LeftViewCapture capture;
        capture.backendKey = LinearQueue::WorkspaceKey();
        capture.paneId = "account-test";
        capture.viewId = "account-test-view";
        capture.cfg = g_ui.cfg;
        history->RecordListing(capture, {"ENG-71", "ENG-72"}, {}, {});
        const auto listed = [history] {
            return std::any_of(history->Rows().begin(), history->Rows().end(),
                               [](const smatchet::LeftViewRecord& row) { return row.issueKey == "ENG-72"; });
        };
        IM_CHECK_NO_RET(YieldUntil(ctx, [&] {
            history->RecordListing(capture, {"ENG-71"}, {}, {});
            return listed();
        }));
        const std::string notice = "ENG-72 changed for the first user";
        SmatchetToastManager::Instance().Push("Issue changed", notice);
        ctx->Yield(2);
        IM_CHECK_NO_RET(toast_ui_test::CountToasts(notice) == 1u);
        IM_CHECK_NO_RET(listed());

        LinearQueue::ShowKey("uitest-other");
        ctx->Yield(2);
        IM_CHECK_NO_RET(!listed());
        IM_CHECK_NO_RET(toast_ui_test::CountToasts(notice) == 0u);
        IM_CHECK_NO_RET(!SmatchetToastManager::Instance().HasLive("Issue changed", notice.c_str()));

        LinearQueue::ShowKey("uitest-key");
        ctx->Yield(2);
        IM_CHECK_NO_RET(listed());
    };
}

/// The grid itself: rows of a Linear user go in the frame after the settings name another, in a pane that is not drawn
/// too, and are back with the user.
void RegisterGridFollowsTheUser(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "OfflineQueueAccount", "Grid_HidesTheRowsOfAnotherLinearUser");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        LinearQueue queue(ctx);
        if (!queue.Ready()) {
            return;
        }
        GridContextDepsAdapter deps(queue.App()); // the fixture's rows, under the first user's key
        const std::string before = deps.CacheBackendKey();
        const std::string firstUser = LinearQueue::WorkspaceKey();
        deps.SetCacheBackendKey(firstUser);
        CachedTicket saved;
        saved.id = "ENG-74";
        queue.Cache().SaveTicket(firstUser, saved);
        const auto scriptFinds = [ctx, &queue] { // as a script does that an assistant runs: not on the UI thread
            std::string error;
            std::future<std::string> found = std::async(std::launch::async, [&queue, &error] {
                return queue.App().ExecuteLuaSnippetForMcp(
                    "local one = smatchet.get_ticket('ENG-74') and 'found' or 'not found'; "
                    "return one .. (#smatchet.get_active_tickets() > 0 and ', listed' or ', none listed')",
                    nlohmann::json::object(), error);
            });
            YieldUntil(ctx, [&found] { return found.wait_for(std::chrono::seconds(0)) == std::future_status::ready; });
            const std::string answer = found.get();
            return error.empty() ? answer : error;
        };
        const auto pane = []() -> GridPane& { return *FindGridPaneById(g_ui.gridPanes, g_ui.focusedPaneId); };
        ctx->Yield(2);
        IM_CHECK_NO_RET(!pane().ticketsSnapshot->empty());
        IM_CHECK_STR_EQ_NO_RET(pane().snapshotCacheKey.c_str(), firstUser.c_str()); // the rows say whose they are
        IM_CHECK_STR_EQ_NO_RET(scriptFinds().c_str(), "found, listed");

        LinearQueue::ShowKey("uitest-other");
        ctx->Yield(2);
        IM_CHECK_NO_RET(pane().ticketsSnapshot->empty());
        IM_CHECK_NO_RET(queue.App().GetActiveTicketsSnapshot()->empty());
        IM_CHECK_STR_EQ_NO_RET(scriptFinds().c_str(), "not found, none listed");
        LinearQueue::ShowKey("uitest-key");
        ctx->Yield(2);
        const std::shared_ptr<const std::vector<CachedTicket>> rows = pane().ticketsSnapshot;
        IM_CHECK_NO_RET(!rows->empty());

        GridPane hidden; // has rows and is not drawn: no frame runs while it is in the list
        hidden.id = "account-test-hidden";
        hidden.ticketsSnapshot = rows;
        hidden.snapshotCacheKey = firstUser;
        g_ui.gridPanes.push_back(std::move(hidden));
        LinearQueue::ShowKey("uitest-other");
        FollowLinearUser(queue.App(), g_ui);
        IM_CHECK_NO_RET(g_ui.gridPanes.back().ticketsSnapshot->empty());
        g_ui.gridPanes.pop_back();
        LinearQueue::ShowKey("uitest-key");
        queue.Cache().DeleteTicket(firstUser, saved.id);
        deps.SetCacheBackendKey(before);
        ctx->Yield(2);
    };
}

/// The key of a pane that shows the first user's rows from before Linear named the account of their API key.
std::string EarlyKey() {
    return smatchet::cache_keys::UnidentifiedLinearCacheKey(g_ui.cfg,
                                                            smatchet::linear_account::KeyHashOf("uitest-key"));
}

/// Linear naming the user of the API key is no change of user: undo, redo and an open cell editor stay. Another user's
/// key drops them.
void RegisterIdentifiedUserKeepsEdits(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "OfflineQueueAccount", "IdentifiedUser_KeepsUndoRedoAndTheOpenEditor");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        LinearQueue queue(ctx);
        if (!queue.Ready()) {
            return;
        }
        GridContextDepsAdapter deps(queue.App());
        const std::string before = deps.CacheBackendKey();
        deps.SetCacheBackendKey(EarlyKey());
        ctx->Yield(3);
        const std::string paneId = g_ui.focusedPaneId;
        const auto pane = [&paneId]() -> GridPane& { return *FindGridPaneById(g_ui.gridPanes, paneId); };
        const auto push = [&](smatchet::grid::undo::Stack stack) {
            smatchet::grid::undo::Entry entry;
            entry.PaneId = paneId;
            entry.Changes.emplace_back();
            const std::uint64_t id = g_ui.gridUndo.Push(std::move(entry), stack);
            GridUndoContext context;
            context.Target = queue.App().LatchPendingActionTargetForPane(paneId);
            g_ui.gridUndoContext[id] = std::move(context);
            return id;
        };
        // Redo last: a pushed undo entry ends the redo chain.
        const std::uint64_t undo = push(smatchet::grid::undo::Stack::Undo);
        const std::uint64_t redo = push(smatchet::grid::undo::Stack::Redo);
        IM_CHECK_NO_RET(g_ui.gridUndo.Contains(undo) && g_ui.gridUndo.Contains(redo));
        const bool hasRows = pane().ticketsSnapshot && !pane().ticketsSnapshot->empty();
        IM_CHECK_NO_RET(hasRows);
        const std::string issue = hasRows ? pane().ticketsSnapshot->front().id : std::string();
        pane().gridState.StartEditingFieldWithText(issue, "summary", "old", "text the user typed");
        ctx->Yield(5);
        IM_CHECK_NO_RET(pane().gridState.IsEditingField(issue, "summary"));

        deps.SetCacheBackendKey(LinearQueue::WorkspaceKey()); // Linear answered: the same user
        ctx->Yield(3);
        ReconcileUndoTargets(queue.App(), g_ui, paneId);
        IM_CHECK_STR_EQ_NO_RET(pane().gridState.BoundBackendKey.c_str(), LinearQueue::WorkspaceKey().c_str());
        IM_CHECK_NO_RET(pane().gridState.IsEditingField(issue, "summary"));
        IM_CHECK_STR_EQ_NO_RET(pane().gridState.EditText.c_str(), "text the user typed");
        IM_CHECK_NO_RET(g_ui.gridUndo.Contains(undo));
        IM_CHECK_NO_RET(g_ui.gridUndo.Contains(redo));

        LinearQueue::ShowKey("uitest-other");
        deps.SetCacheBackendKey(LinearQueue::WorkspaceKey());
        ctx->Yield(3);
        ReconcileUndoTargets(queue.App(), g_ui, paneId);
        IM_CHECK_NO_RET(!g_ui.gridUndo.Contains(undo));
        IM_CHECK_NO_RET(!g_ui.gridUndo.Contains(redo));
        LinearQueue::ShowKey("uitest-key");
        pane().gridState.ClearEditing(); // never left open for the next test
        deps.SetCacheBackendKey(before);
        ctx->Yield(2);
    };
}

std::string KeptText(const char* surface, const std::string& scope) {
    smatchet::drafts::DraftEntry entry;
    return smatchet::drafts::Get(surface, scope, entry) ? entry.Text : std::string();
}

/// The same for the windows a new issue or a comment is written in: they stay with their pane, and wait only once
/// another user's rows are in it.
void RegisterIdentifiedUserKeepsDraftWindows(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "OfflineQueueAccount", "IdentifiedUser_KeepsTheDraftAndCommentWindows");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        LinearQueue queue(ctx);
        if (!queue.Ready()) {
            return;
        }
        GridContextDepsAdapter deps(queue.App());
        const std::string before = deps.CacheBackendKey();
        deps.SetCacheBackendKey(EarlyKey());
        ctx->Yield(3);
        const std::string paneId = g_ui.focusedPaneId;
        ForgetNewIssueRowDraft();
        const std::string earlyRow = NewIssueRowDraftScope(queue.App());
        smatchet::drafts::Put("newissue.row", earlyRow, R"({"project":"ENG","fields":{"summary":"Typed early"}})");
        const std::string mention = "Ask [@Ann](mention:ann-id)";
        smatchet::drafts::Put("quickcreate.mention_site", "popup", EarlyKey());
        smatchet::drafts::Put("quickcreate.description", "popup", mention);
        g_ui.newIssueDraft = IssueDraft{};
        g_ui.newIssueDraftActive = true;
        g_ui.newIssueFocusSummaryPending = true;
        ctx->Yield(5);
        IM_CHECK_NO_RET(!TellNewIssueRowIsBusy(queue.App(), g_ui));
        g_ui.showQuickCreateIssue = true;
        g_ui.quickCreateOpenLatch = true;
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return !g_ui.quickCreateOpenLatch; }, 30));

        const std::string known = LinearQueue::WorkspaceKey();
        std::promise<IssueCreateResult> running;
        g_ui.newIssueCreateFuture = running.get_future();
        g_ui.newIssueCreateInFlight = true; // what Submit does
        deps.SetCacheBackendKey(known);     // Linear answered: the same user
        ctx->Yield(3);
        IM_CHECK_NO_RET(NewIssueRowClosesWithView(queue.App(), g_ui, paneId)); // not locked while its create runs
        IM_CHECK_NO_RET(KeptText("newissue.row", earlyRow).find("Typed early") != std::string::npos);
        IssueCreateResult lost;
        lost.Error = "no answer";
        lost.ReplayMayDuplicate = true;
        running.set_value(lost);
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return !g_ui.newIssueCreateInFlight; }, 60));
        ctx->Yield(3);
        const char* const move = "//Quick Create Issue/Move to the active tracker";
        IM_CHECK_NO_RET(!ctx->ItemExists(move));
        IM_CHECK_NO_RET(!TellNewIssueRowIsBusy(queue.App(), g_ui));
        IM_CHECK_NO_RET(NewIssueRowClosesWithView(queue.App(), g_ui, paneId));
        // What was typed is found under the new key by the next open, mentions included.
        const std::string knownRow = NewIssueRowDraftScope(queue.App());
        IM_CHECK_NO_RET(KeptText("newissue.row", knownRow).find("Typed early") != std::string::npos);
        IM_CHECK_STR_EQ_NO_RET(KeptText("newissue.row", earlyRow).c_str(), "");
        IM_CHECK_STR_EQ_NO_RET(KeptText("newissue.row.maybe_created", knownRow).c_str(), "1");
        IM_CHECK_STR_EQ_NO_RET(KeptText("newissue.row.maybe_created", earlyRow).c_str(), "");
        IM_CHECK_STR_EQ_NO_RET(KeptText("quickcreate.mention_site", "popup").c_str(), known.c_str());
        IM_CHECK_STR_EQ_NO_RET(g_ui.quickCreateDescBuf.data(), mention.c_str());
        // Closed before Linear answered, opened again after it.
        g_ui.showQuickCreateIssue = false;
        ctx->Yield(2);
        smatchet::drafts::Put("quickcreate.mention_site", "popup", EarlyKey());
        g_ui.showQuickCreateIssue = true;
        g_ui.quickCreateOpenLatch = true;
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return !g_ui.quickCreateOpenLatch; }, 30));
        IM_CHECK_STR_EQ_NO_RET(g_ui.quickCreateDescBuf.data(), mention.c_str());

        // A kept text of another site: its mention is a plain name here, and stays one after Linear answered.
        const auto reopen = [ctx] {
            g_ui.showQuickCreateIssue = true;
            g_ui.quickCreateOpenLatch = true;
            IM_CHECK_NO_RET(YieldUntil(ctx, [] { return !g_ui.quickCreateOpenLatch; }, 30));
            return std::string(g_ui.quickCreateDescBuf.data());
        };
        g_ui.showQuickCreateIssue = false;
        ctx->Yield(2);
        smatchet::drafts::Put("quickcreate.mention_site", "popup", "another-site");
        smatchet::drafts::Put("quickcreate.description", "popup", mention);
        deps.SetCacheBackendKey(EarlyKey());
        ctx->Yield(2);
        IM_CHECK_NO_RET(reopen().find("mention:") == std::string::npos);
        deps.SetCacheBackendKey(known);
        ctx->Yield(3);
        IM_CHECK_STR_EQ_NO_RET(KeptText("quickcreate.mention_site", "popup").c_str(), known.c_str());
        IM_CHECK_NO_RET(KeptText("quickcreate.description", "popup").find("mention:") == std::string::npos);
        g_ui.showQuickCreateIssue = false;
        ctx->Yield(2);
        const std::string shownAgain = reopen();
        IM_CHECK_NO_RET(shownAgain.find("Ann") != std::string::npos);
        IM_CHECK_NO_RET(shownAgain.find("mention:") == std::string::npos);

        LinearQueue::ShowKey("uitest-other");
        deps.SetCacheBackendKey(LinearQueue::WorkspaceKey());
        ctx->Yield(3);
        IM_CHECK_NO_RET(ctx->ItemExists(move));
        IM_CHECK_NO_RET(TellNewIssueRowIsBusy(queue.App(), g_ui));
        g_ui.showQuickCreateIssue = false;
        g_ui.newIssueDraftActive = false;
        g_ui.newIssueFocusSummaryPending = false;
        g_ui.newIssueDraft = IssueDraft{};
        ForgetNewIssueRowDraft();
        smatchet::drafts::Erase("newissue.row", knownRow);
        smatchet::drafts::Erase("newissue.row.maybe_created", knownRow);
        smatchet::drafts::Erase("quickcreate.mention_site", "popup");
        smatchet::drafts::Erase("quickcreate.description", "popup");

        LinearQueue::ShowKey("uitest-key");
        deps.SetCacheBackendKey(EarlyKey());
        ctx->Yield(3);
        OpenCommentsModal(queue.App(), "ENG-74", std::string(), CommentsOpenFocus::Composer);
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return GImGui->ActiveId != 0; }, 60));
        ctx->KeyChars("Not sent yet");
        ctx->Yield(2);
        IM_CHECK_STR_EQ_NO_RET(KeptText("comments", EarlyKey() + "|ENG-74").c_str(), "Not sent yet");
        deps.SetCacheBackendKey(known);
        ctx->Yield(2);
        IM_CHECK_STR_EQ_NO_RET(GetCommentsModalSnapshotForTests().PaneKey.c_str(), known.c_str());
        IM_CHECK_STR_EQ_NO_RET(KeptText("comments", known + "|ENG-74").c_str(), "Not sent yet");
        IM_CHECK_STR_EQ_NO_RET(KeptText("comments", EarlyKey() + "|ENG-74").c_str(), "");
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_A);
        ctx->KeyPress(ImGuiKey_Delete);
        ctx->Yield(2);
        IM_CHECK_STR_EQ_NO_RET(KeptText("comments", known + "|ENG-74").c_str(), "");
        ImGui::ClearActiveID();
        LinearQueue::ShowKey("uitest-other");
        deps.SetCacheBackendKey(LinearQueue::WorkspaceKey());
        ctx->Yield(2);
        IM_CHECK_STR_EQ_NO_RET(GetCommentsModalSnapshotForTests().PaneKey.c_str(), known.c_str());
        ctx->KeyPress(ImGuiKey_Escape);
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return !GetCommentsModalSnapshotForTests().Active; }, 60));
        LinearQueue::ShowKey("uitest-key");
        deps.SetCacheBackendKey(before);
        ctx->Yield(2);
    };
}

/// Saving another user's key takes the notifications of the first one away, but not those the save itself raises.
void RegisterSaveKeepsItsOwnNotices(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "OfflineQueueAccount", "SavingAnotherUsersKey_KeepsTheNoticeOfTheSave");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        LinearQueue queue(ctx);
        if (!queue.Ready()) {
            return;
        }
        prefs_test::DescribeLiveMcpServerInConfig(&queue.App());
        IM_CHECK_NO_RET(prefs_test::OpenPreferences(ctx));
        const std::string before = "ENG-72 changed for the first user";
        SmatchetToastManager::Instance().Push("Issue changed", before);
        std::snprintf(g_ui.linearApiKeyBuf, sizeof(g_ui.linearApiKeyBuf), "%s", "uitest-other");
        ctx->Yield(2);
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_S);
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return g_ui.cfg.LinearApiKey == "uitest-other"; }));
        ctx->Yield(3);
        const std::vector<ToastHistoryEntry>& history = SmatchetToastManager::Instance().History();
        IM_CHECK_NO_RET(std::any_of(history.begin(), history.end(),
                                    [](const ToastHistoryEntry& entry) { return entry.Title == "Settings saved"; }));
        IM_CHECK_NO_RET(toast_ui_test::CountToasts(before) == 0u);
        IM_CHECK_NO_RET(
            YieldUntil(ctx, [&queue] { return !queue.App().IsSyncPendingOrActive() && !g_ui.prefsDirty; }, 1200));
        g_ui.showPreferences = false;
        ctx->Yield(3);
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return !g_ui.prefsDirty; }, 600));
    };
}

/// The comments window lists the comments that wait in the queue for this issue of this site and account only.
void RegisterPendingCommentsOfThePane(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "OfflineQueueAccount", "CommentsWindow_ListsNoQueuedCommentOfAnotherUser");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        LinearQueue queue(ctx);
        if (!queue.Ready()) {
            return;
        }
        const char* const issue = "ENG-73";
        for (const std::string& key : {LinearQueue::WorkspaceKey(), queue.App().FocusedCacheBackendKey()}) {
            const std::int64_t id = queue.Cache().EnqueuePendingAction(
                key, "comment_add", issue, smatchet::pendingaction::BuildCommentActionPayload("a comment", 1),
                PendingActionState::kAmbiguous); // no replay sends it meanwhile
            queue.Show([&queue, id] { return queue.ListsAction(id); });
        }
        OpenCommentsModal(queue.App(), issue);
        ctx->Yield(2);
        IM_CHECK_EQ_NO_RET(static_cast<int>(GetCommentsModalSnapshotForTests().PendingCommentCount), 1);
        ctx->KeyPress(ImGuiKey_Escape);
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return !GetCommentsModalSnapshotForTests().Active; }, 60));
    };
}

} // namespace

extern "C" void SmatchetRegisterOfflineQueueAccountTests(ImGuiTestEngine* engine) {
    RegisterConfirmSends(engine);
    RegisterChangeWhileOpen(engine);
    RegisterWhichRowsOffer(engine);
    RegisterCommentAndCreate(engine);
    RegisterNeverHalfShown(engine);
    RegisterUpdateByMenu(engine);
    RegisterFrench(engine);
    RegisterNotice(engine);
    RegisterOtherUserSeesNothing(engine);
    RegisterGridFollowsTheUser(engine);
    RegisterIdentifiedUserKeepsEdits(engine);
    RegisterIdentifiedUserKeepsDraftWindows(engine);
    RegisterSaveKeepsItsOwnNotices(engine);
    RegisterPendingCommentsOfThePane(engine);
}

#endif // SMATCHET_BUILD_UI_TESTS
