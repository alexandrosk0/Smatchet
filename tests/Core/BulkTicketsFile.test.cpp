// The files of bulk import and export are opened under the name the user gave, in any alphabet.

#include "NonAsciiFolder.h"
#include "Ui/BulkTicketsFile.h"

#include <doctest/doctest.h>
#include <ghc/filesystem.hpp>

#include <string>

TEST_SUITE("BulkTicketsFile") {

    TEST_CASE("an export with a Greek name is saved under that name and read back") {
        const NonAsciiFolder folder;
        const std::string name = "\xCE\xB5\xCF\x81\xCE\xB3\xCE\xB1\xCF\x83\xCE\xAF\xCE\xB5\xCF\x82.csv";
        const std::string path = (folder.Path() / name).u8string();
        const std::string text("Summary\r\n\xCE\xB1\n\0end", 17);
        REQUIRE(smatchet::ui::WriteBulkFile(path, text));

        const ghc::filesystem::directory_iterator files(folder.Path());
        REQUIRE(files != ghc::filesystem::directory_iterator());
        CHECK(files->path().filename().u8string() == name);
        std::string read;
        REQUIRE(smatchet::ui::ReadBulkFile(path, read));
        CHECK(read == text);
    }

    TEST_CASE("an empty file reads as empty text") {
        const NonAsciiFolder folder;
        const std::string path = (folder.Path() / "empty.csv").u8string();
        REQUIRE(smatchet::ui::WriteBulkFile(path, ""));
        std::string read = "before";
        CHECK(smatchet::ui::ReadBulkFile(path, read));
        CHECK(read.empty());
    }

    TEST_CASE("a file that cannot be opened is reported") {
        const NonAsciiFolder folder;
        const std::string path = (folder.Path() / "no such folder" / "file.csv").u8string();
        std::string read = "before";
        CHECK_FALSE(smatchet::ui::ReadBulkFile(path, read));
        CHECK(read == "before");
        CHECK_FALSE(smatchet::ui::WriteBulkFile(path, "text"));
    }
}
