// draft.save and draft.list through the real registry and the real draft store, whose worker writes a file in a
// private directory: what is saved reaches the disk, a kept draft is never replaced, and no text is ever listed.

#include "../support/TestEnvGuard.h"

#include "../../Source/Core/src/Commands/Builtin/BuiltinCommands_Internal.h"

#include "Commands/Command.h"
#include "Commands/CommandRegistry.h"
#include "DraftStore.h"
#include "QuickCreateDraftKeys.h"

#include <doctest/doctest.h>
#include <nlohmann/json.hpp>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <string>
#include <thread>
#include <vector>

using smatchet::cmd::CommandContext;
using smatchet::cmd::CommandRegistry;
using smatchet::cmd::CommandResult;
using smatchet::cmd::ErrorCode;
namespace drafts = smatchet::drafts;

namespace {

// The process-wide store, empty and running on a private directory; stopped and emptied again at the end.
class RunningStore {
  public:
    RunningStore() {
        drafts::Stop();
        drafts::ResetForTests();
        Start();
    }
    ~RunningStore() {
        drafts::Stop();
        drafts::ResetForTests();
    }
    RunningStore(const RunningStore&) = delete;
    RunningStore& operator=(const RunningStore&) = delete;

    // As a quit and a new start: what is not in the file is gone.
    void Restart() {
        drafts::Stop();
        drafts::ResetForTests();
        Start();
    }

