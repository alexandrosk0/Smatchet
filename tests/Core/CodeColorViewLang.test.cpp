// CodeColorView slice-1 doctest — pins the public surface that subsequent
// slices depend on:
//   - FromTag alias coverage (case-insensitive, alias-rich)
//   - CanonicalName per enum value
//   - Tokenize palette-histogram round-trip for each hand-rolled LD
//   - Cache hit/miss accounting via the SMATCHET_BUILD_TESTS-only accessors
//
// Pure-logic — pulls TextEditor.h transitively via CodeColorView.cpp but no
// ImGui context is needed (rendering is in DrawColoredCode, not covered here).

#include "CodeColorView.h"
#include "RegexFirstBytesPure.h"
#include "TextEditor.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <regex>
#include <string>
#include <unordered_map>
#include <vector>

using namespace smatchet::code_color;

namespace {

std::unordered_map<TokenPalette, int> Histogram(const std::vector<Token>& tokens) {
    std::unordered_map<TokenPalette, int> h;
    for (const Token& t : tokens) {
        ++h[t.palette];
    }
    return h;
}

} // namespace

TEST_CASE("CodeColorView::FromTag — cpp / c++ family routes to CPlusPlus") {
    CHECK(FromTag("cpp") == CodeLang::CPlusPlus);
    CHECK(FromTag("c++") == CodeLang::CPlusPlus);
    CHECK(FromTag("cxx") == CodeLang::CPlusPlus);
    CHECK(FromTag("cc") == CodeLang::CPlusPlus);
    CHECK(FromTag("hpp") == CodeLang::CPlusPlus);
    CHECK(FromTag("h") == CodeLang::CPlusPlus);
    CHECK(FromTag("hh") == CodeLang::CPlusPlus);
    CHECK(FromTag("hxx") == CodeLang::CPlusPlus);
}

TEST_CASE("CodeColorView::FromTag — bare 'c' routes to C, not CPlusPlus") { CHECK(FromTag("c") == CodeLang::C); }

TEST_CASE("CodeColorView::FromTag — case-insensitive") {
    CHECK(FromTag("CPP") == CodeLang::CPlusPlus);
    CHECK(FromTag("Cpp") == CodeLang::CPlusPlus);
    CHECK(FromTag("PYTHON") == CodeLang::Python);
    CHECK(FromTag("JSON") == CodeLang::Json);
}

TEST_CASE("CodeColorView::FromTag — scripting / shading / data aliases") {
    CHECK(FromTag("py") == CodeLang::Python);
    CHECK(FromTag("python") == CodeLang::Python);
    CHECK(FromTag("python3") == CodeLang::Python);
    CHECK(FromTag("lua") == CodeLang::Lua);
    CHECK(FromTag("glsl") == CodeLang::Glsl);
    CHECK(FromTag("vert") == CodeLang::Glsl);
    CHECK(FromTag("frag") == CodeLang::Glsl);
    CHECK(FromTag("hlsl") == CodeLang::Hlsl);
    CHECK(FromTag("sql") == CodeLang::Sql);
    CHECK(FromTag("as") == CodeLang::AngelScript);
    CHECK(FromTag("angelscript") == CodeLang::AngelScript);
    CHECK(FromTag("md") == CodeLang::Markdown);
    CHECK(FromTag("markdown") == CodeLang::Markdown);
    CHECK(FromTag("json") == CodeLang::Json);
    CHECK(FromTag("jsonc") == CodeLang::Json);
    CHECK(FromTag("bash") == CodeLang::Bash);
    CHECK(FromTag("sh") == CodeLang::Bash);
    CHECK(FromTag("zsh") == CodeLang::Bash);
    CHECK(FromTag("shell") == CodeLang::Bash);
}

TEST_CASE("CodeColorView::FromTag — empty / txt / unknown → Plain") {
    CHECK(FromTag("") == CodeLang::Plain);
    CHECK(FromTag("txt") == CodeLang::Plain);
    CHECK(FromTag("text") == CodeLang::Plain);
    CHECK(FromTag("plaintext") == CodeLang::Plain);
    CHECK(FromTag("bogus-language-name") == CodeLang::Plain);
    CHECK(FromTag("a-tag-that-doesnt-exist") == CodeLang::Plain);
}

