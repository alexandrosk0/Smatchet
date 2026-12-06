// PreferencesPathHints tests (#2633, #2605) — every hint that spells out a path into the Preferences window
// ("Preferences > Tracker > Backend & credentials") must name a category, section and setting the window really
// draws, in the language of the hint. Hints had drifted to pages that no longer exist ("Integrations", "Jira",
// "Bug Report", "Local data") and to a "Settings" menu the app never had (Preferences opens from Tools).
//
// The guard scans every string literal under Source/ (adjacent literals joined, comments skipped) and checks each
// "Preferences|Préférences <sep> A [<sep> B [<sep> C]]" path against the descriptor tables in Ui/PreferencesSchema.cpp.
// The tables are read as text, so every row counts whatever the feature guards (MCP, AI & Voice, Unreal) of this rig.
// An English path must use English labels; a French path the window's French labels (TranslateSource under fr-FR,
// which is the English label where the table has no translation). Separators are "->", "→" and ">"; a path segment
// built at runtime ("%s", "{name}") is not checked.

#include "SmatchetLocalization.h"

#include <doctest/doctest.h>
#include <ghc/filesystem.hpp>

#include <cstddef>
#include <fstream>
#include <initializer_list>
#include <regex>
#include <sstream>
#include <string>
#include <vector>

namespace fs = ghc::filesystem;

namespace {

struct LanguageResetGuard {
    ~LanguageResetGuard() { SmatchetLocalization::SetLanguage("en-US"); }
};

enum class Lang { En, Fr };

struct Labelled {
    std::string Id;
    std::string Parent; // category id for a section, section id for a setting; empty for a category
    std::string En;
    std::string Fr; // the window's French rendering; equals En when the table has no translation

