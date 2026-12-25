// The new-issue row's draft as it is sent (Ui/NewIssueDraftPure.h): kept texts no column shows (#3180), and the parent
// across a second Create (#3254).
#include <doctest/doctest.h>

#include "StringUtil.h"
#include "Ui/GuardedFutureGet.h"
#include "Ui/NewIssueDraftPure.h"

#include <future>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <vector>

using smatchet::newissue::ApplyUndrawnKeptTexts;
using smatchet::newissue::CarryTypeByName;
using smatchet::newissue::FieldIsFull;
using smatchet::newissue::LaunchCreateOrFail;
using smatchet::newissue::MapParentCell;
using smatchet::newissue::ResolveCarriedType;
using smatchet::ui::CreateResultForFailedTask;
using smatchet::ui::GetFutureOr;

namespace {

std::vector<char> Buffer(const std::string& text) {
    std::vector<char> buf(text.begin(), text.end());
    buf.push_back('\0');
    return buf;
}

} // namespace

TEST_CASE("NewIssueDraftPure: a kept text without a column replaces the inherited value (#3180)") {
    IssueDraft draft;
    draft.FieldValues["description"] = "another ticket's description";
    draft.FieldValues["summary"] = "typed in the box";
    const std::unordered_map<std::string, std::string> kept = {
        {"description", "what the user typed"}, {"environment", "Linux"}, {"summary", "older kept summary"}};
    const std::unordered_map<std::string, std::vector<char>> drawn = {{"summary", Buffer("typed in the box")}};

    ApplyUndrawnKeptTexts(draft, kept, drawn);

    CHECK(draft.FieldValues["description"] == "what the user typed");
    CHECK(draft.FieldValues["environment"] == "Linux");
    CHECK(draft.FieldValues["summary"] == "typed in the box"); // the drawn box wins
    CHECK(kept.size() == 3u);                                  // a failed create still has it
}

TEST_CASE("NewIssueDraftPure: an allocated but empty buffer does not hide a kept text") {
    IssueDraft draft;
    const std::unordered_map<std::string, std::string> kept = {{"environment", "Linux"}};
    const std::unordered_map<std::string, std::vector<char>> drawn = {{"environment", std::vector<char>()}};
    ApplyUndrawnKeptTexts(draft, kept, drawn);
    CHECK(draft.FieldValues["environment"] == "Linux");
}

TEST_CASE("NewIssueDraftPure: the parent cell becomes the parent key") {
    IssueDraft draft;
    draft.ParentKey = "OLD-1";
    draft.FieldValues["parent"] = "PROJ-7 - Some epic";
    MapParentCell(draft);
    CHECK(draft.ParentKey == "PROJ-7");
    CHECK(draft.FieldValues.count("parent") == 0);
}

TEST_CASE("NewIssueDraftPure: an emptied parent cell clears the parent") {
    IssueDraft draft;
    draft.ParentKey = "PROJ-7";
    draft.FieldValues["parent"] = "";
    MapParentCell(draft);
    CHECK(draft.ParentKey.empty());
    CHECK(draft.FieldValues.count("parent") == 0);
}

TEST_CASE("NewIssueDraftPure: every Create of one row sends the same parent (#3254)") {
    IssueDraft row; // "Open as draft" of a failed sub-task, in a view without a Parent column
    row.ParentKey = "PROJ-7";
    row.FieldValues["parent"] = "PROJ-7";
    for (int create = 0; create < 2; ++create) {
        IssueDraft sent = row;
        MapParentCell(sent);
        CHECK(sent.ParentKey == "PROJ-7");
        CHECK(sent.FieldValues.count("parent") == 0);
    }
    MapParentCell(row); // the mapping run twice on one draft keeps it too
    MapParentCell(row);
    CHECK(row.ParentKey == "PROJ-7");
}

TEST_CASE("NewIssueDraftPure: a create without a result is an ambiguous failure, never a throw (#3266)") {
    std::future<IssueCreateResult> broken;
    {
        std::promise<IssueCreateResult> dropped;
        broken = dropped.get_future();
    }
    const IssueCreateResult lost = GetFutureOr(broken, CreateResultForFailedTask);
    CHECK_FALSE(lost.Ok);
    CHECK_FALSE(lost.Error.empty());
    CHECK(IsAmbiguousCreateFailure(lost));
    CHECK_FALSE(IsOfflineQueueableFailure(lost)); // it may exist: never sent again on its own
    CHECK_FALSE(broken.valid());

    std::promise<IssueCreateResult> stopped;
    std::future<IssueCreateResult> threw = stopped.get_future();
    stopped.set_exception(std::make_exception_ptr(std::runtime_error("disk full")));
    const IssueCreateResult thrown = GetFutureOr(threw, CreateResultForFailedTask);
    CHECK(thrown.Error.find("disk full") != std::string::npos);
    CHECK(IsAmbiguousCreateFailure(thrown));

    std::promise<IssueCreateResult> odd;
    std::future<IssueCreateResult> threwOther = odd.get_future();
    odd.set_exception(std::make_exception_ptr(7));
    CHECK(IsAmbiguousCreateFailure(GetFutureOr(threwOther, CreateResultForFailedTask)));

    std::promise<IssueCreateResult> done;
    std::future<IssueCreateResult> ready = done.get_future();
    IssueCreateResult ok;
    ok.Ok = true;
    ok.IssueKey = "SMAT-1";
    done.set_value(ok);
    CHECK(GetFutureOr(ready, CreateResultForFailedTask).IssueKey == "SMAT-1");
}

