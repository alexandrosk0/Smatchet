// The people popup's decisions — plan input-ux-w3-description-templates, S4.

#include "Ui/ComposerMentionPure.h"

#include <doctest/doctest.h>

#include <string>
#include <vector>

namespace cm = smatchet::ui::composer;

namespace {

// The trigger for text whose caret is marked with `|`.
cm::MentionTrigger At(const std::string& marked) {
    const std::size_t caret = marked.find('|');
    REQUIRE(caret != std::string::npos);
    const std::string text = marked.substr(0, caret) + marked.substr(caret + 1);
    return cm::FindMentionTrigger(text.data(), text.size(), caret);
}

TrackerUser User(const std::string& id, const std::string& name, const std::string& type = "atlassian") {
    TrackerUser u;
    u.AccountId = id;
    u.DisplayName = name;
    u.AccountType = type;
    return u;
}

std::vector<std::string> Names(const std::string& query, const std::vector<TrackerUser>& roster,
                               const std::vector<TrackerUser>* found = nullptr) {
    smatchet::textmatch::Scratch scratch;
    std::vector<std::string> out;
    for (const cm::MentionCandidate& c : cm::RankMentionCandidates(query, roster, found, scratch)) {
        out.push_back(c.DisplayName);
    }
    return out;
}

} // namespace

TEST_CASE("ComposerMentionPure: where an at sign opens the popup") {
    for (const char* open : {"@|", "@jo|", "hi @jo|", "hi\n@jo|", "(@jo|", "[@jo|", "\"@jo|", "'@jo|", "a\t@jo|"}) {
        CAPTURE(open);
        CHECK(At(open).Active);
    }
    for (const char* shut : {"|", "|@jo", "a@b|", "jo|", "@@jo|", "@ |", "@jo\n|", "@jo\t|", "-@jo|"}) {
        CAPTURE(shut);
        CHECK_FALSE(At(shut).Active);
    }
    const cm::MentionTrigger t = At("hi @jo| there");
    CHECK(t.At == 3);
    CHECK(t.End == 6);
    CHECK(t.Query == "jo");
    CHECK_FALSE(cm::FindMentionTrigger(nullptr, 0, 0).Active);
    CHECK_FALSE(cm::FindMentionTrigger("@a", 2, 3).Active);
}

TEST_CASE("ComposerMentionPure: query bounds") {
    CHECK(At("@jo sm|").Query == "jo sm");
    CHECK(At("@jo |").Active);
    CHECK_FALSE(At("@jo sm |").Active);
    CHECK_FALSE(At("@jo  |").Active);
    CHECK(At("@" + std::string(cm::kMaxMentionQueryBytes, 'a') + "|").Active);
    CHECK_FALSE(At("@" + std::string(cm::kMaxMentionQueryBytes + 1, 'a') + "|").Active);
    // Multi-byte text before and inside the query: offsets are bytes.
    const cm::MentionTrigger t = At("\xC3\xA9 @Zo\xC3\xAB|");
    CHECK(t.At == 3);
    CHECK(t.Query == "Zo\xC3\xAB");
}

TEST_CASE("ComposerMentionPure: no popup in code or in a written token") {
    CHECK_FALSE(At("`x @jo|`").Active);
    CHECK_FALSE(At("``x ` @jo|``").Active);
    CHECK(At("`x` @jo|").Active);
    CHECK(At("`x @jo|").Active);     // a lone backtick opens nothing
    CHECK(At("\\`x @jo|`").Active);  // an escaped one neither
    CHECK(At("`x\n\n@jo|`").Active); // a span ends with its paragraph
    CHECK_FALSE(At("```\n@jo|\n```").Active);
    CHECK_FALSE(At("~~~\n@jo|").Active); // a fence still being written
    CHECK(At("```\nx\n```\n@jo|").Active);
    CHECK_FALSE(At("[@Jo|](mention:abc)").Active);
    CHECK_FALSE(At("[@Jo Smith|](mention:abc) x").Active);
    CHECK(At("[@Jo](mention:abc) @sm|").Active);
}