  private:
    static void Start() {
        drafts::Start(drafts::DefaultPath());
        for (int i = 0; i < 1000 && !drafts::IsLoaded(); ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        REQUIRE(drafts::IsLoaded());
    }
};

CommandResult Run(const char* name, const nlohmann::json& args = nlohmann::json::object()) {
    CommandRegistry reg;
    smatchet::cmd::RegisterDraftCommands(reg);
    CommandContext ctx;
    ctx.Source = smatchet::cmd::CommandSource::Mcp;
    return reg.Dispatch(name, args, ctx);
}

std::string Kept(const char* surface) {
    drafts::DraftEntry entry;
    return drafts::Get(surface, drafts::kQuickCreateScope, entry) ? entry.Text : std::string();
}

std::size_t KeptCount() {
    std::vector<drafts::DraftInfo> kept;
    REQUIRE(drafts::List(kept));
    return kept.size();
}

} // namespace

TEST_CASE("draft.save: the texts are the Create issue window's kept draft, and survive a restart") {
    smatchet_tests::TestEnvGuard env;
    RunningStore store;
    REQUIRE(Run("draft.save", {{"summary", "Kept summary"}, {"description", "Kept description"}}).Ok);
    CHECK(Kept(drafts::kQuickCreateSummarySurface) == "Kept summary");
    CHECK(Kept(drafts::kQuickCreateDescriptionSurface) == "Kept description");
    store.Restart();
    CHECK(Kept(drafts::kQuickCreateSummarySurface) == "Kept summary");
    CHECK(Kept(drafts::kQuickCreateDescriptionSurface) == "Kept description");
}

TEST_CASE("draft.save: a kept draft is never replaced, whichever of the two texts it has") {
    smatchet_tests::TestEnvGuard env;
    RunningStore store;
    for (const char* surface : {drafts::kQuickCreateSummarySurface, drafts::kQuickCreateDescriptionSurface}) {
        CAPTURE(surface);
        drafts::ResetForTests();
        REQUIRE(drafts::Put(surface, drafts::kQuickCreateScope, "typed by the user"));
        for (const char* field : {"summary", "description"}) {
            nlohmann::json args = nlohmann::json::object();
            args[field] = "from a client";
            const CommandResult refused = Run("draft.save", args);
            CHECK_FALSE(refused.Ok);
            CHECK(refused.Error.Code == ErrorCode::HandlerError);
        }
        CHECK(Kept(surface) == "typed by the user");
        CHECK(KeptCount() == 1);
    }
}

TEST_CASE("draft.save: text the window's fields cannot hold is refused, and nothing is kept") {
    smatchet_tests::TestEnvGuard env;
    RunningStore store;
    const std::string longest(drafts::kQuickCreateSummaryBufBytes - 1, 's');
    const nlohmann::json refused[] = {
        nlohmann::json::object(),
        {{"summary", ""}, {"description", ""}},
        {{"summary", longest + "s"}},
        {{"summary", "ok"}, {"description", std::string(drafts::kQuickCreateDescriptionBufBytes, 'd')}},
        {{"summary", std::string("cut\0here", 8)}},
    };
    for (const nlohmann::json& args : refused) {
        const CommandResult result = Run("draft.save", args);
        CHECK_FALSE(result.Ok);
        CHECK(result.Error.Code == ErrorCode::ValidationError);
    }
    CHECK(KeptCount() == 0);
    CHECK(Run("draft.save", {{"summary", longest}}).Ok);
}

TEST_CASE("draft.save and draft.list: refused while no worker keeps the drafts file") {
    smatchet_tests::TestEnvGuard env;
    RunningStore store;
    drafts::Stop();
    const CommandResult saved = Run("draft.save", {{"summary", "lost at exit"}});
    CHECK_FALSE(saved.Ok);
    CHECK(saved.Error.Code == ErrorCode::HandlerError);
    CHECK(Kept(drafts::kQuickCreateSummarySurface).empty());
    CHECK_FALSE(Run("draft.list").Ok); // not an empty list: that would say nothing is kept
}

TEST_CASE("draft.list: says which drafts are kept, never what they hold") {
    smatchet_tests::TestEnvGuard env;
    RunningStore store;
    REQUIRE(drafts::Put("comments", "PROJ-1", "a secret thought", "what it was before"));
    REQUIRE(Run("draft.save", {{"summary", "four"}}).Ok);
    const CommandResult listed = Run("draft.list");
    REQUIRE(listed.Ok);
    REQUIRE(listed.Data);
    const nlohmann::json& items = (*listed.Data)["items"];
    REQUIRE(items.size() == 3);
    CHECK(items[0]["surface"] == "comments");
    CHECK(items[0]["scope"] == "PROJ-1");
    CHECK(items[0]["textBytes"] == 16);
    CHECK(items[0]["updatedUnixMs"].get<long long>() > 0);
    CHECK(items[1]["surface"] == drafts::kQuickCreateSavedByCommandSurface);
    CHECK(items[2]["surface"] == drafts::kQuickCreateSummarySurface);
    CHECK(items[2]["textBytes"] == 4);
    const std::string wire = listed.Data->dump();
    CHECK(wire.find("secret") == std::string::npos);
    CHECK(wire.find("before") == std::string::npos);

    const CommandResult page = Run("draft.list", {{"limit", 1}, {"offset", 2}});
    REQUIRE(page.Ok);
    REQUIRE((*page.Data)["items"].size() == 1);
    CHECK((*page.Data)["items"][0]["textBytes"] == 4);
}

TEST_CASE("draft.save: the kept text is marked as a command's, and an earlier draft's notes do not stick to it") {
    smatchet_tests::TestEnvGuard env;
    RunningStore store;
    REQUIRE(drafts::Put(drafts::kQuickCreateMaybeCreatedSurface, drafts::kQuickCreateScope, "1"));
    REQUIRE(drafts::Put(drafts::kQuickCreateMentionSiteSurface, drafts::kQuickCreateScope, "Jira@example.invalid"));
    REQUIRE(Run("draft.save", {{"description", "from a client"}}).Ok);
    CHECK(Kept(drafts::kQuickCreateSavedByCommandSurface) == "1");
    CHECK(Kept(drafts::kQuickCreateMaybeCreatedSurface).empty());
    CHECK(Kept(drafts::kQuickCreateMentionSiteSurface).empty()); // it would vouch for the client's mention tokens
}

TEST_CASE("draft.save: its text is never there without its note, whenever the window reads or erases") {
    smatchet_tests::TestEnvGuard env;
    RunningStore store;
    std::atomic<bool> stop{false};
    std::thread client([&stop] {
        while (!stop.load()) {
            Run("draft.save", {{"summary", "from a client"}, {"description", "its text"}});
        }
    });
    int seen = 0;
    int unmarked = 0;
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    while (seen < 300 && std::chrono::steady_clock::now() < until) {
        const auto kept = drafts::GetAll(drafts::kQuickCreateScope, drafts::QuickCreateSurfaces());
        const std::size_t texts =
            kept.count(drafts::kQuickCreateSummarySurface) + kept.count(drafts::kQuickCreateDescriptionSurface);
        if (texts != 0) {
            ++seen;
            unmarked += (texts != 2 || kept.count(drafts::kQuickCreateSavedByCommandSurface) == 0) ? 1 : 0;
        }
        drafts::EraseAll(drafts::kQuickCreateScope, drafts::QuickCreateSurfaces());
    }
    stop.store(true);
    client.join();
    CHECK(seen == 300);
    CHECK(unmarked == 0);
}

TEST_CASE("draft.save: a full store refuses, and every draft the user typed stays") {
    smatchet_tests::TestEnvGuard env;
    RunningStore store;
    const drafts::DraftLimits limits;
    SUBCASE("as many drafts as it keeps") {
        // Room for one more, and the command needs three.
        const std::size_t typed = limits.MaxEntries - 1;
        for (std::size_t i = 0; i < typed; ++i) {
            REQUIRE(drafts::Put("comments", "PROJ-" + std::to_string(i), "typed"));
        }
        const CommandResult refused = Run("draft.save", {{"summary", "one"}, {"description", "two"}});
        CHECK_FALSE(refused.Ok);
        CHECK(refused.Error.Code == ErrorCode::HandlerError);
        CHECK(KeptCount() == typed);
    }
    SUBCASE("as many bytes as it keeps") {
        const std::string large(limits.MaxTotalBytes / 5, 'x');
        for (int i = 0; i < 4; ++i) {
            REQUIRE(drafts::Put("comments", "PROJ-" + std::to_string(i), large));
        }
        REQUIRE(drafts::Put("comments", "PROJ-4", large.substr(1000)));
        CHECK_FALSE(Run("draft.save", {{"summary", "s"}, {"description", std::string(2000, 'd')}}).Ok);
        CHECK(KeptCount() == 5);
    }
    CHECK(Kept(drafts::kQuickCreateSummarySurface).empty());
    CHECK(Kept(drafts::kQuickCreateSavedByCommandSurface).empty());
}

TEST_CASE("PutIfNone: a text over the store's bound stores none of the texts") {
    smatchet_tests::TestEnvGuard env;
    RunningStore store;
    const std::string tooLarge(2u * 1024u * 1024u, 'x');
    CHECK(drafts::PutIfNone("scope", {{"first", "kept?"}, {"second", tooLarge}}, {}) ==
          drafts::PutIfNoneResult::Rejected);
    CHECK(KeptCount() == 0);
}