TEST_CASE("CodeColorView::CanonicalName — every enum value resolves") {
    CHECK(std::string(CanonicalName(CodeLang::Plain)) == "Plain text");
    CHECK(std::string(CanonicalName(CodeLang::CPlusPlus)) == "C++");
    CHECK(std::string(CanonicalName(CodeLang::C)) == "C");
    CHECK(std::string(CanonicalName(CodeLang::Lua)) == "Lua");
    CHECK(std::string(CanonicalName(CodeLang::Glsl)) == "GLSL");
    CHECK(std::string(CanonicalName(CodeLang::Hlsl)) == "HLSL");
    CHECK(std::string(CanonicalName(CodeLang::Sql)) == "SQL");
    CHECK(std::string(CanonicalName(CodeLang::AngelScript)) == "AngelScript");
    CHECK(std::string(CanonicalName(CodeLang::Markdown)) == "Markdown");
    CHECK(std::string(CanonicalName(CodeLang::Json)) == "JSON");
    CHECK(std::string(CanonicalName(CodeLang::Bash)) == "Bash");
    CHECK(std::string(CanonicalName(CodeLang::Python)) == "Python");
}

TEST_CASE("CodeColorView::Tokenize — Plain emits a single Default token") {
    ResetCacheForTest();
    const char src[] = "anything at all here";
    std::vector<Token> toks;
    Tokenize(src, std::strlen(src), CodeLang::Plain, toks);
    REQUIRE(toks.size() == 1u);
    CHECK(toks[0].start == 0);
    CHECK(toks[0].length == static_cast<int>(std::strlen(src)));
    CHECK(toks[0].palette == TokenPalette::Default);
}

TEST_CASE("CodeColorView::Tokenize — Python emits Keyword + Identifier per `def foo():`") {
    ResetCacheForTest();
    const char src[] = "def foo(): pass";
    std::vector<Token> toks;
    Tokenize(src, std::strlen(src), CodeLang::Python, toks);
    REQUIRE(!toks.empty());
    const auto h = Histogram(toks);
    // `def` + `pass` → 2 keyword tokens (Python LD lookup re-tags Identifier).
    CHECK(h.count(TokenPalette::Keyword) >= 1);
    // `foo` → 1 Identifier.
    CHECK(h.count(TokenPalette::Identifier) >= 1);
    // `(`, `)`, `:` → ≥ 1 Punctuation token.
    CHECK(h.count(TokenPalette::Punctuation) >= 1);
}

TEST_CASE("CodeColorView::Tokenize — Python `#` line-comment routes to Comment") {
    ResetCacheForTest();
    const char src[] = "# this is a comment\nx = 1";
    std::vector<Token> toks;
    Tokenize(src, std::strlen(src), CodeLang::Python, toks);
    const auto h = Histogram(toks);
    CHECK(h.count(TokenPalette::Comment) >= 1);
    CHECK(h.count(TokenPalette::Number) >= 1); // `1`
}

TEST_CASE("CodeColorView::Tokenize — Bash recognises `if`/`then`/`fi` + `$VAR`") {
    ResetCacheForTest();
    const char src[] = "if [ -z \"$NAME\" ]; then echo $NAME; fi";
    std::vector<Token> toks;
    Tokenize(src, std::strlen(src), CodeLang::Bash, toks);
    const auto h = Histogram(toks);
    // `if`, `then`, `fi` → 3 Keyword.
    CHECK(h.count(TokenPalette::Keyword) >= 1);
    // `$NAME` ×2 → Preprocessor palette per the Bash LD.
    CHECK(h.count(TokenPalette::Preprocessor) >= 1);
    // The string literal "$NAME" content.
    CHECK(h.count(TokenPalette::String) >= 1);
}

TEST_CASE("CodeColorView::Tokenize — JSON recognises true / false / null + numbers + strings") {
    ResetCacheForTest();
    const char src[] = "{\"a\": 1, \"b\": true, \"c\": null}";
    std::vector<Token> toks;
    Tokenize(src, std::strlen(src), CodeLang::Json, toks);
    const auto h = Histogram(toks);
    // `true` and `null` are keywords.
    CHECK(h.count(TokenPalette::Keyword) >= 1);
    // Strings "a", "b", "c".
    CHECK(h.count(TokenPalette::String) >= 1);
    // Number 1.
    CHECK(h.count(TokenPalette::Number) >= 1);
    // Punctuation {} : , .
    CHECK(h.count(TokenPalette::Punctuation) >= 1);
}