    const std::string& In(Lang lang) const { return lang == Lang::En ? En : Fr; }
};

struct PrefsTree {
    std::vector<Labelled> Categories;
    std::vector<Labelled> Sections;
    std::vector<Labelled> Settings;
};

const char* const kRootEn = "Preferences";
const char* const kRootFr = "Pr\xC3\xA9"
                            "f\xC3\xA9rences";
const char* const kArrow = "\xE2\x86\x92";

std::string ReadFile(const fs::path& path) {
    std::ifstream in(path.string(), std::ios::binary);
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

fs::path RepoRoot() { return fs::path(SMATCHET_TESTS_REPO_ROOT); }

PrefsTree LoadPrefsTree() {
    const std::string text = ReadFile(RepoRoot() / "Source/Core/src/Ui/PreferencesSchema.cpp");
    PrefsTree tree;

    const std::size_t catBegin = text.find("kCategories[] = {");
    const std::size_t catEnd = text.find("};", catBegin);
    if (catBegin != std::string::npos && catEnd != std::string::npos) {
        const std::string block = text.substr(catBegin, catEnd - catBegin);
        const std::regex cat(R"re(\{"([a-z_]+)",\s*"([^"]+)"\})re");
        for (std::sregex_iterator it(block.begin(), block.end(), cat), end; it != end; ++it) {
            tree.Categories.push_back(Labelled{(*it)[1].str(), std::string(), (*it)[2].str(), std::string()});
        }
    }
    const std::regex section(R"re(\{"([a-z_.]+)",\s*"([a-z_]+)",\s*"([^"]+)",\s*SaveSemantics::)re");
    for (std::sregex_iterator it(text.begin(), text.end(), section), end; it != end; ++it) {
        tree.Sections.push_back(Labelled{(*it)[1].str(), (*it)[2].str(), (*it)[3].str(), std::string()});
    }
    const std::regex setting(R"re(\{"([a-z_]+\.[a-z_]+\.[a-z_0-9]+)",\s*"([a-z_]+\.[a-z_]+)",\s*"([^"]+)")re");
    for (std::sregex_iterator it(text.begin(), text.end(), setting), end; it != end; ++it) {
        tree.Settings.push_back(Labelled{(*it)[1].str(), (*it)[2].str(), (*it)[3].str(), std::string()});
    }

    LanguageResetGuard reset;
    SmatchetLocalization::SetLanguage("fr-FR");
    for (std::vector<Labelled>* rows : {&tree.Categories, &tree.Sections, &tree.Settings}) {
        for (Labelled& row : *rows) {
            row.Fr = SmatchetLocalization::TranslateSource(row.En.c_str());
        }
    }
    return tree;
}

// Spaces, tabs and no-break spaces at `pos`; returns the index after them.
std::size_t SkipBlanks(const std::string& s, std::size_t pos) {
    while (pos < s.size()) {
        if (s[pos] == ' ' || s[pos] == '\t') {
            ++pos;
        } else if (s.compare(pos, 2, "\xC2\xA0") == 0) {
            pos += 2;
        } else {
            break;
        }
    }
    return pos;
}

// Length of the separator at `pos` ("->", "→" or ">", with the blanks around it), or 0 when there is none.
std::size_t SeparatorAt(const std::string& s, std::size_t pos) {
    const std::size_t i = SkipBlanks(s, pos);
    const char* const seps[] = {"->", kArrow, ">"};
    for (const char* sep : seps) {
        const std::size_t n = std::char_traits<char>::length(sep);
        if (s.compare(i, n, sep) == 0) {
            return SkipBlanks(s, i + n) - pos;
        }
    }
    return 0;
}

// A label ends a word: the text after it is the end, ASCII punctuation or space, or the arrow. A letter, a digit or
// another UTF-8 character means the text only starts with the label ("Generalities", "Généralement").
bool EndsWord(const std::string& s, std::size_t pos) {
    if (pos >= s.size() || s.compare(pos, 3, kArrow) == 0 || s.compare(pos, 2, "\xC2\xA0") == 0) {
        return true;
    }
    const unsigned char c = static_cast<unsigned char>(s[pos]);
    const bool alnum = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
    return !alnum && c < 0x80;
}

// The longest label in `lang` among `rows` (only children of `parent` when it is non-empty) that is a whole word at
// `pos`.
const Labelled* LongestLabelAt(const std::vector<Labelled>& rows, const std::string& parent, Lang lang,
                               const std::string& s, std::size_t pos, std::size_t& matchedLen) {
    const Labelled* best = nullptr;
    matchedLen = 0;
    for (const Labelled& row : rows) {
        if (!parent.empty() && row.Parent != parent) {
            continue;
        }
        const std::string& label = row.In(lang);
        if (label.size() > matchedLen && s.compare(pos, label.size(), label) == 0 && EndsWord(s, pos + label.size())) {
            best = &row;
            matchedLen = label.size();
        }
    }
    return best;
}

bool IsRuntimeSegment(const std::string& s, std::size_t pos) {
    return pos < s.size() && (s[pos] == '%' || s[pos] == '{');
}

std::string Snippet(const std::string& s, std::size_t pos) { return s.substr(pos, 32); }

// A menu the app does not have ("Settings", "Paramètres") followed by a separator and then Preferences, a
// Preferences category, or a page name that only ever existed as an old Preferences tab. Windows' own
// "Settings > Privacy" is a different shape and passes.
void CheckStaleMenus(const PrefsTree& tree, const std::string& s, std::vector<std::string>& problems) {
    struct Menu {
        const char* Name;
        Lang Language;
    };
    const Menu menus[] = {{"Settings", Lang::En}, {"Param\xC3\xA8tres", Lang::Fr}};
    const char* const oldTabs[] = {"Integrations", "Int\xC3\xA9grations", "Jira", "Bug Report", "Local data"};
    for (const Menu& menu : menus) {
        const std::string m(menu.Name);
        for (std::size_t at = s.find(m); at != std::string::npos; at = s.find(m, at + 1)) {
            const std::size_t sep = SeparatorAt(s, at + m.size());
            if (sep == 0) {
                continue;
            }
            const std::size_t after = at + m.size() + sep;
            std::size_t len = 0;
            bool stale = s.compare(after, std::char_traits<char>::length(kRootEn), kRootEn) == 0 ||
                         s.compare(after, std::char_traits<char>::length(kRootFr), kRootFr) == 0 ||
                         LongestLabelAt(tree.Categories, std::string(), menu.Language, s, after, len) != nullptr;
            for (const char* tab : oldTabs) {
                const std::size_t n = std::char_traits<char>::length(tab);
                stale = stale || (s.compare(after, n, tab) == 0 && EndsWord(s, after + n));
            }
            if (stale) {
                problems.push_back("names a \"" + m + "\" menu the app does not have (Preferences opens from Tools)");
            }
        }
    }
}

// Problems with the Preferences paths in one string; empty when every path is real. `checkedPaths` counts the paths
// whose category was found, so a test can tell a real scan from a vacuous one.
std::vector<std::string> CheckText(const PrefsTree& tree, const std::string& s, std::size_t& checkedPaths) {
    std::vector<std::string> problems;
    CheckStaleMenus(tree, s, problems);
    struct Root {
        const char* Text;
        Lang Language;
    };
    const Root roots[] = {{kRootEn, Lang::En}, {kRootFr, Lang::Fr}};
    for (const Root& root : roots) {
        const std::string r(root.Text);
        for (std::size_t at = s.find(r); at != std::string::npos; at = s.find(r, at + 1)) {
            std::size_t pos = at + r.size();
            std::size_t sep = SeparatorAt(s, pos);
            if (sep == 0 || IsRuntimeSegment(s, pos + sep)) {
                continue;
            }
            pos += sep;
            std::size_t len = 0;
            const Labelled* category = LongestLabelAt(tree.Categories, std::string(), root.Language, s, pos, len);
            if (category == nullptr) {
                problems.push_back("no Preferences category at \"" + Snippet(s, pos) + "\"");
                continue;
            }
            ++checkedPaths;
            pos += len;
            sep = SeparatorAt(s, pos);
            if (sep == 0 || IsRuntimeSegment(s, pos + sep)) {
                continue;
            }
            pos += sep;
            const Labelled* section = LongestLabelAt(tree.Sections, category->Id, root.Language, s, pos, len);
            if (section == nullptr) {
                problems.push_back("no section of " + category->En + " at \"" + Snippet(s, pos) + "\"");
                continue;
            }
            pos += len;
            sep = SeparatorAt(s, pos);
            if (sep == 0 || IsRuntimeSegment(s, pos + sep)) {
                continue;
            }
            pos += sep;
            if (LongestLabelAt(tree.Settings, section->Id, root.Language, s, pos, len) == nullptr) {
                problems.push_back("no setting of " + category->En + " > " + section->En + " at \"" + Snippet(s, pos) +
                                   "\"");
            }
        }
    }
    return problems;
}

std::vector<std::string> CheckText(const PrefsTree& tree, const std::string& s) {
    std::size_t unused = 0;
    return CheckText(tree, s, unused);
}

struct Literal {
    std::string Text;
    int Line = 0;
};

bool IsHexDigit(char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); }

bool IsIdentChar(char c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}

// The string literals of a C++ source, adjacent literals joined, comments and char literals skipped. Raw strings are
// read to their closing delimiter. A digit separator (1'000) is not a char literal, and a char literal never spans a
// line. Escapes stay as written, which is enough for the paths checked here.
std::vector<Literal> ExtractLiterals(const std::string& src) {
    std::vector<Literal> out;
    int line = 1;
    bool joinable = false; // only whitespace since the last literal closed
    std::size_t i = 0;
    const std::size_t n = src.size();
    const auto append = [&out, &joinable](const std::string& body, int startLine) {
        if (joinable && !out.empty()) {
            out.back().Text += body;
        } else {
            out.push_back(Literal{body, startLine});
        }
        joinable = true;
    };
    while (i < n) {
        const char c = src[i];
        if (c == '\n') {
            ++line;
            ++i;
            continue;
        }
        if (c == ' ' || c == '\t' || c == '\r') {
            ++i;
            continue;
        }
        if (c == '/' && i + 1 < n && src[i + 1] == '/') {
            while (i < n && src[i] != '\n') {
                ++i;
            }
            continue;
        }
        if (c == '/' && i + 1 < n && src[i + 1] == '*') {
            i += 2;
            while (i + 1 < n && !(src[i] == '*' && src[i + 1] == '/')) {
                line += src[i] == '\n' ? 1 : 0;
                ++i;
            }
            i += 2;
            continue;
        }
        if (c == '\'') {
            if (i > 0 && IsHexDigit(src[i - 1]) && i + 1 < n && IsHexDigit(src[i + 1])) {
                ++i; // digit separator
                continue;
            }
            ++i;
            while (i < n && src[i] != '\'' && src[i] != '\n') {
                i += src[i] == '\\' ? 2 : 1;
            }
            if (i < n && src[i] == '\'') {
                ++i;
            }
            joinable = false;
            continue;
        }
        if (c == 'R' && i + 1 < n && src[i + 1] == '"' &&
            (i == 0 || !IsIdentChar(src[i - 1]) || src[i - 1] == '8' || src[i - 1] == 'u' || src[i - 1] == 'U' ||
             src[i - 1] == 'L')) {
            const std::size_t open = src.find('(', i + 2);
            if (open == std::string::npos) {
                break;
            }
            const std::string close = ")" + src.substr(i + 2, open - i - 2) + "\"";
            const std::size_t end = src.find(close, open + 1);
            if (end == std::string::npos) {
                break;
            }
            const std::string body = src.substr(open + 1, end - open - 1);
            const int startLine = line;
            for (char ch : body) {
                line += ch == '\n' ? 1 : 0;
            }
            append(body, startLine);
            i = end + close.size();
            continue;
        }
        if (c == '"') {
            std::string body;
            const int startLine = line;
            ++i;
            while (i < n && src[i] != '"' && src[i] != '\n') {
                if (src[i] == '\\' && i + 1 < n) {
                    if (src[i + 1] == '\n') {
                        ++line; // line continuation: neither character is part of the text
                    } else {
                        body += src[i];
                        body += src[i + 1];
                    }
                    i += 2;
                    continue;
                }
                body += src[i];
                ++i;
            }
            if (i < n && src[i] == '"') {
                ++i;
            }
            append(body, startLine);
            continue;
        }
        // A u8 / L / u / U prefix directly before a quote keeps the join open.
        if ((c == 'u' || c == 'U' || c == 'L' || c == '8') && i + 1 < n &&
            (src[i + 1] == '"' || src[i + 1] == '8' || src[i + 1] == 'R')) {
            ++i;
            continue;
        }
        joinable = false;
        ++i;
    }
    return out;
}

} // namespace

TEST_CASE("Preferences path hints: the checker accepts real paths and rejects stale ones") {
    const PrefsTree tree = LoadPrefsTree();
    REQUIRE(tree.Categories.size() >= 6);
    REQUIRE(tree.Sections.size() >= 20);
    REQUIRE(tree.Settings.size() >= 50);

    CHECK(CheckText(tree, "Open Preferences > General and choose Repair.").empty());
    CHECK(CheckText(tree, "check Preferences -> General -> Local database.").empty());
    CHECK(CheckText(tree, "under Preferences \xE2\x86\x92 Tracker \xE2\x86\x92 Backend & credentials.").empty());
    CHECK(CheckText(tree, "Set the p4vc executable under Preferences > Connections > Perforce > p4vc executable.")
              .empty());
    CHECK(CheckText(tree, "Open Preferences, under Shortcuts.").empty());
    CHECK(CheckText(tree, "Open Preferences > %s to fix it.").empty());
    CHECK(CheckText(tree, "Open Windows Settings > Privacy > Microphone.").empty());
    CHECK(CheckText(tree, u8"v\xC3\xA9rifiez Pr\xC3\xA9"
                          "f\xC3\xA9rences -> G\xC3\xA9n\xC3\xA9ral -> Base locale.")
              .empty());
    CHECK(CheckText(tree, u8"dans Pr\xC3\xA9"
                          "f\xC3\xA9rences > Connexions > Perforce.")
              .empty());

    CHECK(CheckText(tree, "Edit MCP fields in Preferences \xE2\x86\x92 Integrations.").size() == 1);
    CHECK(CheckText(tree, "Re-open Settings \xE2\x86\x92 Preferences \xE2\x86\x92 Jira.").size() == 2);
    CHECK(CheckText(tree, "Enable it under Settings > Integrations.").size() == 1);
    CHECK(CheckText(tree, "set Preferences > Bug Report > owner/repo").size() == 1);
    CHECK(CheckText(tree, "set Preferences > Tracker > Linear team").size() == 1);
    CHECK(CheckText(tree, "Preferences > Tracker > Backend & credentials > Colors").size() == 1);
    CHECK(CheckText(tree, "check Preferences -> Local data.").size() == 1);
    CHECK(CheckText(tree, "check Preferences > Generalities.").size() == 1);
    CHECK(CheckText(tree, "check Preferences\xC2\xA0> Integrations.").size() == 1);
    // A French path that keeps an English page name is the drift an untranslated hint shows.
    CHECK(CheckText(tree, u8"dans Pr\xC3\xA9"
                          "f\xC3\xA9rences > Connections > Perforce.")
              .size() == 1);
    CHECK(CheckText(tree, u8"Modifiez-les dans Pr\xC3\xA9"
                          "f\xC3\xA9rences \xE2\x86\x92 Int\xC3\xA9grations.")
              .size() == 1);
}

TEST_CASE("Preferences path hints: the literal scanner joins adjacent literals and skips comments") {
    const std::vector<Literal> lits = ExtractLiterals("// \"Settings -> Preferences\"\n"
                                                      "/* \"Preferences > Nowhere\" */\n"
                                                      "auto s = \"check Preferences -> \"\n"
                                                      "         u8\"General -> Local database.\";\n"
                                                      "char q = '\"';\n"
                                                      "auto r = R\"x(raw \"text\")x\";\n"
                                                      "int big = 1'000'000;\n"
                                                      "auto t = \"split \\\n"
                                                      "line\";\n"
                                                      "auto u = \"after\";\n");
    REQUIRE(lits.size() == 4);
    CHECK(lits[0].Text == "check Preferences -> General -> Local database.");
    CHECK(lits[0].Line == 3);
    CHECK(lits[1].Text == "raw \"text\"");
    CHECK(lits[1].Line == 6);
    CHECK(lits[2].Text == "split line");
    CHECK(lits[2].Line == 8);
    CHECK(lits[3].Text == "after");
    CHECK(lits[3].Line == 10);
}

TEST_CASE("Preferences path hints: every path in Source/ names a real Preferences page (#2633)") {
    const PrefsTree tree = LoadPrefsTree();
    REQUIRE(tree.Categories.size() >= 6);

    const fs::path source = RepoRoot() / "Source";
    REQUIRE(fs::is_directory(source));

    std::size_t checkedPaths = 0;
    std::vector<std::string> failures;
    for (fs::recursive_directory_iterator it(source), end; it != end; ++it) {
        const fs::path& p = it->path();
        if (it->is_directory()) {
            if (p.filename() == "ThirdParty") {
                it.disable_recursion_pending();
            }
            continue;
        }
        const std::string ext = p.extension().string();
        if (ext != ".cpp" && ext != ".h" && ext != ".hpp" && ext != ".inl") {
            continue;
        }
        for (const Literal& lit : ExtractLiterals(ReadFile(p))) {
            for (const std::string& problem : CheckText(tree, lit.Text, checkedPaths)) {
                failures.push_back(fs::relative(p, RepoRoot()).generic_string() + ":" + std::to_string(lit.Line) +
                                   ": " + problem);
            }
        }
    }

    // The scan must actually reach the tree: dozens of hints spell out a Preferences path.
    MESSAGE("Preferences paths checked: " << checkedPaths);
    CHECK(checkedPaths >= 60);
    for (const std::string& failure : failures) {
        MESSAGE(failure);
    }
    CHECK(failures.empty());
}
