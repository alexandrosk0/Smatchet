#include <doctest/doctest.h>

#include "Ui/CjkFontFilesPure.h"

#include <set>
#include <string>
#include <vector>

using smatchet::ui::CjkFontFiles;

namespace {

bool Names(const std::string& path, const char* part) { return path.find(part) != std::string::npos; }

} // namespace

TEST_CASE("CjkFontFiles: the user's own language comes first, the Chinese font otherwise") {
    CHECK(Names(CjkFontFiles("ja").front(), "YuGoth"));
    CHECK(Names(CjkFontFiles("ko").front(), "malgun"));
    CHECK(Names(CjkFontFiles("zh").front(), "msyh"));
    CHECK(Names(CjkFontFiles("en").front(), "msyh"));
    CHECK(Names(CjkFontFiles("").front(), "msyh"));
}

TEST_CASE("CjkFontFiles: every order holds the same three fonts") {
    const std::vector<std::string> base = CjkFontFiles("");
    const std::set<std::string> all(base.begin(), base.end());
    CHECK(all.size() == 3);
    for (const char* language : {"ja", "ko", "zh"}) {
        const std::vector<std::string> files = CjkFontFiles(language);
        CHECK(files.size() == 3);
        CHECK(std::set<std::string>(files.begin(), files.end()) == all);
    }
}
