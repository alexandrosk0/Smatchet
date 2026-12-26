// AiComposerPure.test.cpp — the message box of the Assistant: what Enter does during a reply, when the waiting message
// is sent, the wait before a dictated send, prompt recall, the command list and the size of the box.

#include "Ui/AiComposerPure.h"
#include "Ui/AiComposerSizePure.h"
#include "Ui/AiPromptRecallPure.h"
#include "Ui/AiSlashCommandPure.h"

#include <doctest/doctest.h>

#include <cstring>
#include <string>
#include <vector>

using namespace smatchet::ai;

namespace {

AiMessage Turn(const char* role, const std::string& content) {
    AiMessage m;
    m.Role = role;
    m.Content = content;
    return m;
}

ModelOption Model(const char* id, const char* name) {
    ModelOption m;
    m.Id = id;
    m.DisplayName = name;
    return m;
}

} // namespace

TEST_CASE("AiComposer: Enter sends, queues one message, then keeps the text") {
    CHECK(DecideAiSubmit(false, false, false) == AiSubmitAction::Send);
    CHECK(DecideAiSubmit(true, false, false) == AiSubmitAction::Queue);
    CHECK(DecideAiSubmit(true, false, true) == AiSubmitAction::QueueFull);
    CHECK(DecideAiSubmit(false, false, true) == AiSubmitAction::Send); // the slot is for a reply that is coming in
    for (const bool inFlight : {false, true}) {
        CHECK(DecideAiSubmit(inFlight, true, false) == AiSubmitAction::Ignore);
    }
}

TEST_CASE("AiComposer: the waiting message is sent only after a complete answer") {
    CHECK(DecideAiQueueStep(true, true, true) == AiQueueStep::Wait);
    CHECK(DecideAiQueueStep(false, true, true) == AiQueueStep::Send);
    CHECK(DecideAiQueueStep(false, false, true) == AiQueueStep::GiveBack); // stopped or failed
    CHECK(DecideAiQueueStep(false, true, false) == AiQueueStep::GiveBack); // would need the user first

    CHECK(AiLastReplyComplete("assistant", "an answer"));
    CHECK(AiLastReplyComplete("assistant", ""));
    CHECK_FALSE(AiLastReplyComplete("assistant", "half an ans\n[cancelled]"));
    CHECK_FALSE(AiLastReplyComplete("user", "a question"));
    CHECK_FALSE(AiLastReplyComplete("", ""));
}

TEST_CASE("AiComposer: texts are joined without losing or gluing anything") {
    CHECK(AiJoinQueuedAndTyped("first", "second") == "first\nsecond");
    CHECK(AiJoinQueuedAndTyped("first", "") == "first");
    CHECK(AiJoinQueuedAndTyped("", "second") == "second");
    CHECK(AiAppendDictated("typed", "spoken") == "typed spoken");
    CHECK(AiAppendDictated("typed ", "spoken") == "typed spoken");
    CHECK(AiAppendDictated("typed", " spoken") == "typed spoken");
    CHECK(AiAppendDictated("", " spoken") == " spoken");
}

TEST_CASE("AiComposer: a cut never splits a character") {
    const std::string text = "ab\xC3\xA9"; // "ab" and a two-byte letter
    CHECK(AiWholeCharBytes(text, 10) == 4);
    CHECK(AiWholeCharBytes(text, 4) == 4);
    CHECK(AiWholeCharBytes(text, 3) == 2);
    CHECK(AiWholeCharBytes(text, 0) == 0);
}

TEST_CASE("AiComposer: a dictated message is sent after the wait") {
    AiAutoSendCountdown wait;
    CHECK(wait.Step(0.0, 1, "hi.") == AiAutoSendStep::Idle);
    wait.Start(10.0, 5, "hi.");
    CHECK(wait.Active());
    CHECK(wait.Step(10.0, 5, "hi.") == AiAutoSendStep::Waiting); // in the frame that started it
    CHECK(wait.Step(11.4, 6, "hi.") == AiAutoSendStep::Waiting);
    CHECK(wait.Step(11.5, 7, "hi.") == AiAutoSendStep::SendNow);
    CHECK(wait.Step(12.0, 8, "hi.") == AiAutoSendStep::Idle); // once
}

TEST_CASE("AiComposer: Esc, an edit and an empty box end the wait") {
    AiAutoSendCountdown wait;
    wait.Start(0.0, 1, "");
    CHECK_FALSE(wait.Active());

    wait.Start(0.0, 1, "hi.");
    wait.Cancel();
    CHECK(wait.Step(9.0, 2, "hi.") == AiAutoSendStep::Idle);

    wait.Start(0.0, 1, "hi.");
    CHECK(wait.Step(1.0, 2, "hi. x") == AiAutoSendStep::Idle);
    CHECK(wait.Step(9.0, 3, "hi.") == AiAutoSendStep::Idle); // typing the same text again does not bring it back
}