TEST_CASE("CodeColorView::Tokenize — C++ block comment spans to its terminator (ScanBlockComment seam)") {
    ResetCacheForTest();
    const char src[] = "int x; /* multi\nline comment */ int y;";
    std::vector<Token> toks;
    Tokenize(src, std::strlen(src), CodeLang::CPlusPlus, toks);
    const auto h = Histogram(toks);
    // The /* ... */ run collapses into a single MultiLineComment token.
    CHECK(h.count(TokenPalette::MultiLineComment) >= 1);
    // Keywords `int` survive on both sides of the comment.
    CHECK(h.count(TokenPalette::Keyword) >= 1);
}

TEST_CASE("CodeColorView::Tokenize — keyword reclassification re-tags Identifier (ReclassifyIdentifier seam)") {
    ResetCacheForTest();
    // `return` is a C++ keyword; `myVar` is a bare identifier. The shared
    // ReclassifyIdentifier helper must re-tag the former and leave the latter.
    const char src[] = "return myVar;";
    std::vector<Token> toks;
    Tokenize(src, std::strlen(src), CodeLang::CPlusPlus, toks);
    const auto h = Histogram(toks);
    CHECK(h.count(TokenPalette::Keyword) >= 1);    // `return`
    CHECK(h.count(TokenPalette::Identifier) >= 1); // `myVar`
}

TEST_CASE("CodeColorView::Tokenize — input cap silently truncates at 256 KiB") {
    ResetCacheForTest();
    // 300 KiB of `x`-padding — more than the cap.
    std::string huge(300 * 1024, 'x');
    std::vector<Token> toks;
    Tokenize(huge.data(), huge.size(), CodeLang::Plain, toks);
    REQUIRE(!toks.empty());
    // Plain emits a single Default token covering only the capped portion.
    CHECK(toks[0].length == 256 * 1024);
}

TEST_CASE("CodeColorView cache — repeated Tokenize on same (hash, lang) does NOT bump rebuild count") {
    ResetCacheForTest();
    const char src[] = "def foo(): pass";
    std::vector<Token> first;
    Tokenize(src, std::strlen(src), CodeLang::Python, first);
    // Direct Tokenize() doesn't touch the cache (cache lives behind
    // TokenizeCached which DrawColoredCode uses). Cache invariants tested
    // via TokenizeCachedForTest in the slice-3 cases below.
    CHECK(GetCacheRebuildCountForTest() == 0u);
}

// =============================================================================
// Slice 3 — theme-revision cache invalidation
// =============================================================================

#include "SmatchetTheme.h"
#include "SmatchetThemeIds.h"

namespace {

// Slice-3 cases need an ImGui context because SmatchetTheme::ApplyStyle
// touches ImGui::GetStyle(). Same shape as SmatchetThemeAiColors.test.cpp's
// ImGuiCtxFixture; local clone so this test TU stays self-contained.
struct ImGuiCtxFixture {
    ImGuiCtxFixture() : ctx_(ImGui::CreateContext()) {}
    ~ImGuiCtxFixture() {
        if (ctx_ != nullptr) {
            ImGui::DestroyContext(ctx_);
        }
    }
    ImGuiContext* ctx_;
};

} // namespace

TEST_CASE_FIXTURE(ImGuiCtxFixture,
                  "CodeColorView cache — TokenizeCachedForTest on same input bumps rebuild count exactly once") {
    ResetCacheForTest();
    const char src[] = "def foo(): pass";
    // Pin theme so subsequent Apply doesn't perturb the rev unexpectedly.
    SmatchetTheme::ApplyStyle(ThemeId::SmatchetDark);
    const std::size_t before = GetCacheRebuildCountForTest();
    TokenizeCachedForTest(src, std::strlen(src), CodeLang::Python);
    CHECK(GetCacheRebuildCountForTest() == before + 1u);
    // Second call against same key — cache hit, no rebuild.
    TokenizeCachedForTest(src, std::strlen(src), CodeLang::Python);
    CHECK(GetCacheRebuildCountForTest() == before + 1u);
    // Third call — same input, different lang → different cache key, rebuild.
    TokenizeCachedForTest(src, std::strlen(src), CodeLang::Bash);
    CHECK(GetCacheRebuildCountForTest() == before + 2u);
}

