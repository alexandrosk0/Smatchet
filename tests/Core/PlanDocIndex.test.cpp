// Plan Docs viewer: which documents it lists (#3260) and how it opens one (#3262).

#include "../support/TestEnvGuard.h"

#include "Ui/PlanDocIndex.h"

#include <doctest/doctest.h>

#include <ghc/filesystem.hpp>

#include <string>
#include <vector>

namespace fs = ghc::filesystem;

namespace {

void Put(const fs::path& path, const std::string& text) {
    fs::create_directories(path.parent_path());
    fs::ofstream out(path, std::ios::binary);
    REQUIRE(out.is_open());
    out << text;
}

/// A folder of its own under the test environment, removed with it.
struct Tree {
    smatchet_tests::TestEnvGuard env;
    fs::path root;
    Tree() : root(fs::absolute(env.Dir()) / "checkout") { fs::create_directories(root); }
};

} // namespace

TEST_CASE("PlanDocIndex: lists active plans, shipped plans and ADRs from anywhere inside the checkout (#3260)") {
    Tree t;
    Put(t.root / "docs/plans/active/foo.md", "b");
    Put(t.root / "docs/plans/active/bar.md", "a");
    Put(t.root / "docs/plans/active/notes.txt", "not a document");
    Put(t.root / "docs/plans/shipped/s.MD", "s");
    Put(t.root / "docs/adr/0001-x.md", "x");
    Put(t.root / "docs/plans/deferred/baz.md", "not scanned");
    fs::create_directories(t.root / "build/bin");

    const smatchet::plan_docs::IndexResult found = smatchet::plan_docs::BuildIndex(t.root / "build/bin");
    CHECK(found.repoRoot == t.root);
    std::vector<std::string> relative;
    for (const std::string& file : found.files) {
        relative.push_back(file.substr(t.root.generic_string().size() + 1));
    }
    CHECK(relative == std::vector<std::string>{"docs/plans/active/bar.md", "docs/plans/active/foo.md",
                                               "docs/plans/shipped/s.MD", "docs/adr/0001-x.md"});
}

TEST_CASE("PlanDocIndex: one of the folders is enough to recognise a checkout") {
    Tree t;
    Put(t.root / "docs/adr/0001-x.md", "x");
    CHECK(smatchet::plan_docs::BuildIndex(t.root).files.size() == 1);
}

TEST_CASE("PlanDocIndex: no checkout, no files") {
    Tree t;
    fs::create_directories(t.root / "docs/guides");
    CHECK(smatchet::plan_docs::FindRepoRoot(t.root, 0).empty());
}

TEST_CASE("PlanDocIndex: a document whose path is not ASCII is read (#3262)") {
    // Fails on Windows when the UTF-8 path is opened as a narrow string.
    Tree t;
    const fs::path doc = t.root / u8"Jos\u00e9 \u65e5\u672c" / u8"r\u00e9sum\u00e9.md";
    Put(doc, "# Title");
    bool oversize = true;
    bool readable = false;
    CHECK(smatchet::plan_docs::ReadCapped(doc.generic_string(), 100, oversize, readable) == "# Title");
    CHECK_FALSE(oversize);
    CHECK(readable);
}

TEST_CASE("PlanDocIndex: a read stops at the cap and says so; a missing file reads as empty") {
    Tree t;
    Put(t.root / "big.md", "0123456789");
    const std::string path = (t.root / "big.md").generic_string();
    bool oversize = false;
    bool readable = false;
    CHECK(smatchet::plan_docs::ReadCapped(path, 4, oversize, readable) == "0123");
    CHECK(oversize);
    CHECK(smatchet::plan_docs::ReadCapped(path, 10, oversize, readable) == "0123456789");
    CHECK_FALSE(oversize);
    CHECK(smatchet::plan_docs::ReadCapped((t.root / "none.md").generic_string(), 10, oversize, readable).empty());
    CHECK_FALSE(oversize);
    CHECK_FALSE(readable);
    // An empty file reads as empty too, but it was read.
    Put(t.root / "empty.md", "");
    CHECK(smatchet::plan_docs::ReadCapped((t.root / "empty.md").generic_string(), 10, oversize, readable).empty());
    CHECK(readable);
}