TEST_CASE("ComposerMentionPure: candidates") {
    const std::vector<TrackerUser> roster = {User("1", "Marjorie Jones"),
                                             User("2", "Jo Smith"),
                                             User("3", "Build Bot", "app"),
                                             User("4", "Jo Portal", "customer"),
                                             User("", "Jo NoId"),
                                             User("bad id)", "Jo BadId"),
                                             User("5", "")};
    CHECK(Names("jo", roster) == std::vector<std::string>{"Jo Smith", "Marjorie Jones"});
    CHECK(Names("bot", roster).empty());
    CHECK(Names("", roster).size() == 2); // a bare at sign lists the saved people

    // Letters in order are listed only while nobody matches as written.
    CHECK(Names("jsm", roster) == std::vector<std::string>{"Jo Smith"});
    CHECK(Names("smith", {User("1", "S M I T H"), User("2", "Jo Smith")}) == std::vector<std::string>{"Jo Smith"});

    // Found people merge by account id; one found by something other than the name comes last.
    const std::vector<TrackerUser> found = {User("9", "Ann Other"), User("2", "Jo Smith"), User("8", "Jo Zed"),
                                            User("7", "Jo App", "app")};
    const std::vector<std::string> merged = Names("jo", roster, &found);
    REQUIRE(merged.size() == 4);
    CHECK(merged.back() == "Ann Other");

    std::vector<TrackerUser> many;
    for (int i = 0; i < 20; ++i) {
        many.push_back(User("id" + std::to_string(i), "Jo " + std::to_string(i)));
    }
    CHECK(Names("jo", many).size() == cm::kMaxMentionRows);
}

TEST_CASE("ComposerMentionPure: keys") {
    CHECK_FALSE(cm::DecideMentionKeys(false, 3, false).Escape);
    CHECK_FALSE(cm::DecideMentionKeys(false, 3, false).Rows);
    CHECK(cm::DecideMentionKeys(true, 3, false).Escape);
    CHECK(cm::DecideMentionKeys(true, 3, false).Rows);
    CHECK(cm::DecideMentionKeys(true, 0, false).Escape);
    CHECK_FALSE(cm::DecideMentionKeys(true, 0, false).Rows); // Enter types a new line, Tab moves on
    CHECK_FALSE(cm::DecideMentionKeys(true, 3, true).Rows);  // Ctrl+Enter still submits
    CHECK(cm::DecideMentionKeys(true, 3, true).Escape);      // Shift still down from typing the @

    CHECK(cm::MoveMentionHighlight(0, 1, 3) == 1);
    CHECK(cm::MoveMentionHighlight(2, 1, 3) == 0);
    CHECK(cm::MoveMentionHighlight(0, -1, 3) == 2);
    CHECK(cm::MoveMentionHighlight(7, 1, 3) == 0);
    CHECK(cm::MoveMentionHighlight(5, 1, 0) == 0);
}

TEST_CASE("ComposerMentionPure: search timing and keys") {
    CHECK_FALSE(cm::MentionSearchDue(1, 1.0, false));
    CHECK_FALSE(cm::MentionSearchDue(2, 0.1, false));
    CHECK(cm::MentionSearchDue(2, 0.22, false));
    CHECK_FALSE(cm::MentionSearchDue(2, 1.0, true)); // one search at a time

    CHECK(cm::MentionSearchKey("jira|a", "Jo ") == cm::MentionSearchKey("jira|a", "jo"));
    CHECK(cm::MentionSearchKey("jira|a", "jo") != cm::MentionSearchKey("jira|a", "joe"));
    CHECK(cm::MentionSearchKey("jira|a", "jo") != cm::MentionSearchKey("jira|b", "jo"));
}

