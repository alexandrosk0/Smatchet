// "Send with the current key" (HeldRowSend): offered only for a queued Linear write whose account nothing proves, and
// applied only while key, account and row are what the user confirmed.

#include <doctest/doctest.h>

#include "../support/FakeSyncCache.h"
#include "../support/LinearTestAccounts.h"

#include "Config/CacheBackendKeyPure.h"
#include "ConfigManager.h"
#include "IssueDraft.h"
#include "LocalCacheManager.h"
#include "PendingActionPolicyPure.h"
#include "Sync/HeldRowSend.h"
#include "Tracker/TrackerFieldSchema.h"

#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

using smatchet::cache_keys::QueuedAccountMark;
using smatchet::cache_keys::TrackerCacheBackendKey;
using smatchet::sync::AccountMarkOf;
using smatchet::sync::ApplyHeldRowSend;
using smatchet::sync::DescribeDraftWrite;
using smatchet::sync::DraftWrite;
using smatchet::sync::HeldRowSend;
using smatchet::sync::HeldRowSendResult;
using smatchet::sync::OfferHeldRowSend;

namespace {

TrackerConfig KnownUser(const std::string& apiKey, const std::string& workspace, const std::string& user) {
    TrackerConfig cfg;
    cfg.TrackerType = "Linear";
    cfg.LinearTeamKey = "ENG";
    cfg.LinearApiKey = apiKey;
    cfg.LinearAccounts = {smatchet_tests::KnownLinearAccount(apiKey, workspace, user)};
    return cfg;
}

/// A row an older version queued: under the key without a workspace, with the mark of a key nobody can ask about.
HeldRowSend OldRow(ISyncCache& cache, const TrackerConfig& cfg, SyncQueue queue, const std::string& mark) {
    HeldRowSend send;
    send.Queue = queue;
    send.Row.BackendKey = smatchet::cache_keys::UnprovenLinearCacheKey(cfg);
    if (queue == SyncQueue::Creates) {
        IssueDraft draft;
        draft.ProjectKey = "ENG";
        draft.FieldValues["summary"] = "an issue";
        draft.QueuedAccount = mark;
        send.Row.Payload = IssueDraftHelpers::ToJson(draft);
        send.Id = cache.EnqueuePendingCreate(send.Row.BackendKey, send.Row.Payload);
    } else if (queue == SyncQueue::FieldEdits) {
        send.Row.Account = mark;
        send.Row.Payload = R"({"title":"x"})";
        send.Id = cache.EnqueuePendingFieldEdit(send.Row.BackendKey, "ENG-1", "summary", send.Row.Payload, "", "",
                                                false, mark);
    } else {
        send.Row.Payload = smatchet::pendingaction::WithQueuedAccount(
            smatchet::pendingaction::BuildCommentActionPayload("hello", 1), mark);
        send.Id = cache.EnqueuePendingAction(send.Row.BackendKey, "comment_add", "ENG-1", send.Row.Payload, "pending");
    }
    REQUIRE(send.Id > 0);
    return send;
}

PendingRowAccount Stored(ISyncCache& cache, SyncQueue queue) {
    PendingRowAccount row;
    if (queue == SyncQueue::Creates) {
        const std::vector<PendingCreate> rows = cache.LoadPendingCreates();
        REQUIRE(rows.size() == 1u);
        row = {rows[0].BackendKey, std::string(), rows[0].Payload};
    } else if (queue == SyncQueue::FieldEdits) {
        const std::vector<PendingFieldEditRecord> rows = cache.LoadPendingFieldEdits();
        REQUIRE(rows.size() == 1u);
        row = {rows[0].BackendKey, rows[0].QueuedAccount, rows[0].FieldsPayloadJson};
    } else {
        const std::vector<PendingActionRecord> rows = cache.LoadPendingActions();
        REQUIRE(rows.size() == 1u);
        row = {rows[0].BackendKey, std::string(), rows[0].PayloadJson};
    }
    return row;
}

const SyncQueue kQueues[] = {SyncQueue::Creates, SyncQueue::FieldEdits, SyncQueue::Actions};

} // namespace

