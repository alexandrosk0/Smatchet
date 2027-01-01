// A text looked up by a key that has no table row shows in English in every language, and nothing fails: T() returns
// the call site's fallback. These cases read the call sites themselves, so a new text without a French row fails here.

#include "Config/ConfigManager.h"
#include "Config/FixedShortcuts.h"
#include "SmatchetLocalization.h"
#include "Ui/PreferencesSchema.h"

#include "../_helpers/source_literal_scan.h"
#include "../support/ScopedTempDir.h"
#include "../support/TestEnvGuard.h"

#include <doctest/doctest.h>

#include <ghc/filesystem.hpp>

#include <cctype>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <set>
#include <string>

namespace fs = ghc::filesystem;

namespace {

struct LanguageResetGuard {
    ~LanguageResetGuard() { SmatchetLocalization::SetLanguageWithoutOverrides("en-US"); }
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

// A literal as the compiler reads it, without the "##id" part of a widget label.
std::string ShownText(const std::string& literal) {
    std::string out;
    for (std::size_t i = 0; i < literal.size(); ++i) {
        if (literal[i] == '\\' && i + 1 < literal.size()) {
            ++i;
            out += literal[i] == 'n' ? '\n' : literal[i];
        } else {
            out += literal[i];
        }
    }
    return out.substr(0, out.find("##"));
}

// Words a user reads: a space or a capital letter. Setting ids, save reasons and file names have neither; an
// include path or a dotted key that has one is told apart by its extension or its missing space.
bool LooksShown(const std::string& text) {
    const bool space = text.find(' ') != std::string::npos;
    const bool capital = !text.empty() && text[0] >= 'A' && text[0] <= 'Z';
    const bool include = text.size() > 2 && text.compare(text.size() - 2, 2, ".h") == 0;
    return (space || capital) && !include;
}

} // namespace

// A second row with a key the table already has compiles, and one of the two texts silently wins.
TEST_CASE("Localization: every key is in the built-in table once") {
    std::set<std::string> seen;
    for (const std::string key : SmatchetLocalization::BuiltInKeys()) {
        CAPTURE(key);
        CHECK(seen.insert(key).second);
    }
    CHECK(seen.count("common.save") == 1U);
}

TEST_CASE("Localization coverage: the scan sees each lookup function and a wrapped call") {
    std::set<std::string> keys;
    CollectKeys("T(\"a.one\", \"x\"); L::Label(\"a.two\", \"x\", \"id\"); WindowTitle(\"a.three\",\"x\");\n"
                "Format(\n    \"a.four_b\", \"%s\", v); T(key, \"x\"); Other(\"a.five\", \"x\"); T(\"nodot\", \"x\");",
                keys);
    CHECK(keys == std::set<std::string>{"a.four_b", "a.one", "a.three", "a.two"});
}

TEST_CASE("Localization coverage: every key looked up in Source/ has a French text") {
    LanguageResetGuard restore;
    SmatchetLocalization::SetLanguageWithoutOverrides("fr-FR");
    std::set<std::string> keys;
    source_literal_scan::ForEachSourceFile(
        fs::path(SMATCHET_TESTS_REPO_ROOT) / "Source",
        [&keys](const fs::path& file) { CollectKeys(source_literal_scan::ReadFile(file), keys); });
    CHECK(keys.size() > 600);
    keys.erase("keybindings.editor.colActions"); // a blank column heading, blank in every language
    for (const std::string& key : keys) {
        CAPTURE(key);
        CHECK(HasFrench(key));
    }
}

TEST_CASE("Localization coverage: every fixed key's action has a French text") {
    LanguageResetGuard restore;
    SmatchetLocalization::SetLanguageWithoutOverrides("fr-FR");
    const smatchet::ui::FixedShortcutList list = smatchet::ui::FixedShortcuts();
    for (std::size_t i = 0; i < list.Count; ++i) {
        const std::string key = std::string("keybindings.fixed.") + list.Items[i].Id;
        CAPTURE(key);
        CHECK(HasFrench(key));
    }
}

// The keys FixedShortcutScopeText (Ui/SmatchetHotkeyCapture.cpp) builds at run time, one per FixedScope.
TEST_CASE("Localization coverage: every fixed-key place has a French text") {
    LanguageResetGuard restore;
    SmatchetLocalization::SetLanguageWithoutOverrides("fr-FR");
    for (const char* place :
         {"anywhere", "text_field", "grid", "preferences", "views_dashboard", "scripts", "annotate", "new_issue_row",
          "assistant", "offline_queue", "command_palette", "lists", "date_picker", "dialog"}) {
        const std::string key = std::string("keybindings.scope.") + place;
        CAPTURE(key);
        CHECK(HasFrench(key));
    }
}

TEST_CASE("Localization coverage: every Preferences setting has a French label") {
    LanguageResetGuard restore;
    SmatchetLocalization::SetLanguageWithoutOverrides("fr-FR");
    // The same word in both languages, so an unchanged label is right.
    const std::set<std::string> same = {"Mode", "URL"};
    std::size_t count = 0;
    const SmatchetPrefsSchema::PrefsSettingDesc* settings = SmatchetPrefsSchema::Settings(count);
    REQUIRE(count > 50); // the table is not empty; a build without AI, MCP and Whisper has about 100 rows
    for (std::size_t i = 0; i < count; ++i) {
        const std::string label = settings[i].LabelEn;
        const std::string english = label.substr(0, label.find("##"));
        const std::string id = settings[i].Id;
        CAPTURE(id);
        CAPTURE(english);
        CHECK((same.count(english) == 1U || SmatchetLocalization::TranslateSource(english.c_str()) != english));
    }
}

// This page looks its texts up by their English words, so a word changed in the source alone would bring English back.
TEST_CASE("Localization coverage: every text of the Annotate settings page has a French one") {
    LanguageResetGuard restore;
    SmatchetLocalization::SetLanguageWithoutOverrides("fr-FR");
    const std::string source = source_literal_scan::ReadFile(fs::path(SMATCHET_TESTS_REPO_ROOT) /
                                                             "Source/Core/src/Ui/AnnotateAnalysisUi_Preferences.cpp");
    CHECK(source.find("\n#define ImGui SmatchetLocalizedImGui\n") != std::string::npos); // what does the lookup

    const std::set<std::string> notLookedUp = {
        "C",                                         // extern "C"
        " (",                                        // around a field id
        "-> ",                                       // before a remapped path
        "p4vc.exe timelapse \"{file}\"",             // example command
        "p4vc.exe change {cl}",                      // example command
        "D:/Work/Game",                              // example path
        "Could not check: ",                         // before an error's own text
        "Perforce executable check not started: %s", // log line
    };
    std::set<std::string> shown = {"from", "to"}; // the two one-word labels with no capital
    for (const auto& literal : source_literal_scan::ExtractLiterals(source)) {
        const std::string text = ShownText(literal.Text);
        if (LooksShown(text) && notLookedUp.count(text) == 0U) {
            shown.insert(text);
        }
    }
    CHECK(shown.size() > 30U);
    for (const std::string& text : shown) {
        CAPTURE(text);
        CHECK(SmatchetLocalization::TranslateSource(text.c_str()) != text);
    }
}

// Controls the French texts name: the control has to carry the same French name.
TEST_CASE("Localization coverage: a control named in a French text shows that name") {
    LanguageResetGuard restore;
    SmatchetLocalization::SetLanguageWithoutOverrides("fr-FR");
    const auto french = [](const char* english) { return std::string(SmatchetLocalization::TranslateSource(english)); };
    const auto keyed = [](const char* key) { return std::string(SmatchetLocalization::T(key, "")); };
    CHECK(keyed("annotate.remap.enter_adds_hint").find(french("to")) != std::string::npos);
    CHECK(keyed("annotate.prefs.before_cl_help").find(french("Before changelist")) != std::string::npos);
    CHECK(keyed("annotate.prefs.last_occ_help").find(french("or day")) != std::string::npos);
    CHECK(keyed("quickcreate.full_flow_hint").find(french("+ New Issue")) != std::string::npos);
    CHECK(french("Tools") == "Outils");
    CHECK(french("Use Mine") == "Utiliser le mien");
    CHECK(french("Use Theirs") == "Utiliser le leur");
    CHECK(french("+ New Issue") == "+ Nouveau ticket");
}

TEST_CASE("Localization coverage: the Annotate window looks its two changelist captions up") {
    std::set<std::string> keys;
    CollectKeys(source_literal_scan::ReadFile(fs::path(SMATCHET_TESTS_REPO_ROOT) /
                                              "Source/Core/src/Ui/AnnotateAnalysisUi_Window.cpp"),
                keys);
    CHECK(keys.count("annotate.before_changelist") == 1U);
    CHECK(keys.count("annotate.or_day") == 1U);
}

TEST_CASE("Localization coverage: the grid header measures the New Issue button in the shown language") {
    const std::string source = source_literal_scan::ReadFile(fs::path(SMATCHET_TESTS_REPO_ROOT) /
                                                             "Source/Core/src/Ui/SmatchetGridHeaderUi.cpp");
    const std::size_t start = source.find("const char* NewIssueButtonText()");
    REQUIRE(start != std::string::npos);
    const std::string statement = source.substr(start, source.find(';', start) - start);
    CHECK(statement.find("\"new_issue.add_button\"") != std::string::npos);
    CHECK(source.find("CalcTextSize(NewIssueButtonText()") != std::string::npos);
}

// A cell shows the tracker's own words. Looked up as a source text, a ticket titled "Owner" would read "Propriétaire".
TEST_CASE("Localization: a text cell's value is drawn as it is") {
    const std::string source =
        source_literal_scan::ReadFile(fs::path(SMATCHET_TESTS_REPO_ROOT) / "Source/Core/src/TicketFieldEditor.cpp");
    CHECK(source.find("ImGui::SelectableRaw(display.c_str()") != std::string::npos);
    CHECK(source.find("ImGui::Selectable(display.c_str()") == std::string::npos);
}

TEST_CASE("Localization: only SetLanguage reads the override file, and a switch drops what it loaded") {
    struct RuntimeAssetDirGuard {
        ~RuntimeAssetDirGuard() { ConfigManager::SetRuntimeAssetDirectory(""); }
    };
    smatchet_tests::TestEnvGuard env;
    smatchet_tests::ScopedTempDir assets{"smatchet_locale_"};
    RuntimeAssetDirGuard assetGuard;
    LanguageResetGuard restore;
    ConfigManager::SetRuntimeAssetDirectory(assets.Path());
    const fs::path locales = fs::path(assets.Path()) / "Locales";
    fs::create_directories(locales);
    {
        std::ofstream out((locales / "fr-FR.json").string(), std::ios::binary);
        REQUIRE(out.is_open());
        out << "{\"locale\": \"fr-FR\", \"strings\": {\"common.save\": \"Sauver\"}}";
    }

    SmatchetLocalization::SetLanguageWithoutOverrides("fr-FR");
    CHECK(std::string(SmatchetLocalization::T("common.save", "Save")) == "Enregistrer");
    const std::uint64_t before = SmatchetLocalization::LanguageGeneration();
    SmatchetLocalization::SetLanguage("fr-FR");
    CHECK(SmatchetLocalization::LanguageGeneration() == before + 1U);
    CHECK(std::string(SmatchetLocalization::T("common.save", "Save")) == "Sauver");
    SmatchetLocalization::SetLanguageWithoutOverrides("fr-FR");
    CHECK(std::string(SmatchetLocalization::T("common.save", "Save")) == "Enregistrer");
}

// A translation is used as a printf format only through Format, which checks its conversion specifiers first.
TEST_CASE("Localization: the text-limit message keeps its number whatever the override file says") {
    struct RuntimeAssetDirGuard {
        ~RuntimeAssetDirGuard() { ConfigManager::SetRuntimeAssetDirectory(""); }
    };
    const char* const kEnglish = "This field takes up to %d characters. The rest was left out.";
    const auto messageWithOverride = [&](const std::string& overrideText) {
        smatchet_tests::TestEnvGuard env;
        smatchet_tests::ScopedTempDir assets{"smatchet_locale_"};
        RuntimeAssetDirGuard assetGuard;
        LanguageResetGuard restore;
        ConfigManager::SetRuntimeAssetDirectory(assets.Path());
        const fs::path locales = fs::path(assets.Path()) / "Locales";
        fs::create_directories(locales);
        {
            std::ofstream out((locales / "fr-FR.json").string(), std::ios::binary);
            REQUIRE(out.is_open());
            out << "{\"locale\": \"fr-FR\", \"strings\": {\"input.text_limit_message\": \"" << overrideText << "\"}}";
        }
        SmatchetLocalization::SetLanguage("fr-FR");
        return std::string(SmatchetLocalization::Format("input.text_limit_message", kEnglish, 32767));
    };
    // Same specifiers: the override is the sentence.
    CHECK(messageWithOverride("Limite : %d.") == "Limite : 32767.");
    // Different specifiers: the English sentence, with the number in it.
    const std::string english = "This field takes up to 32767 characters. The rest was left out.";
    CHECK(messageWithOverride("%s %s %d") == english);
    CHECK(messageWithOverride("Limite atteinte.") == english);
    CHECK(messageWithOverride("%d %d") == english);

    // The shared text field builds the message that way, not by formatting a looked-up text itself.
    const std::string source =
        source_literal_scan::ReadFile(fs::path(SMATCHET_TESTS_REPO_ROOT) / "Source/Core/src/Ui/SmatchetInput.cpp");
    CHECK(source.find("\"input.text_limit_message\"") != std::string::npos);
    CHECK(source.find("T(\"input.text_limit_message\"") == std::string::npos);
    CHECK(source.find("printf(") == std::string::npos);
}