TEST_CASE("NewIssueDraftPure: a create that cannot be started was not sent (#3266)") {
    std::future<IssueCreateResult> refused =
        LaunchCreateOrFail([]() -> std::future<IssueCreateResult> { throw std::runtime_error("no thread"); });
    REQUIRE(refused.valid());
    const IssueCreateResult result = GetFutureOr(refused, CreateResultForFailedTask);
    CHECK_FALSE(result.Ok);
    CHECK(result.Error.find("no thread") != std::string::npos);
    CHECK_FALSE(IsAmbiguousCreateFailure(result));

    std::promise<IssueCreateResult> running;
    std::future<IssueCreateResult> started = LaunchCreateOrFail([&running] { return running.get_future(); });
    IssueCreateResult ok;
    ok.IssueKey = "SMAT-2";
    running.set_value(ok);
    CHECK(GetFutureOr(started, CreateResultForFailedTask).IssueKey == "SMAT-2");
}

TEST_CASE("NewIssueDraftPure: a field is full once no whole character fits (#3259)") {
    std::vector<char> buf(16, '\0');
    CHECK_FALSE(FieldIsFull(buf));
    std::fill(buf.begin(), buf.begin() + 11, 'x');
    CHECK_FALSE(FieldIsFull(buf)); // 4 bytes left
    buf[11] = 'x';
    CHECK(FieldIsFull(buf));
    std::fill(buf.begin(), buf.end() - 1, 'x');
    CHECK(FieldIsFull(buf));
    buf[3] = '\0'; // shortened: what is behind the terminator does not count
    CHECK_FALSE(FieldIsFull(buf));
    CHECK_FALSE(FieldIsFull(std::vector<char>()));
}

TEST_CASE("Utf8PrefixLength: a cut never leaves half a character (#3266)") {
    const std::string text = "ab\xE2\x82\xAC"; // "ab" and the euro sign, 3 bytes
    CHECK(Utf8PrefixLength(text, 10) == 5);
    CHECK(Utf8PrefixLength(text, 5) == 5);
    CHECK(Utf8PrefixLength(text, 4) == 2);
    CHECK(Utf8PrefixLength(text, 3) == 2);
    CHECK(Utf8PrefixLength(text, 2) == 2);
    CHECK(Utf8PrefixLength(text, 0) == 0);
    CHECK(Utf8PrefixLength(std::string(), 4) == 0);
}

TEST_CASE("NewIssueDraftPure: a type carried to another project takes that project's id, or goes (#3269)") {
    const auto catalogWith = [](const std::string& id, const std::string& name) {
        TrackerField type;
        type.Id = "issuetype";
        TrackerFieldOption option;
        option.Id = id;
        option.Value = name;
        type.AllowedValueOptions.push_back(option);
        return std::vector<TrackerField>{type};
    };
    const auto carried = [](const std::string& id, const std::string& name) {
        IssueDraft draft;
        draft.IssueTypeId = id;
        draft.IssueTypeName = name;
        CarryTypeByName(draft);
        return draft;
    };

    IssueDraft draft = carried("10001", "Bug");
    CHECK(draft.IssueTypeId.empty()); // the old project's id is not sent, whatever happens to the catalog
    CHECK(draft.IssueTypeName == "Bug");
    ResolveCarriedType(draft, catalogWith("20007", "Bug"));
    CHECK(draft.IssueTypeId == "20007");
    CHECK(draft.IssueTypeName == "Bug");

    draft = carried("10001", "Bug");
    ResolveCarriedType(draft, catalogWith("20008", "Story")); // that project has no such type: ask again
    CHECK(draft.IssueTypeId.empty());
    CHECK(draft.IssueTypeName.empty());

    draft = carried("10001", "Bug");
    ResolveCarriedType(draft, {}); // no list: nothing is known, the name stays
    CHECK(draft.IssueTypeName == "Bug");

    draft = carried(std::string(), "20007"); // an id given as the open argument
    ResolveCarriedType(draft, catalogWith("20007", "Bug"));
    CHECK(draft.IssueTypeId == "20007");
    CHECK(draft.IssueTypeName == "Bug");
}
