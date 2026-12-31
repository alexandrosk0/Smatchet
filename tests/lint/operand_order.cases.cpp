#include <algorithm>
#include <string>
#include <vector>

#include <doctest/doctest.h>

struct Rule {
    bool Filter(std::vector<int>& rows) const;
    int Pop();
    int Size() const;
    int Drain(std::vector<int>& rows);
};
int Fill(std::vector<int>* rows);
int Count(const std::vector<int>& rows);
int CountAt(const std::vector<int>* rows);
int* Find(std::vector<int>& rows, int id);
struct Rig {
    Rule rule;
    std::vector<int> rows;
};

TEST_CASE("the order of the two sides decides the result") {
    Rule rule;
    std::vector<int> rows;
    std::vector<int> ids;
    Rig rig;
    Rig other;
    CHECK(rule.Filter(rows) == (rows.size() != ids.size()));          // FLAG
    REQUIRE((rows.size() != ids.size()) == rule.Filter(rows));        // FLAG
    CHECK(Fill(&rows) == static_cast<int>(rows.size()));              // FLAG
    CHECK(rule.Pop() < rule.Size());                                  // FLAG
    CHECK_EQ(Fill(&rows), static_cast<int>(rows.size()));             // FLAG
    CHECK_EQ(static_cast<int>(rows.size()), Fill(&rows));             // FLAG
    CHECK((rule.Filter(rows) == rows.empty()));                       // FLAG
    CHECK(rig.rule.Filter(rig.rows) == rig.rows.empty());             // FLAG
    CHECK_EQ(rig.rule.Pop(), rig.rule.Size());                        // FLAG
    CHECK(rule.Drain(rows) == rule.Size());                           // FLAG
    CHECK(rig.rule.Drain(rig.rows) == rig.rule.Size());               // FLAG
    CHECK(Fill(&ids) + Fill(&rows) == static_cast<int>(rows.size())); // FLAG

    CHECK(rule.Filter(rows) == ids.empty());
    CHECK(Count(rows) == static_cast<int>(rows.size()));
    CHECK(CountAt(&rows) == static_cast<int>(rows.size()));
    CHECK(Find(rows, 7) == &rows[0]);
    CHECK(std::find(rows.begin(), rows.end(), 7) == rows.end());
    CHECK((rule.Filter(rows) && rows.empty()));
    CHECK_EQ(Fill(&rows), static_cast<int>(ids.size()));
    CHECK(rows.front() == rows.back());
    CHECK(rows.at(0) == static_cast<int>(rows.size()));
    CHECK(rig.rule.Filter(rig.rows) == other.rows.empty());
    CHECK(rig.rule.Filter(rig.rows) == (rig.rule.Size() == 0));
}