TEST_CASE_FIXTURE(ImGuiCtxFixture, "CodeColorView cache — theme switch invalidates the per-key entry") {
    ResetCacheForTest();
    const char src[] = "x = 1";
    SmatchetTheme::ApplyStyle(ThemeId::SmatchetDark);
    const std::uint64_t rev0 = SmatchetTheme::GetThemeRevision();
    const std::size_t before = GetCacheRebuildCountForTest();
    TokenizeCachedForTest(src, std::strlen(src), CodeLang::Python);
    CHECK(GetCacheRebuildCountForTest() == before + 1u);
    // Same input + lang against same theme — cache hit.
    TokenizeCachedForTest(src, std::strlen(src), CodeLang::Python);
    CHECK(GetCacheRebuildCountForTest() == before + 1u);
    // Theme switch bumps GetThemeRevision; subsequent lookup misses the
    // stale-rev entry + rebuilds.
    SmatchetTheme::ApplyStyle(ThemeId::Vs2022Light);
    CHECK(SmatchetTheme::GetThemeRevision() > rev0);
    TokenizeCachedForTest(src, std::strlen(src), CodeLang::Python);
    CHECK(GetCacheRebuildCountForTest() == before + 2u);
}

TEST_CASE_FIXTURE(ImGuiCtxFixture, "CodeColorView cache — theme bounce returns to a fresh key (no carry-over hit)") {
    ResetCacheForTest();
    const char src[] = "y = 2";
    SmatchetTheme::ApplyStyle(ThemeId::SmatchetDark);
    TokenizeCachedForTest(src, std::strlen(src), CodeLang::Python);
    const std::size_t afterDark1 = GetCacheRebuildCountForTest();
    SmatchetTheme::ApplyStyle(ThemeId::Vs2022Light);
    TokenizeCachedForTest(src, std::strlen(src), CodeLang::Python);
    const std::size_t afterLight = GetCacheRebuildCountForTest();
    CHECK(afterLight == afterDark1 + 1u);
    // Bouncing back to SmatchetDark — theme revision is now further-ahead
    // monotonically, so the original SmatchetDark@rev0 entry is unreachable.
    // Cache miss → rebuild (the SmatchetDark@rev2 key is new).
    SmatchetTheme::ApplyStyle(ThemeId::SmatchetDark);
    TokenizeCachedForTest(src, std::strlen(src), CodeLang::Python);
    CHECK(GetCacheRebuildCountForTest() == afterLight + 1u);
}

TEST_CASE_FIXTURE(ImGuiCtxFixture, "SmatchetTheme::GetThemeRevision — monotonic per ApplyStyle call") {
    const std::uint64_t r0 = SmatchetTheme::GetThemeRevision();
    SmatchetTheme::ApplyStyle(ThemeId::SmatchetDark);
    const std::uint64_t r1 = SmatchetTheme::GetThemeRevision();
    CHECK(r1 > r0);
    SmatchetTheme::ApplyStyle(ThemeId::Vs2022Light);
    const std::uint64_t r2 = SmatchetTheme::GetThemeRevision();
    CHECK(r2 > r1);
    // Re-apply same theme — still bumps (every ApplyStyle is a write).
    SmatchetTheme::ApplyStyle(ThemeId::Vs2022Light);
    const std::uint64_t r3 = SmatchetTheme::GetThemeRevision();
    CHECK(r3 > r2);
}

TEST_CASE("CodeColorView::Tokenize — one very long token neither overflows the stack nor stalls" *
          doctest::test_suite("[high-risk]")) {
    // A fenced code block is written by whoever filed the ticket. std::regex matches by recursion, so
    // one 200,000-character "word" or string used to exhaust the stack on the draw path.
    ResetCacheForTest();
    for (const CodeLang lang : {CodeLang::Python, CodeLang::Bash, CodeLang::Json, CodeLang::Markdown, CodeLang::Lua,
                                CodeLang::Sql, CodeLang::CPlusPlus}) {
        CAPTURE(static_cast<int>(lang));
        for (const std::string& src :
             {std::string(200000, 'a'), "\"" + std::string(200000, 'x'), std::string(200000, '9'),
              "$" + std::string(200000, 'V'), std::string(200000, '\\')}) {
            std::vector<Token> toks;
            Tokenize(src.data(), src.size(), lang, toks);
            REQUIRE(!toks.empty());
            // The tokens tile the input: no gap, no overlap, nothing past the end.
            int expectedStart = 0;
            for (const Token& t : toks) {
                REQUIRE(t.start == expectedStart);
                REQUIRE(t.length > 0);
                expectedStart += t.length;
            }
            CHECK(expectedStart == static_cast<int>(src.size()));
        }
    }
}