TEST_CASE("AiComposer: the full wait starts again after a hold and after frames without the cue") {
    AiAutoSendCountdown wait;
    wait.Start(0.0, 1, "hi.");
    wait.Hold(5.0);
    CHECK(wait.Step(6.0, 2, "hi.") == AiAutoSendStep::Waiting);
    CHECK(wait.Step(6.5, 3, "hi.") == AiAutoSendStep::SendNow);

    wait.Start(10.0, 10, "hi.");
    CHECK(wait.Step(11.0, 11, "hi.") == AiAutoSendStep::Waiting);
    CHECK(wait.Step(60.0, 900, "hi.") == AiAutoSendStep::Waiting); // back from another page
    CHECK(wait.Step(61.4, 901, "hi.") == AiAutoSendStep::Waiting);
    CHECK(wait.Step(61.5, 902, "hi.") == AiAutoSendStep::SendNow);
}

TEST_CASE("AiPromptRecall: only the user's messages, newest first, repeats once, none that cannot fit") {
    const std::vector<AiMessage> history = {Turn("user", "one"),     Turn("assistant", "a"), Turn("user", "two"),
                                            Turn("assistant", "b"),  Turn("user", "two"),    Turn("user", ""),
                                            Turn("user", "too long")};
    CHECK(AiPromptsNewestFirst(history, 5) == std::vector<std::string>{"two", "one"});
    CHECK(AiPromptsNewestFirst(history, 8) == std::vector<std::string>{"too long", "two", "one"});
}

TEST_CASE("AiPromptRecall: Up goes back, Down comes forward to the empty box") {
    const std::vector<std::string> prompts = {"new", "old"};
    AiPromptRecall recall;
    std::string box;
    CHECK_FALSE(recall.Step(prompts, box, false, box)); // nothing newer than the empty box
    CHECK(recall.Step(prompts, box, true, box));
    CHECK(box == "new");
    CHECK(recall.Step(prompts, box, true, box));
    CHECK(box == "old");
    CHECK_FALSE(recall.Step(prompts, box, true, box)); // the oldest stays
    CHECK(box == "old");
    CHECK(recall.Step(prompts, box, false, box));
    CHECK(box == "new");
    CHECK(recall.Step(prompts, box, false, box));
    CHECK(box.empty());
}

TEST_CASE("AiPromptRecall: a changed prompt belongs to the user, an emptied box starts from the newest again") {
    const std::vector<std::string> prompts = {"new", "old"};
    AiPromptRecall recall;
    std::string box;
    CHECK_FALSE(recall.Step(prompts, "typed", true, box));
    CHECK(recall.Step(prompts, "", true, box));
    CHECK(recall.Step(prompts, box, true, box));
    CHECK_FALSE(recall.Step(prompts, box + "!", true, box));
    CHECK(recall.Step(prompts, "", true, box));
    CHECK(box == "new");
    CHECK_FALSE(AiPromptRecall().Step({}, "", true, box));
}

TEST_CASE("AiPromptRecall: first and last line of a multiline text") {
    const char* text = "ab\ncd";
    CHECK(AiCaretOnFirstLine(text, 0));
    CHECK(AiCaretOnFirstLine(text, 2));
    CHECK_FALSE(AiCaretOnFirstLine(text, 3));
    CHECK_FALSE(AiCaretOnLastLine(text, 5, 2));
    CHECK(AiCaretOnLastLine(text, 5, 3));
    CHECK(AiCaretOnLastLine("", 0, 0));
}

TEST_CASE("AiSlash: the two commands are listed while one is typed") {
    const std::vector<ModelOption> models;
    AiSlashList list = BuildAiSlashList("/", models);
    REQUIRE(list.Rows.size() == 2);
    CHECK(list.IsCommand);
    CHECK(list.Rows[0].Kind == AiSlashKind::Clear);
    CHECK(list.Rows[1].Kind == AiSlashKind::Model);

    list = BuildAiSlashList("/mo", models);
    REQUIRE(list.Rows.size() == 1);
    CHECK(list.Rows[0].Kind == AiSlashKind::Model);
    list = BuildAiSlashList("/clear ", models);
    REQUIRE(list.Rows.size() == 1);
    CHECK(list.Rows[0].Kind == AiSlashKind::Clear);
}

TEST_CASE("AiSlash: any other text is a message") {
    for (const char* text : {"", "hello", " /clear", "/usr/bin fails", "/clearx", "/clear now", "/clear\nand more"}) {
        CAPTURE(text);
        const AiSlashList list = BuildAiSlashList(text, std::vector<ModelOption>());
        CHECK_FALSE(list.IsCommand);
        CHECK(list.Rows.empty());
    }
}