TEST_CASE("ComposerMentionPure: the cue never claims more than is known") {
    cm::MentionCueInputs in;
    in.Offline = true;
    CHECK(cm::DecideMentionCue(in) == cm::MentionCue::NothingSaved);
    in.RosterEmpty = false;
    CHECK(cm::DecideMentionCue(in) == cm::MentionCue::NoSavedMatch);
    in.HasRows = true;
    CHECK(cm::DecideMentionCue(in) == cm::MentionCue::SavedOnly);

    in.Offline = false;
    CHECK(cm::DecideMentionCue(in) == cm::MentionCue::None);
    in.HasRows = false;
    CHECK(cm::DecideMentionCue(in) == cm::MentionCue::KeepTyping);
    in.QuerySearchable = true;
    CHECK(cm::DecideMentionCue(in) == cm::MentionCue::Searching);
    in.SearchFailed = true;
    CHECK(cm::DecideMentionCue(in) == cm::MentionCue::SearchFailed);
    in.SearchFailed = false;
    in.AnswerLive = true;
    CHECK(cm::DecideMentionCue(in) == cm::MentionCue::NoMatch);
    in.HasRows = true;
    CHECK(cm::DecideMentionCue(in) == cm::MentionCue::None);
}

TEST_CASE("ComposerMentionPure: accepting a row") {
    const std::string text = "\xC3\xA9 @Zo\xC3\xAB!";
    const cm::MentionTrigger t = cm::FindMentionTrigger(text.data(), text.size(), text.size() - 1);
    REQUIRE(t.Active);
    const cm::MentionSplice s = cm::MakeMentionSplice(t, {"557058:ab", "Zo\xC3\xAB [QA]"});
    REQUIRE(s.Pending);
    CHECK(s.Text == "[@Zo\xC3\xAB \\[QA\\]](mention:557058:ab) ");
    CHECK(cm::MentionSpliceMatches(s, text.data(), text.size()));
    CHECK(text.substr(0, s.Begin) == "\xC3\xA9 ");
    CHECK(text.substr(s.End) == "!");

    // The text changed under it: nothing is replaced.
    CHECK_FALSE(cm::MentionSpliceMatches(s, "\xC3\xA9 @Zoe !", 9));
    CHECK_FALSE(cm::MentionSpliceMatches(s, text.data(), 4));
    CHECK_FALSE(cm::MentionSpliceMatches(cm::MentionSplice(), text.data(), text.size()));

    const std::size_t after = text.size() - (s.End - s.Begin) + s.Text.size();
    CHECK(cm::MentionSpliceFits(s, text.size(), after + 1));
    CHECK_FALSE(cm::MentionSpliceFits(s, text.size(), after)); // no room for the NUL

    CHECK_FALSE(cm::MakeMentionSplice(t, {"bad id", "X"}).Pending);
    CHECK_FALSE(cm::MakeMentionSplice(cm::MentionTrigger(), {"1", "X"}).Pending);
}

TEST_CASE("ComposerMentionPure: tokens go only to the site that was listed") {
    const std::string text = "hi [@Jo](mention:1)";
    const std::string siteA = "Jira@a.example#1";
    const std::string siteB = "Jira@b.example#1";
    CHECK(cm::MentionTextForSend(text, true, siteA, siteA, siteA) == text);
    CHECK(cm::MentionTextForSend(text, true, siteA, siteB, siteB) == "hi @Jo");
    CHECK(cm::MentionTextForSend(text, false, "Plane@a/ws", "Plane@a/ws", siteA) == "hi @Jo");
    CHECK(cm::MentionTextForSend(text, true, "", "", siteA) == "hi @Jo");
    // After a Jira site switch the pane keeps its old key until it has synced, while the send goes to the new site.
    CHECK(cm::MentionTextForSend(text, true, siteA, siteA, siteB) == "hi @Jo");
    // The active Jira site says nothing about another tracker.
    CHECK(cm::MentionTextForSend(text, true, "Other@a/ws", "Other@a/ws", siteB) == text);
    // Stored text: kept for the pane it was written for, plain for any other or when that is not known.
    CHECK(cm::MentionTextFromStore(text, "jira|a", "jira|a") == text);
    CHECK(cm::MentionTextFromStore(text, "jira|a", "jira|b") == "hi @Jo");
    CHECK(cm::MentionTextFromStore(text, "", "") == "hi @Jo");
}