TEST_CASE("CodeColorView::Tokenize — a pattern that keeps failing is dropped, the others go on" *
          doctest::test_suite("[high-risk]")) {
    // "99999..." is a numbered-list marker up to the missing dot: Markdown scans ahead at every digit.
    ResetCacheForTest();
    const std::string digits = std::string(200000, '9') + " `code`";
    std::vector<Token> toks;
    Tokenize(digits.data(), digits.size(), CodeLang::Markdown, toks);
    REQUIRE(!toks.empty());
    CHECK(toks.back().palette == TokenPalette::Number); // inline code
    CHECK(toks.back().length == 6);

    // Text that no pattern can start with costs no attempt, so what follows it is still coloured.
    const std::string src = std::string(100000, '\\') + "\"key\"";
    toks.clear();
    Tokenize(src.data(), src.size(), CodeLang::Json, toks);
    REQUIRE(!toks.empty());
    CHECK(toks.back().palette == TokenPalette::String);
    CHECK(toks.back().length == 5);
}

TEST_CASE("CodeColorView::Tokenize — a long block of ordinary code is coloured to its end") {
    // Every operator misses a number pattern, so ordinary misses must not end the colouring,
    // and a long string must stay one token: cut in two, it swaps the colours of the code after it.
    struct Sample {
        CodeLang Lang;
        const char* Line;
    };
    const Sample samples[] = {
        {CodeLang::Python,
         "self.total = self.base.width * 0.5 - other.height + math.sqrt(x.y)\n"
         "raise Error('a message of more than sixty characters, as long as people write them in code')\n"},
        {CodeLang::Glsl, "vec3 c = mix(a.xyz, b.xyz, 0.5) * 0.25 - normalize(n.xyz + l.xyz);\n"},
        {CodeLang::Lua,
         "obj.pos.x = obj.pos.x + obj.vel.x * dt - obj.drag.x\n"
         "print('a message of more than sixty characters, as long as people write them in code', x.y)\n"},
        {CodeLang::Sql,
         "INSERT INTO t VALUES (-1, 2.5, 'a value of more than sixty characters, as people store them', a.b);\n"},
        {CodeLang::Markdown,
         "- see [a link](https://example.com/a/path/that/is/longer/than/sixty/characters/in/all) * 1 - 2\n"},
        {CodeLang::Json, "{\"offset\": -1.5, \"on\": true},\n"}};
    for (const Sample& sample : samples) {
        const std::string language = CanonicalName(sample.Lang);
        CAPTURE(language);
        std::string src;
        while (src.size() < 100000) {
            src += sample.Line;
        }
        ResetCacheForTest();
        std::vector<Token> line;
        Tokenize(sample.Line, std::strlen(sample.Line), sample.Lang, line);
        std::vector<Token> toks;
        Tokenize(src.data(), src.size(), sample.Lang, toks);
        REQUIRE(toks.size() % line.size() == 0);
        for (std::size_t i = 0; i < toks.size(); ++i) {
            CAPTURE(i);
            REQUIRE(toks[i].length == line[i % line.size()].length);
            REQUIRE(toks[i].palette == line[i % line.size()].palette);
        }
    }
}

TEST_CASE("CodeColorView::Tokenize — how far ahead a string or a link is matched") {
    const auto firstToken = [](const std::string& src, CodeLang lang) {
        std::vector<Token> toks;
        Tokenize(src.data(), src.size(), lang, toks);
        REQUIRE(!toks.empty());
        return toks.front();
    };
    ResetCacheForTest();
    for (const CodeLang lang : {CodeLang::Lua, CodeLang::Sql}) {
        const std::string language = CanonicalName(lang);
        CAPTURE(language);
        const Token longest = firstToken("'" + std::string(510, 'x') + "' y", lang);
        CHECK(longest.palette == TokenPalette::String);
        CHECK(longest.length == 512);
        // An apostrophe in prose must not colour everything up to the next one, however far that is.
        CHECK(firstToken("'" + std::string(511, 'x') + "' y", lang).palette != TokenPalette::String);
    }

    // The link pattern has missed often enough here to be on its short window.
    const std::string link = "[a link](https://example.com/" + std::string(100, 'p') + ")";
    std::string src;
    for (int i = 0; i < 5000; ++i) {
        src += "[ ";
    }
    src += "\n" + std::string(600, ' ') + link;
    std::vector<Token> toks;
    Tokenize(src.data(), src.size(), CodeLang::Markdown, toks);
    REQUIRE(!toks.empty());
    CHECK(toks.back().palette == TokenPalette::KnownIdentifier);
    CHECK(toks.back().length == static_cast<int>(link.size()));
}