TEST_CASE("HeldRowSend: a confirmed row becomes the current account's and may be sent") {
    const TrackerConfig cfg = KnownUser("key", "org-1", "user-1");
    for (const SyncQueue queue : kQueues) {
        for (const std::string& mark : {std::string(), std::string("0123456789ab")}) {
            CAPTURE(static_cast<int>(queue));
            CAPTURE(mark);
            smatchet_tests::FakeSyncCache cache;
            HeldRowSend send = OldRow(cache, cfg, queue, mark);
            CHECK(AccountMarkOf(queue, send.Row) == mark);
            REQUIRE(OfferHeldRowSend(cfg, send));
            CHECK(ApplyHeldRowSend(cache, cfg, send) == HeldRowSendResult::Queued);
            const PendingRowAccount now = Stored(cache, queue);
            CHECK(now.BackendKey == TrackerCacheBackendKey(cfg));
            CHECK(AccountMarkOf(queue, now) == QueuedAccountMark(cfg, now.BackendKey));
            CHECK(smatchet::cache_keys::ClassifyQueuedWrite(cfg, now.BackendKey, AccountMarkOf(queue, now)) ==
                  smatchet::cache_keys::QueuedHold::None);
            CHECK(ApplyHeldRowSend(cache, cfg, send) == HeldRowSendResult::RowChanged); // a second click
        }
    }
    smatchet_tests::FakeSyncCache cache;
    HeldRowSend create = OldRow(cache, cfg, SyncQueue::Creates, "");
    REQUIRE(OfferHeldRowSend(cfg, create));
    REQUIRE(ApplyHeldRowSend(cache, cfg, create) == HeldRowSendResult::Queued);
    IssueDraft draft;
    std::string error;
    REQUIRE(IssueDraftHelpers::FromJson(Stored(cache, SyncQueue::Creates).Payload, draft, error));
    CHECK(draft.FieldValues["summary"] == "an issue");
    CHECK(draft.ProjectKey == "ENG");
}

TEST_CASE("HeldRowSend: what was queued before Linear had a team stays on offer after one is set") {
    const TrackerConfig cfg = KnownUser("key", "org-1", "user-1");
    TrackerConfig noTeam = cfg;
    noTeam.LinearTeamKey.clear();
    using smatchet::cache_keys::ClassifyQueuedWrite;
    using smatchet::cache_keys::QueuedHold;
    REQUIRE(smatchet::cache_keys::UnprovenLinearCacheKey(noTeam) == "Linear"); // the current key, not only an old one
    for (const SyncQueue queue : kQueues) {
        CAPTURE(static_cast<int>(queue));
        LocalCacheManager cache(":memory:");
        HeldRowSend send = OldRow(cache, noTeam, queue, smatchet::linear_account::KeyHashOf("key"));
        REQUIRE(send.Row.BackendKey == "Linear");
        cache.RunOneTimeCacheIdentityRekey(smatchet::cache_keys::LegacyCacheKeyRekeys(noTeam));
        // That start noted the key. Which team the row was written for is not known, so no later one moves it ...
        CHECK(cache.RunOneTimeCacheIdentityRekey(smatchet::cache_keys::LegacyCacheKeyRekeys(cfg)) == 0);
        CHECK(Stored(cache, queue).BackendKey == "Linear");
        // ... and the queue window lists it as held, with the button that sends it.
        CHECK(ClassifyQueuedWrite(cfg, "Linear", AccountMarkOf(queue, send.Row)) == QueuedHold::UnknownAccount);
        REQUIRE(OfferHeldRowSend(cfg, send));
        CHECK(ApplyHeldRowSend(cache, cfg, send) == HeldRowSendResult::Queued);
        CHECK(Stored(cache, queue).BackendKey == TrackerCacheBackendKey(cfg));
    }
}

TEST_CASE("HeldRowSend: nothing is sent once the key, the user or the workspace is not the confirmed one" *
          doctest::test_suite("[high-risk]")) {
    const TrackerConfig cfg = KnownUser("key", "org-1", "user-1");
    TrackerConfig later = cfg;
    SUBCASE("another user") { later = KnownUser("other", "org-1", "user-2"); }
    SUBCASE("another workspace") { later = KnownUser("other", "org-2", "user-1"); }
    SUBCASE("a key Linear was not asked about") { later.LinearApiKey = "new"; }
    SUBCASE("no key") { later.LinearApiKey.clear(); }
    SUBCASE("another team") { later.LinearTeamKey = "OPS"; }
    for (const SyncQueue queue : kQueues) {
        CAPTURE(static_cast<int>(queue));
        smatchet_tests::FakeSyncCache cache;
        HeldRowSend send = OldRow(cache, cfg, queue, "");
        REQUIRE(OfferHeldRowSend(cfg, send));
        CHECK(ApplyHeldRowSend(cache, later, send) == HeldRowSendResult::AccountChanged);
        const PendingRowAccount now = Stored(cache, queue);
        CHECK(now.BackendKey == send.Row.BackendKey);
        CHECK(now.Payload == send.Row.Payload);
        CHECK(now.Account == send.Row.Account);
    }
}

