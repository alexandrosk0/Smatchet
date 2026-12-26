// QuerySuggestMemo: the query box's suggestion list is built again only when something it depends on changed (#2965).

#include <doctest/doctest.h>

#include "Ui/QuerySuggestMemo.h"

#include <stdexcept>
#include <string>

namespace {

struct Box {
    QuerySuggestMemo Memo;
    int Builds = 0;
    QuerySuggestBuild Out;
    QuerySuggestMeta Meta;

    void Draw(int frame, const QuerySuggestInputs& inputs) {
        Memo.Fill(frame, inputs, Out, Meta, [this, &inputs](QuerySuggestBuild& out, QuerySuggestMeta& meta) {
            ++Builds;
            out.Items.push_back(QuerySuggestion{inputs.Text, inputs.Text});
            meta.UserSearchPrefix = inputs.Text;
        });
    }
};

} // namespace

TEST_CASE("QuerySuggestMemo: an unchanged box is built once and answers the same every frame") {
    Box box;
    QuerySuggestInputs inputs;
    inputs.Text = "assignee = a";
    for (int frame = 10; frame < 20; ++frame) {
        box.Out = QuerySuggestBuild();
        box.Meta = QuerySuggestMeta();
        box.Draw(frame, inputs);
        box.Draw(frame, inputs); // the arrow keys ask a second time in one frame
        REQUIRE(box.Out.Items.size() == 1);
        CHECK(box.Out.Items[0].Label == "assignee = a");
        CHECK(box.Meta.UserSearchPrefix == "assignee = a");
    }
    CHECK(box.Builds == 1);
}

TEST_CASE("QuerySuggestMemo: every input counts") {
    Box box;
    QuerySuggestInputs inputs;
    int frame = 1;
    box.Draw(frame++, inputs);
    int expected = 1;
    const int fields = 0;
    const int users = 0;
    const auto changed = [&]() {
        box.Draw(frame++, inputs);
        CHECK(box.Builds == ++expected);
    };
    inputs.Text = "a";
    changed();
    inputs.Cursor = 1;
    changed();
    inputs.SelectionStart = 1;
    changed();
    inputs.SelectionEnd = 1;
    changed();
    inputs.Kind = 1;
    changed();
    inputs.Fields = &fields;
    changed();
    inputs.FieldCount = 2;
    changed();
    inputs.Users = &users;
    changed();
    inputs.UserCount = 3;
    changed();
}

TEST_CASE("QuerySuggestMemo: a pause or a failed build leaves nothing to reuse") {
    Box box;
    QuerySuggestInputs inputs;
    box.Draw(1, inputs);
    box.Draw(3, inputs); // frame 2 drew no box: the catalogs may have been replaced twice since
    CHECK(box.Builds == 2);

    const auto failing = [](QuerySuggestBuild&, QuerySuggestMeta&) { throw std::runtime_error("no memory"); };
    inputs.Text = "x";
    CHECK_THROWS_AS(box.Memo.Fill(4, inputs, box.Out, box.Meta, failing), std::runtime_error);
    box.Draw(4, inputs);
    CHECK(box.Builds == 3);
}