TEST_CASE("RegexFirstBytes: reads the first bytes of a pattern") {
    const auto bytes = [](const char* pattern) {
        const ByteSet set = RegexFirstBytes(pattern);
        std::string out;
        for (unsigned b = 0; b < 0x80; ++b) {
            if (set.test(b)) {
                out.push_back(static_cast<char>(b));
            }
        }
        return out;
    };
    CHECK(bytes("abc") == "a");
    CHECK(bytes("L?x+") == "Lx");
    CHECK(bytes("[+-]?([0-3]+|[.]5)") == "+-.0123");
    CHECK(bytes("^(-{3,}|\\*{3,}|_{3,})$") == "*-_");
    CHECK(bytes("^[ \\t]*([-*+]|\\d+\\.)") == "\t *+-0123456789");
    CHECK(bytes("a{0,2}b") == "ab");
    CHECK(bytes("(a*)+b") == "ab");
    CHECK(bytes("(a|)b") == "ab");
    CHECK(bytes("'''[\\s\\S]*?'''") == "'"); // an any-byte class further on does not matter
    CHECK(RegexFirstBytes("[^\"\\\\]").count() == 254);
}

TEST_CASE("RegexFirstBytes: a pattern it cannot read gets every byte" * doctest::test_suite("[high-risk]")) {
    for (const char* pattern :
         {"",        "a*",          "(?=a)b", "(?:a)",   "\\w",       "\\bword",   "\\x41",
          "\\u0041", "[[:digit:]]", "[^\\d]", "[\\t-x]", "[a-\\x7a]", "[!-[.a.]]", "[]",
          "(a",      "a)",          "[a",     "a{2",     "\\",        "\xC3\xA9",  "((((((((((a))))))))))",
          ".x",      "|a"}) {
        CAPTURE(pattern);
        CHECK(RegexFirstBytes(pattern).all());
    }
}

TEST_CASE("RegexFirstBytes: never rules out a byte that a vendored language's pattern matches" *
          doctest::test_suite("[high-risk]")) {
    using Ld = TextEditor::LanguageDefinition;
    // What may follow the first byte, so that every pattern in use has some match.
    static const char* const kTails[] = {"",   "x",    "0",   "1",  "x1F",  "\"", "a\"",  "'",     "a'",    "\\n'",
                                         " #", " #if", "#if", "if", "*a**", "a*", "a`",   "~a~~",  "1. ",   "- ",
                                         ". ", " ",    "--",  "**", "__",   ".5", "## a", "a](b)", "[a](b)"};
    for (const Ld* ld : {&Ld::CPlusPlus(), &Ld::HLSL(), &Ld::GLSL(), &Ld::C(), &Ld::SQL(), &Ld::AngelScript(),
                         &Ld::Lua(), &Ld::Markdown()}) {
        CAPTURE(ld->mName);
        for (const auto& entry : ld->mTokenRegexStrings) {
            CAPTURE(entry.first);
            const std::regex pattern(entry.first);
            const ByteSet first = RegexFirstBytes(entry.first);
            CHECK(!first.all()); // every pattern in use is read
            int matchingBytes = 0;
            for (unsigned b = 1; b < 256; ++b) {
                CAPTURE(b);
                for (const char* tail : kTails) {
                    const std::string text = std::string(1, static_cast<char>(b)) + tail;
                    std::cmatch m;
                    if (std::regex_search(text.data(), text.data() + text.size(), m, pattern,
                                          std::regex_constants::match_continuous)) {
                        ++matchingBytes;
                        CHECK(first.test(b));
                        break;
                    }
                }
            }
            CHECK(matchingBytes > 0);
        }
    }
}