TEST_CASE("AiSlash: /model filters the catalog by id and name, any case") {
    const std::vector<ModelOption> models = {Model("gpt-4o", "GPT 4 Omni"), Model("o3", "Reasoner")};
    CHECK(BuildAiSlashList("/model ", models).Rows.size() == 3); // the default comes first
    CHECK(BuildAiSlashList("/model ", models).Rows[0].ModelId.empty());
    AiSlashList list = BuildAiSlashList("/model omni", models);
    REQUIRE(list.Rows.size() == 1);
    CHECK(list.Rows[0].ModelId == "gpt-4o");
    list = BuildAiSlashList("/model O3 ", models);
    REQUIRE(list.Rows.size() == 1);
    CHECK(list.Rows[0].ModelId == "o3");
    list = BuildAiSlashList("/model omni gpt", models); // words in any order
    REQUIRE(list.Rows.size() == 1);
    CHECK(list.Rows[0].ModelId == "gpt-4o");
    CHECK(BuildAiSlashList("/model gni", models).Rows.empty()); // letters in order are no match
    list = BuildAiSlashList("/model Def", models);
    REQUIRE(list.Rows.size() == 1);
    CHECK(list.Rows[0].ModelId.empty());
    list = BuildAiSlashList("/model zzz", models);
    CHECK(list.Rows.empty());
    CHECK(list.IsCommand); // still not a message
}

TEST_CASE("AiSlash: the exact id or name comes first, so Enter picks it") {
    const std::vector<ModelOption> models = {Model("gpt-4o", "GPT-4o"), Model("gpt-4-turbo", "GPT-4 Turbo"),
                                             Model("gpt-4", "Classic"), Model("o3", "Classic Plus")};
    AiSlashList list = BuildAiSlashList("/model GPT-4", models);
    REQUIRE(list.Rows.size() == 3);
    CHECK(list.Rows[0].ModelId == "gpt-4");
    CHECK(list.Rows[1].ModelId == "gpt-4o"); // the others keep the catalog's order
    CHECK(list.Rows[2].ModelId == "gpt-4-turbo");
    list = BuildAiSlashList("/model classic plus", models);
    REQUIRE_FALSE(list.Rows.empty());
    CHECK(list.Rows[0].ModelId == "o3");
}

TEST_CASE("AiSlash: a provider without a catalog takes the typed name") {
    const AiSlashList list = BuildAiSlashList("/model  llama3:8b", std::vector<ModelOption>());
    REQUIRE(list.Rows.size() == 1);
    CHECK(list.Rows[0].ModelId == "llama3:8b");
}

TEST_CASE("AiSlash: the selection wraps") {
    CHECK(StepAiSlashSelection(0, 3, true) == 1);
    CHECK(StepAiSlashSelection(2, 3, true) == 0);
    CHECK(StepAiSlashSelection(0, 3, false) == 2);
    CHECK(StepAiSlashSelection(0, 0, true) == 0);
}

TEST_CASE("AiComposerSize: the box follows its lines between 4 and 10, and leaves the conversation half the panel") {
    CHECK(AiComposerLineCount("", 0) == 1);
    CHECK(AiComposerLineCount("a\nb\n", 4) == 3);
    CHECK(AiComposerHeight(1, 10.0f, 6.0f, 1000.0f) == doctest::Approx(40.0f));
    CHECK(AiComposerHeight(3, 10.0f, 6.0f, 1000.0f) == doctest::Approx(40.0f));
    CHECK(AiComposerHeight(4, 10.0f, 6.0f, 1000.0f) == doctest::Approx(46.0f)); // the frame hides no part of a line
    CHECK(AiComposerHeight(7, 10.0f, 6.0f, 1000.0f) == doctest::Approx(76.0f));
    CHECK(AiComposerHeight(50, 10.0f, 6.0f, 1000.0f) == doctest::Approx(106.0f));
    CHECK(AiComposerHeight(50, 10.0f, 6.0f, 120.0f) == doctest::Approx(60.0f));
    CHECK(AiComposerHeight(50, 10.0f, 6.0f, 20.0f) == doctest::Approx(40.0f)); // never under 4 lines
}

TEST_CASE("AiComposerSize: the counter shows from 80 percent") {
    CHECK_FALSE(AiComposerShowsCounter(79, 100));
    CHECK(AiComposerShowsCounter(80, 100));
    CHECK(AiComposerShowsCounter(100, 100));
    CHECK_FALSE(AiComposerShowsCounter(0, 0));
}