TEST_CASE("HeldRowSend: the team of a row that names none is part of what was confirmed") {
    const TrackerConfig cfg = KnownUser("key", "org-1", "user-1");
    smatchet_tests::FakeSyncCache cache;
    HeldRowSend send;
    send.Queue = SyncQueue::FieldEdits;
    send.Row = {"Linear", std::string(), R"({"title":"x"})"};
    send.Id = cache.EnqueuePendingFieldEdit("Linear", "ENG-1", "summary", send.Row.Payload, "", "", false, "");
    REQUIRE(OfferHeldRowSend(cfg, send));
    TrackerConfig later = cfg;
    later.LinearTeamKey = "OPS"; // the same user and workspace, so the same account mark
    REQUIRE(QueuedAccountMark(later, TrackerCacheBackendKey(later)) == send.Account);
    CHECK(ApplyHeldRowSend(cache, later, send) == HeldRowSendResult::AccountChanged);
    CHECK(Stored(cache, SyncQueue::FieldEdits).BackendKey == "Linear");
}

TEST_CASE("HeldRowSend: a queued draft is described with everything it writes, or not at all") {
    const TrackerConfig cfg = KnownUser("key", "org-1", "user-1");
    IssueDraft draft;
    draft.ProjectKey = "ENG";
    draft.FieldValues = {{"summary", "a title"}, {"description", "a text"}, {"priority", "High"},
                         {"project", "ENG"},     {"labels", "one, two"},    {"created", "2026-01-01"}};
    DraftWrite write;
    REQUIRE(DescribeDraftWrite(IssueDraftHelpers::ToJson(draft), nullptr, cfg, write));
    CHECK(write.IssueKey.empty());
    CHECK(write.Team == "ENG");
    CHECK(write.Lines ==
          std::vector<std::string>{"summary: a title", "labels: one, two", "priority: High", "description: a text"});

    SUBCASE("a draft that names an issue changes it") {
        draft.ExistingIssueKey = "ENG-42";
        REQUIRE(DescribeDraftWrite(IssueDraftHelpers::ToJson(draft), nullptr, cfg, write));
        CHECK(write.IssueKey == "ENG-42");
        CHECK(write.Lines.size() == 5u); // "project" is a field of an existing issue
    }
    SUBCASE("a key of spaces only makes it an update of nothing") {
        draft.ExistingIssueKey = "  ";
        CHECK_FALSE(DescribeDraftWrite(IssueDraftHelpers::ToJson(draft), nullptr, cfg, write));
    }
    SUBCASE("also in the older form, by its key field") {
        draft.FieldValues["key"] = " ENG-43 ";
        REQUIRE(DescribeDraftWrite(IssueDraftHelpers::ToJson(draft), nullptr, cfg, write));
        CHECK(write.IssueKey == "ENG-43");
    }
    SUBCASE("an id is shown by its name, and nothing is shown when the name is not known") {
        const std::string id = "0f0e0d0c-1111-2222-3333-444455556666";
        draft.FieldValues["status"] = id;
        const DraftWrite before = write;
        CHECK_FALSE(DescribeDraftWrite(IssueDraftHelpers::ToJson(draft), nullptr, cfg, write));
        CHECK(write.Lines == before.Lines);
        TrackerField status;
        status.Id = "status";
        TrackerFieldOption done;
        done.Id = id;
        done.Value = "Done";
        status.AllowedValueOptions = {done};
        const std::vector<TrackerField> catalog = {status};
        REQUIRE(DescribeDraftWrite(IssueDraftHelpers::ToJson(draft), &catalog, cfg, write));
        CHECK(std::count(write.Lines.begin(), write.Lines.end(), "status: Done") == 1);
    }
    SUBCASE("a parent is named") {
        draft.ParentKey = "ENG-1";
        REQUIRE(DescribeDraftWrite(IssueDraftHelpers::ToJson(draft), nullptr, cfg, write));
        CHECK(std::count(write.Lines.begin(), write.Lines.end(), "parent: ENG-1") == 1);
    }
    SUBCASE("a priority known by its number only is not shown") {
        draft.FieldValues["priority"] = "1";
        CHECK_FALSE(DescribeDraftWrite(IssueDraftHelpers::ToJson(draft), nullptr, cfg, write));
    }
    SUBCASE("the scope is a team or a project, as the client takes it") {
        TrackerField project;
        project.Id = "project";
        TrackerFieldOption website;
        website.Id = "0f0e0d0c-1111-2222-3333-444455556666";
        website.Value = "Website";
        project.AllowedValueOptions = {website};
        const std::vector<TrackerField> catalog = {project};
        draft.FieldValues.erase("project");
        draft.ProjectKey = "Website";
        REQUIRE(DescribeDraftWrite(IssueDraftHelpers::ToJson(draft), &catalog, cfg, write));
        CHECK(write.Team == "ENG");
        CHECK(std::count(write.Lines.begin(), write.Lines.end(), "project: Website") == 1);
        // Without the list it could be either, and an id names nothing to the user.
        CHECK_FALSE(DescribeDraftWrite(IssueDraftHelpers::ToJson(draft), nullptr, cfg, write));
        draft.ProjectKey = website.Id;
        CHECK_FALSE(DescribeDraftWrite(IssueDraftHelpers::ToJson(draft), &catalog, cfg, write));
        draft.ProjectKey = "OPS";
        REQUIRE(DescribeDraftWrite(IssueDraftHelpers::ToJson(draft), nullptr, cfg, write));
        CHECK(write.Team == "OPS");
        // The own team, known by its id only.
        TrackerConfig byId = cfg;
        byId.LinearTeamKey.clear();
        byId.LinearTeamId = website.Id;
        draft.ProjectKey = website.Id;
        REQUIRE(DescribeDraftWrite(IssueDraftHelpers::ToJson(draft), nullptr, byId, write));
        CHECK(write.Team.empty());
    }
    SUBCASE("a line inside a value does not look like a field") {
        draft.FieldValues["summary"] = "a title\nassignee: me";
        REQUIRE(DescribeDraftWrite(IssueDraftHelpers::ToJson(draft), nullptr, cfg, write));
        CHECK(write.Lines[0] == "summary: a title\n    assignee: me");
    }
    SUBCASE("garbage and an empty draft") {
        CHECK_FALSE(DescribeDraftWrite("not json", nullptr, cfg, write));
        CHECK_FALSE(DescribeDraftWrite(IssueDraftHelpers::ToJson(IssueDraft()), nullptr, cfg, write));
    }
}