TEST_CASE("CodeColorView::Tokenize — a quoted literal is matched like the pattern it replaces" *
          doctest::test_suite("[high-risk]")) {
    // Quoted-literal patterns are matched by a linear scan, not by std::regex. Every string of up to
    // six characters after the opening quote must give the token the regular expression gives.
    const std::regex pattern("\\\"(\\\\.|[^\\\"])*\\\"");
    const char alphabet[] = {'"', '\\', 'a'};
    ResetCacheForTest();
    for (int length = 0; length <= 6; ++length) {
        int combinations = 1;
        for (int i = 0; i < length; ++i) {
            combinations *= 3;
        }
        for (int value = 0; value < combinations; ++value) {
            std::string src(1, '"');
            for (int i = 0, rest = value; i < length; ++i, rest /= 3) {
                src.push_back(alphabet[rest % 3]);
            }
            CAPTURE(src);
            std::cmatch m;
            const bool matches = std::regex_search(src.data(), src.data() + src.size(), m, pattern,
                                                   std::regex_constants::match_continuous);
            std::vector<Token> toks;
            Tokenize(src.data(), src.size(), CodeLang::Json, toks);
            REQUIRE(!toks.empty());
            REQUIRE(toks[0].start == 0);
            if (matches) {
                CHECK(toks[0].palette == TokenPalette::String);
                CHECK(toks[0].length == static_cast<int>(m.length(0)));
            } else {
                CHECK(toks[0].palette != TokenPalette::String);
                CHECK(toks[0].length == 1);
            }
        }
    }
}

TEST_CASE("CodeColorView::Tokenize — a very long string literal is one String token" *
          doctest::test_suite("[high-risk]")) {
    // The length of a literal no longer decides its colour: it is not cut at the regex window.
    ResetCacheForTest();
    const std::string body = std::string(100000, 'x') + "\\\"" + std::string(100000, 'y');
    for (const CodeLang lang : {CodeLang::Python, CodeLang::Bash, CodeLang::Json, CodeLang::Lua, CodeLang::Sql}) {
        CAPTURE(static_cast<int>(lang));
        const std::string src = "\"" + body + "\"";
        std::vector<Token> toks;
        Tokenize(src.data(), src.size(), lang, toks);
        REQUIRE(toks.size() == 1);
        CHECK(toks[0].palette == TokenPalette::String);
        CHECK(toks[0].start == 0);
        CHECK(toks[0].length == static_cast<int>(src.size()));
    }
}

namespace {

// The end of the last token: the furthest position in the text that drawing it reads.
int EndOfTokens(const std::vector<Token>& tokens) {
    int end = 0;
    for (const Token& token : tokens) {
        end = (std::max)(end, token.start + token.length);
    }
    return end;
}

} // namespace

TEST_CASE("CodeColorView::TokenizeCached — every text gets tokens that cover it, and a repeated one is a hit") {
    ResetCacheForTest();
    std::vector<std::string> texts;
    for (int lines = 1; lines <= 20; ++lines) {
        std::string text;
        for (int i = 0; i < lines; ++i) {
            text += "x = 1;";
        }
        texts.push_back(text);
    }
    for (int round = 0; round < 2; ++round) {
        for (const std::string& text : texts) {
            CHECK(EndOfTokens(*TokenizeCachedForTest(text.data(), text.size(), CodeLang::Python)) ==
                  static_cast<int>(text.size()));
        }
        CHECK(GetCacheRebuildCountForTest() == texts.size());
    }
    ResetCacheForTest();
}

TEST_CASE("CodeColorView::TokenizeCached — texts of different length with the same content hash keep their own tokens" *
          doctest::test_suite("[high-risk]")) {
    struct HashRestorer {
        ~HashRestorer() {
            SetContentHashForTest(nullptr);
            ResetCacheForTest();
        }
    } restorer; // also when a check below throws
    ResetCacheForTest();
    SetContentHashForTest([](const char*, std::size_t) -> std::uint64_t { return 7; });
    const std::string longer = "x = 1; y = 2; z = 3";
    const std::string shorter = "x = 1";
    for (const std::string* text : {&longer, &shorter, &longer}) {
        CHECK(EndOfTokens(*TokenizeCachedForTest(text->data(), text->size(), CodeLang::Python)) ==
              static_cast<int>(text->size()));
    }
    CHECK(GetCacheRebuildCountForTest() == 2U); // the third is a hit
}
