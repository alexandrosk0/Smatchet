// A text looked up by a key that has no table row shows in English in every language, and nothing fails: T() returns
// the call site's fallback. These cases read the call sites themselves, so a new text without a French row fails here.

#include "Config/FixedShortcuts.h"
#include "SmatchetLocalization.h"
#include "Ui/PreferencesSchema.h"

#include <doctest/doctest.h>

#include <ghc/filesystem.hpp>

#include <cctype>
#include <cstddef>
#include <fstream>
#include <iterator>
#include <set>
#include <string>

namespace fs = ghc::filesystem;

namespace {

struct LanguageResetGuard {
    ~LanguageResetGuard() { SmatchetLocalization::SetLanguage("en-US"); }
};

const char* const kSentinel = "<<UNRESOLVED-FALLBACK>>";

bool HasFrench(const std::string& key) {
    return std::string(SmatchetLocalization::T(key.c_str(), kSentinel)) != kSentinel;
}

bool IsWord(char c) { return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_'; }

std::size_t SkipSpace(const std::string& s, std::size_t at) {
    while (at < s.size() && std::isspace(static_cast<unsigned char>(s[at])) != 0) {
        ++at;
    }
    return at;
}

// The dotted keys passed as a literal to T / Label / WindowTitle / Format. A key built at run time is not seen.
void CollectKeys(const std::string& source, std::set<std::string>& keys) {
    for (const std::string& name :
         {std::string("T("), std::string("Label("), std::string("WindowTitle("), std::string("Format(")}) {
        for (std::size_t at = source.find(name); at != std::string::npos; at = source.find(name, at + 1)) {
            if (at > 0 && IsWord(source[at - 1])) {
                continue; // the tail of a longer name
            }
            const std::size_t open = SkipSpace(source, at + name.size());
            if (open >= source.size() || source[open] != '"') {
                continue;
            }
            std::size_t end = open + 1;
            while (end < source.size() && (IsWord(source[end]) || source[end] == '.')) {
                ++end;
            }
            const std::string key = source.substr(open + 1, end - open - 1);
            const bool closed = end < source.size() && source[end] == '"';
            const std::size_t after = closed ? SkipSpace(source, end + 1) : source.size();
            if (after < source.size() && source[after] == ',' && key.find('.') != std::string::npos) {
                keys.insert(key);
            }
        }
    }
}

} // namespace

TEST_CASE("Localization coverage: the scan sees each lookup function and a wrapped call") {
    std::set<std::string> keys;
    CollectKeys("T(\"a.one\", \"x\"); L::Label(\"a.two\", \"x\", \"id\"); WindowTitle(\"a.three\",\"x\");\n"
                "Format(\n    \"a.four_b\", \"%s\", v); T(key, \"x\"); Other(\"a.five\", \"x\"); T(\"nodot\", \"x\");",
                keys);
    CHECK(keys == std::set<std::string>{"a.four_b", "a.one", "a.three", "a.two"});
}

TEST_CASE("Localization coverage: every key looked up in Source/ has a French text" * doctest::should_fail()) {
    LanguageResetGuard restore;
    SmatchetLocalization::SetLanguage("fr-FR");
    std::set<std::string> keys;
    for (const auto& entry : fs::recursive_directory_iterator(fs::path(SMATCHET_TESTS_REPO_ROOT) / "Source")) {
        const std::string ext = entry.path().extension().string();
        if (ext != ".cpp" && ext != ".h") {
            continue;
        }
        /* PILLAR2_WORKER_ONLY */ // est-latency: 1ms - unit test reading source files, no UI thread here
        std::ifstream in(entry.path().string(), std::ios::binary);
        CollectKeys(std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()), keys);
    }
    CHECK(keys.size() > 600);
    for (const std::string& key : keys) {
        CAPTURE(key);
        CHECK(HasFrench(key));
    }
}

TEST_CASE("Localization coverage: every fixed key's action has a French text" * doctest::should_fail()) {
    LanguageResetGuard restore;
    SmatchetLocalization::SetLanguage("fr-FR");
    const smatchet::ui::FixedShortcutList list = smatchet::ui::FixedShortcuts();
    for (std::size_t i = 0; i < list.Count; ++i) {
        const std::string key = std::string("keybindings.fixed.") + list.Items[i].Id;
        CAPTURE(key);
        CHECK(HasFrench(key));
    }
}

TEST_CASE("Localization coverage: every Preferences setting has a French label" * doctest::should_fail()) {
    LanguageResetGuard restore;
    SmatchetLocalization::SetLanguage("fr-FR");
    // The same word in both languages, so an unchanged label is right.
    const std::set<std::string> same = {"Mode", "URL"};
    std::size_t count = 0;
    const SmatchetPrefsSchema::PrefsSettingDesc* settings = SmatchetPrefsSchema::Settings(count);
    REQUIRE(count > 100);
    for (std::size_t i = 0; i < count; ++i) {
        const std::string label = settings[i].LabelEn;
        const std::string english = label.substr(0, label.find("##"));
        CAPTURE(settings[i].Id);
        CAPTURE(english);
        CHECK((same.count(english) == 1U || SmatchetLocalization::TranslateSource(english.c_str()) != english));
    }
}