TEST_CASE("HeldRowSend: a queued edit is described with everything it writes, or not at all") {
    using smatchet::sync::DescribeFieldEdit;
    std::string value;
    REQUIRE(DescribeFieldEdit("summary", R"({"title":"a title"})", nullptr, value));
    CHECK(value == "a title");
    CHECK_FALSE(DescribeFieldEdit("priority", R"({"priority":"High","title":"x"})", nullptr, value));
    CHECK_FALSE(DescribeFieldEdit("description", R"({"description_html":"a","teamId":"b"})", nullptr, value));
    CHECK_FALSE(DescribeFieldEdit("summary", R"(["a"])", nullptr, value));
    CHECK_FALSE(DescribeFieldEdit("summary", "not json", nullptr, value));
    CHECK(value == "a title");
}

TEST_CASE("HeldRowSend: another key of the confirmed user still sends") {
    const TrackerConfig cfg = KnownUser("key", "org-1", "user-1");
    smatchet_tests::FakeSyncCache cache;
    HeldRowSend send = OldRow(cache, cfg, SyncQueue::FieldEdits, "");
    REQUIRE(OfferHeldRowSend(cfg, send));
    CHECK(ApplyHeldRowSend(cache, KnownUser("rotated", "org-1", "user-1"), send) == HeldRowSendResult::Queued);
}

TEST_CASE("HeldRowSend: a row that changed after it was shown is not sent") {
    const TrackerConfig cfg = KnownUser("key", "org-1", "user-1");
    smatchet_tests::FakeSyncCache cache;
    HeldRowSend send = OldRow(cache, cfg, SyncQueue::FieldEdits, "");
    REQUIRE(OfferHeldRowSend(cfg, send));
    send.Row.Payload = R"({"title":"what the window showed"})";
    CHECK(ApplyHeldRowSend(cache, cfg, send) == HeldRowSendResult::RowChanged);
    CHECK(Stored(cache, SyncQueue::FieldEdits).Account.empty());
}

TEST_CASE("HeldRowSend: offered for an unknown account only") {
    const TrackerConfig cfg = KnownUser("key", "org-1", "user-1");
    const std::string key = TrackerCacheBackendKey(cfg);
    const auto offered = [](const TrackerConfig& settings, const std::string& rowKey, const std::string& mark) {
        HeldRowSend send;
        send.Queue = SyncQueue::FieldEdits;
        send.Row = {rowKey, mark, "{}"};
        const bool offer = OfferHeldRowSend(settings, send);
        CHECK(send.Account.empty() != offer);
        return offer;
    };
    CHECK(offered(cfg, key, ""));
    CHECK_FALSE(offered(cfg, key, QueuedAccountMark(cfg, key))); // its own: replay sends it
    const TrackerConfig other = KnownUser("other", "org-1", "user-2");
    CHECK_FALSE(offered(other, key, QueuedAccountMark(cfg, key))); // known to be someone else's
    const TrackerConfig elsewhere = KnownUser("other", "org-2", "user-2");
    CHECK_FALSE(offered(elsewhere, key, "")); // read from another workspace
    TrackerConfig unknown = cfg;
    unknown.LinearAccounts.clear();
    CHECK_FALSE(offered(unknown, smatchet::cache_keys::UnprovenLinearCacheKey(cfg), ""));
    CHECK_FALSE(offered(cfg, "Plane@plane.example.com/one", ""));
    CHECK_FALSE(offered(cfg, "Jira@a.example.com#0123456789ab", ""));
}
