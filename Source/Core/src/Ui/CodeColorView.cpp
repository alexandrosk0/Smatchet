#include "CodeColorView.h"

#include "CppSyntaxHighlight.h"
#include "TunableLimits.h"
#include "Logger.h"
#include "RegexFirstBytesPure.h"
#include "SmatchetTheme.h"

#include "TextEditor.h"
#include "imgui.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstring>
#include <list>
#include <memory>
#include <mutex>
#include <regex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace smatchet {
namespace code_color {

namespace {

// Tag → CodeLang alias map
// Case-insensitive, alias-rich per code-syntax-coloring-and-tooltips
// § Slice 1 step 2. Order doesn't matter; linear-scan lookup against a small
// constant table (~30 entries) is faster than std::unordered_map for this
// size and gives compile-time-checkable coverage.

struct TagAlias {
    const char* tag;
    CodeLang lang;
};

constexpr TagAlias kAliases[] = {
    // CPlusPlus — note .h / .hpp / .hh / .hxx are routed to CPlusPlus, not C,
    // for back-compat with the existing IsCppLikeLangTag() coverage and
    // because Smatchet's own `.h` files are C++.
    {"cpp", CodeLang::CPlusPlus},
    {"c++", CodeLang::CPlusPlus},
    {"cxx", CodeLang::CPlusPlus},
    {"cc", CodeLang::CPlusPlus},
    {"hpp", CodeLang::CPlusPlus},
    {"h", CodeLang::CPlusPlus},
    {"hh", CodeLang::CPlusPlus},
    {"hxx", CodeLang::CPlusPlus},
    // C — only the literal "c" tag; not .h headers (per above).
    {"c", CodeLang::C},
    // Shading languages
    {"glsl", CodeLang::Glsl},
    {"vert", CodeLang::Glsl},
    {"frag", CodeLang::Glsl},
    {"hlsl", CodeLang::Hlsl},
    // Scripting
    {"lua", CodeLang::Lua},
    {"py", CodeLang::Python},
    {"python", CodeLang::Python},
    {"python3", CodeLang::Python},
    {"bash", CodeLang::Bash},
    {"sh", CodeLang::Bash},
    {"zsh", CodeLang::Bash},
    {"shell", CodeLang::Bash},
    // Data / misc
    {"sql", CodeLang::Sql},
    {"as", CodeLang::AngelScript},
    {"angelscript", CodeLang::AngelScript},
    {"md", CodeLang::Markdown},
    {"markdown", CodeLang::Markdown},
    {"json", CodeLang::Json},
    {"jsonc", CodeLang::Json},
    // Plain — empty / explicit
    {"", CodeLang::Plain},
    {"txt", CodeLang::Plain},
    {"text", CodeLang::Plain},
    {"plaintext", CodeLang::Plain},
};

std::string ToLower(const std::string& s) {
    std::string out(s.size(), '\0');
    std::transform(s.begin(), s.end(), out.begin(),
                   [](char c) { return static_cast<char>(std::tolower(static_cast<unsigned char>(c))); });
    return out;
}

// Hand-rolled LanguageDefinitions for Python / Bash / Json
// Same pattern as TextEditor.cpp's Markdown() factory at line 3630 — populate
// the LD's keyword set + regex strings + comment delimiters, leave mTokenize
// nullptr so the regex-fallback path drives tokenization. Lazy init via
// function-local statics; thread-safe per C++14 ctor semantics.

const TextEditor::LanguageDefinition& PythonLd() {
    static bool inited = false;
    static TextEditor::LanguageDefinition langDef;
    if (!inited) {
        // 35 reserved keywords (Python 3.x). Pinned by the slice-1 doctest's
        // palette-index histogram so drift fails loudly.
        static const char* const kKeywords[] = {
            "False", "None",     "True",  "and",    "as",   "assert", "async",  "await",    "break",
            "class", "continue", "def",   "del",    "elif", "else",   "except", "finally",  "for",
            "from",  "global",   "if",    "import", "in",   "is",     "lambda", "nonlocal", "not",
            "or",    "pass",     "raise", "return", "try",  "while",  "with",   "yield"};
        for (const char* k : kKeywords) {
            langDef.mKeywords.insert(k);
        }
        // 30 common builtins — tagged via mIdentifiers so they render as
        // KnownIdentifier (Identifier palette by default).
        static const char* const kBuiltins[] = {
            "print", "len",  "range",      "list",      "dict", "set",   "tuple",  "int",    "str",      "float",
            "bool",  "type", "isinstance", "enumerate", "zip",  "map",   "filter", "sorted", "reversed", "min",
            "max",   "sum",  "any",        "all",       "open", "super", "iter",   "next",   "repr",     "hash"};
        for (const char* b : kBuiltins) {
            TextEditor::Identifier id;
            id.mDeclaration = "Python builtin";
            langDef.mIdentifiers.insert(std::make_pair(std::string(b), id));
        }
        // Comment + literal regexes. `#`-line-comments; triple-quoted blocks
        // collapsed to single-quote-strings (the vendored regex engine is
        // greedy-aware so `\"\"\"[\\s\\S]*?\"\"\"` matches a triple-string).
        langDef.mTokenRegexStrings.push_back({"\"\"\"[\\s\\S]*?\"\"\"", TextEditor::PaletteIndex::String});
        langDef.mTokenRegexStrings.push_back({"\'\'\'[\\s\\S]*?\'\'\'", TextEditor::PaletteIndex::String});
        langDef.mTokenRegexStrings.push_back({"\\\"(\\\\.|[^\\\"])*\\\"", TextEditor::PaletteIndex::String});
        langDef.mTokenRegexStrings.push_back({"\\\'(\\\\.|[^\\\'])*\\\'", TextEditor::PaletteIndex::String});
        langDef.mTokenRegexStrings.push_back(
            {"[+-]?([0-9]+([.][0-9]*)?|[.][0-9]+)([eE][+-]?[0-9]+)?", TextEditor::PaletteIndex::Number});
        langDef.mTokenRegexStrings.push_back({"@[a-zA-Z_][a-zA-Z0-9_]*", TextEditor::PaletteIndex::Preprocessor});
        langDef.mTokenRegexStrings.push_back({"[a-zA-Z_][a-zA-Z0-9_]*", TextEditor::PaletteIndex::Identifier});
        langDef.mTokenRegexStrings.push_back({"[\\[\\]\\{\\}\\!\\%\\^\\&\\*\\(\\)\\-\\+\\=\\~\\|\\<\\>\\?\\/\\;\\,\\.]",
                                              TextEditor::PaletteIndex::Punctuation});

        langDef.mCommentStart = "\"\"\""; // approximate — triple-quoted docstring
        langDef.mCommentEnd = "\"\"\"";
        langDef.mSingleLineComment = "#";

        langDef.mCaseSensitive = true;
        langDef.mAutoIndentation = true;
        langDef.mName = "Python";
        langDef.mTokenize = nullptr; // regex-only path
        inited = true;
    }
    return langDef;
}

const TextEditor::LanguageDefinition& BashLd() {
    static bool inited = false;
    static TextEditor::LanguageDefinition langDef;
    if (!inited) {
        static const char* const kKeywords[] = {"if",     "then",  "else",     "elif", "fi",   "case",     "esac",
                                                "for",    "while", "until",    "do",   "done", "function", "select",
                                                "return", "break", "continue", "in",   "time"};
        for (const char* k : kKeywords) {
            langDef.mKeywords.insert(k);
        }
        static const char* const kBuiltins[] = {"echo",  "cd",       "pwd",     "export", "source", "alias", "unalias",
                                                "local", "readonly", "declare", "unset",  "read",   "set",   "shift",
                                                "trap",  "exec",     "eval",    "exit",   "wait",   "test"};
        for (const char* b : kBuiltins) {
            TextEditor::Identifier id;
            id.mDeclaration = "Bash builtin";
            langDef.mIdentifiers.insert(std::make_pair(std::string(b), id));
        }
        langDef.mTokenRegexStrings.push_back({"\\\"(\\\\.|[^\\\"])*\\\"", TextEditor::PaletteIndex::String});
        langDef.mTokenRegexStrings.push_back({"\\\'(\\\\.|[^\\\'])*\\\'", TextEditor::PaletteIndex::String});
        // $VAR + ${VAR} + $1..$9 — preprocessor palette since they're
        // metacharacters that change shell behaviour.
        langDef.mTokenRegexStrings.push_back({"\\$\\{[^\\}]*\\}", TextEditor::PaletteIndex::Preprocessor});
        langDef.mTokenRegexStrings.push_back({"\\$[a-zA-Z_][a-zA-Z0-9_]*", TextEditor::PaletteIndex::Preprocessor});
        langDef.mTokenRegexStrings.push_back({"\\$[0-9]+", TextEditor::PaletteIndex::Preprocessor});
        langDef.mTokenRegexStrings.push_back({"[+-]?[0-9]+", TextEditor::PaletteIndex::Number});
        langDef.mTokenRegexStrings.push_back({"[a-zA-Z_][a-zA-Z0-9_]*", TextEditor::PaletteIndex::Identifier});
        langDef.mTokenRegexStrings.push_back({"[\\[\\]\\{\\}\\!\\%\\^\\&\\*\\(\\)\\-\\+\\=\\~\\|\\<\\>\\?\\/\\;\\,\\.]",
                                              TextEditor::PaletteIndex::Punctuation});

        langDef.mCommentStart = "";
        langDef.mCommentEnd = "";
        langDef.mSingleLineComment = "#";

        langDef.mCaseSensitive = true;
        langDef.mAutoIndentation = true;
        langDef.mName = "Bash";
        langDef.mTokenize = nullptr;
        inited = true;
    }
    return langDef;
}

const TextEditor::LanguageDefinition& JsonLd() {
    static bool inited = false;
    static TextEditor::LanguageDefinition langDef;
    if (!inited) {
        // Strict-JSON keywords. JSONC tag accepted as alias but the comment
        // delimiters below tolerate `//` so the tag handles both modes.
        langDef.mKeywords.insert("true");
        langDef.mKeywords.insert("false");
        langDef.mKeywords.insert("null");
        langDef.mTokenRegexStrings.push_back({"\\\"(\\\\.|[^\\\"])*\\\"", TextEditor::PaletteIndex::String});
        langDef.mTokenRegexStrings.push_back(
            {"[+-]?([0-9]+([.][0-9]*)?|[.][0-9]+)([eE][+-]?[0-9]+)?", TextEditor::PaletteIndex::Number});
        langDef.mTokenRegexStrings.push_back({"[a-zA-Z_][a-zA-Z0-9_]*", TextEditor::PaletteIndex::Identifier});
        langDef.mTokenRegexStrings.push_back({"[\\[\\]\\{\\}:,]", TextEditor::PaletteIndex::Punctuation});

        // JSONC tolerance — `//` line comments + `/* */` block comments. Strict
        // JSON forbids them but viewers commonly accept them; if the input is
        // strict-JSON these regexes never match anything.
        langDef.mCommentStart = "/*";
        langDef.mCommentEnd = "*/";
        langDef.mSingleLineComment = "//";

        langDef.mCaseSensitive = true;
        langDef.mAutoIndentation = false;
        langDef.mName = "JSON";
        langDef.mTokenize = nullptr;
        inited = true;
    }
    return langDef;
}

// LD lookup

const TextEditor::LanguageDefinition* LdForLang(CodeLang lang) {
    switch (lang) {
    case CodeLang::CPlusPlus:
        return &TextEditor::LanguageDefinition::CPlusPlus();
    case CodeLang::C:
        return &TextEditor::LanguageDefinition::C();
    case CodeLang::Lua:
        return &TextEditor::LanguageDefinition::Lua();
    case CodeLang::Glsl:
        return &TextEditor::LanguageDefinition::GLSL();
    case CodeLang::Hlsl:
        return &TextEditor::LanguageDefinition::HLSL();
    case CodeLang::Sql:
        return &TextEditor::LanguageDefinition::SQL();
    case CodeLang::AngelScript:
        return &TextEditor::LanguageDefinition::AngelScript();
    case CodeLang::Markdown:
        return &TextEditor::LanguageDefinition::Markdown();
    case CodeLang::Json:
        return &JsonLd();
    case CodeLang::Bash:
        return &BashLd();
    case CodeLang::Python:
        return &PythonLd();
    case CodeLang::Plain:
    default:
        return nullptr;
    }
}

// Tokenizer — single-pass left-to-right over the LD's tables

constexpr std::size_t kInputCap = 256 * 1024; // 256 KiB

TokenPalette ToTokenPalette(TextEditor::PaletteIndex p) {
    // Slot indices match the first 12 values of TextEditor::PaletteIndex; the
    // tail (Background.. Max) is editor chrome, never emitted by the tokenizer.
    const auto v = static_cast<std::uint8_t>(p);
    if (v <= static_cast<std::uint8_t>(TextEditor::PaletteIndex::MultiLineComment)) {
        return static_cast<TokenPalette>(v);
    }
    return TokenPalette::Default;
}

// Re-tag an Identifier token against the LD's keyword / known-identifier /
// preproc-identifier tables. No-op for any other palette. Shared verbatim by
// the LD-tokenize-callback path and the regex-fallback path (steps 4 + 5).
void ReclassifyIdentifier(const char* tok_begin, const char* tok_end, const TextEditor::LanguageDefinition& ld,
                          Token& t) {
    if (t.palette != TokenPalette::Identifier) {
        return;
    }
    std::string tok(tok_begin, tok_end);
    const std::string lookup = ld.mCaseSensitive ? tok : ToLower(tok);
    if (ld.mKeywords.find(lookup) != ld.mKeywords.end()) {
        t.palette = TokenPalette::Keyword;
    } else if (ld.mIdentifiers.find(lookup) != ld.mIdentifiers.end()) {
        t.palette = TokenPalette::KnownIdentifier;
    } else if (ld.mPreprocIdentifiers.find(lookup) != ld.mPreprocIdentifiers.end()) {
        t.palette = TokenPalette::PreprocIdentifier;
    }
}

// Step 1 — whitespace run as a Default-palette span (no colour, preserves byte
// offsets). Returns true + advances `p` when it consumed a span.
bool ScanWhitespace(const char* begin, const char*& p, const char* end, std::vector<Token>& outTokens) {
    if (!std::isspace(static_cast<unsigned char>(*p))) {
        return false;
    }
    const char* ws_start = p;
    while (p < end && std::isspace(static_cast<unsigned char>(*p))) {
        ++p;
    }
    Token t;
    t.start = static_cast<int>(ws_start - begin);
    t.length = static_cast<int>(p - ws_start);
    t.palette = TokenPalette::Default;
    outTokens.push_back(t);
    return true;
}

// Step 2 — single-line comment shortcut (faster than regex; LDs that need it
// always set mSingleLineComment).
bool ScanSingleLineComment(const char* begin, const char*& p, const char* end, const TextEditor::LanguageDefinition& ld,
                           std::vector<Token>& outTokens) {
    if (ld.mSingleLineComment.empty() || static_cast<std::size_t>(end - p) < ld.mSingleLineComment.size() ||
        std::memcmp(p, ld.mSingleLineComment.c_str(), ld.mSingleLineComment.size()) != 0) {
        return false;
    }
    const char* line_end = p;
    while (line_end < end && *line_end != '\n') {
        ++line_end;
    }
    Token t;
    t.start = static_cast<int>(p - begin);
    t.length = static_cast<int>(line_end - p);
    t.palette = TokenPalette::Comment;
    outTokens.push_back(t);
    p = line_end;
    return true;
}

// Step 3 — block-comment shortcut.
bool ScanBlockComment(const char* begin, const char*& p, const char* end, const TextEditor::LanguageDefinition& ld,
                      std::vector<Token>& outTokens) {
    if (ld.mCommentStart.empty() || ld.mCommentEnd.empty() ||
        static_cast<std::size_t>(end - p) < ld.mCommentStart.size() ||
        std::memcmp(p, ld.mCommentStart.c_str(), ld.mCommentStart.size()) != 0) {
        return false;
    }
    const char* block_end = p + ld.mCommentStart.size();
    while (block_end < end) {
        if (static_cast<std::size_t>(end - block_end) >= ld.mCommentEnd.size() &&
            std::memcmp(block_end, ld.mCommentEnd.c_str(), ld.mCommentEnd.size()) == 0) {
            block_end += ld.mCommentEnd.size();
            break;
        }
        ++block_end;
    }
    Token t;
    t.start = static_cast<int>(p - begin);
    t.length = static_cast<int>(block_end - p);
    t.palette = TokenPalette::MultiLineComment;
    outTokens.push_back(t);
    p = block_end;
    return true;
}

// Step 4 — LD-supplied tokenize callback (set by CPlusPlus / Lua / etc.).
bool ScanLdTokenize(const char* begin, const char*& p, const char* end, const TextEditor::LanguageDefinition& ld,
                    std::vector<Token>& outTokens) {
    if (!ld.mTokenize) {
        return false;
    }
    const char* out_begin = nullptr;
    const char* out_end = nullptr;
    TextEditor::PaletteIndex idx = TextEditor::PaletteIndex::Default;
    if (!ld.mTokenize(p, end, out_begin, out_end, idx) || out_end <= out_begin) {
        return false;
    }
    Token t;
    t.start = static_cast<int>(out_begin - begin);
    t.length = static_cast<int>(out_end - out_begin);
    t.palette = ToTokenPalette(idx);
    ReclassifyIdentifier(out_begin, out_end, ld, t);
    outTokens.push_back(t);
    p = out_end;
    return true;
}

// Step 5 — regex-fallback path. Picks the longest match across all patterns.
//
// The text is a fenced code block from a ticket, so another person wrote it. std::regex matches by
// recursion (one stack frame per character on libstdc++), so a single long token overflowed the
// stack, and compiling every pattern again for every token made a large block cost seconds. The
// patterns are therefore compiled once per Tokenize call, and a regex match only ever looks at the
// next kRegexMatchWindow bytes: a longer token is coloured in pieces, which only affects colours.
// This runs on the draw path, so the regex work is bounded too. A pattern is only tried on a byte it can
// start with. A miss is ordinary (an operator fails the number pattern), but in a Markdown block of digits
// one pattern scans a whole window at every byte and never matches: after kFullWindowMisses misses a
// pattern gets the short window, and after kMaxPatternMisses it is not tried again in this text. Very dense
// ordinary code of well over 100 KB can get there with the number pattern, and then only loses that colour.

constexpr std::size_t kRegexMatchWindow = 512;
constexpr std::size_t kShortRegexMatchWindow = 256;
constexpr int kFullWindowMisses = 4096;
constexpr int kMaxPatternMisses = 16384;

// A quoted-literal pattern,  [L?] Q ( \\. | [^Q] )* Q  with Q a double or single quote, is the one
// shape in the language definitions whose loop holds a group. The standard library matchers
// recurse once per character on such a loop, and the Microsoft one stops with error_stack after a
// few hundred levels, which a sanitizer build with its larger frames does not survive on a 1 MB
// stack. These patterns are therefore matched by MatchQuotedLiteral, a linear scan that returns
// what the pattern returns, at any length. The simple form  ' [^']* '  is matched there too, always in
// the full window: a string that a short window cuts in two swaps the colours of the text after it.
struct CompiledTokenPattern {
    std::regex Regex;
    TextEditor::PaletteIndex Palette = TextEditor::PaletteIndex::Default;
    char Quote = '\0'; // not '\0': a quoted-literal pattern, matched by hand; Regex is unused
    bool OptionalWidePrefix = false;
    bool BackslashEscapes = true;
    ByteSet FirstBytes; // for a regex pattern: the only bytes a match can start with
    int Misses = 0;     // for a regex pattern: how often it was run in this text and did not match
};

bool ParseQuotedLiteralPattern(const std::string& pattern, CompiledTokenPattern& out) {
    static const char* const kDoubleQuoted = "\\\"(\\\\.|[^\\\"])*\\\"";
    static const char* const kSingleQuoted = "\\'(\\\\.|[^\\'])*\\'";
    static const char* const kSimpleSingleQuoted = "\\'[^\\']*\\'";
    const std::size_t bodyAt = (pattern.compare(0, 2, "L?") == 0) ? 2 : 0;
    if (pattern.compare(bodyAt, std::string::npos, kDoubleQuoted) == 0) {
        out.Quote = '"';
    } else if (pattern.compare(bodyAt, std::string::npos, kSingleQuoted) == 0) {
        out.Quote = '\'';
    } else if (pattern.compare(bodyAt, std::string::npos, kSimpleSingleQuoted) == 0) {
        out.Quote = '\'';
        out.BackslashEscapes = false;
    } else {
        return false;
    }
    out.OptionalWidePrefix = (bodyAt != 0);
    return true;
}

// The end of the quoted literal that starts at p, or nullptr. Same result as the regular expression:
// the first quote that no backslash escapes closes the literal; when there is none, the pattern
// backtracks to the last escaped quote and reads its backslash as an ordinary character. In the simple
// form (BackslashEscapes is false) a backslash is always an ordinary character.
const char* MatchQuotedLiteral(const char* p, const char* end, const CompiledTokenPattern& pattern) {
    const char quote = pattern.Quote;
    if (pattern.OptionalWidePrefix && p < end && *p == 'L') {
        ++p;
    }
    if (p >= end || *p != quote) {
        return nullptr;
    }
    const char* lastEscapedQuoteEnd = nullptr;
    const char* q = p + 1;
    while (q < end) {
        if (*q == quote) {
            return q + 1;
        }
        if (pattern.BackslashEscapes && *q == '\\' && q + 1 < end) {
            if (q[1] == quote) {
                lastEscapedQuoteEnd = q + 2;
            }
            q += 2;
        } else {
            ++q;
        }
    }
    return lastEscapedQuoteEnd;
}

std::vector<CompiledTokenPattern> CompileTokenPatterns(const TextEditor::LanguageDefinition& ld) {
    std::vector<CompiledTokenPattern> compiled;
    compiled.reserve(ld.mTokenRegexStrings.size());
    for (const auto& kv : ld.mTokenRegexStrings) {
        CompiledTokenPattern pattern;
        pattern.Palette = kv.second;
        if (!ParseQuotedLiteralPattern(kv.first, pattern)) {
            try {
                pattern.Regex = std::regex(kv.first);
                pattern.FirstBytes = RegexFirstBytes(kv.first);
            } catch (const std::regex_error&) {
                // A pattern of the language definition that does not compile is skipped.
                LOG_WARN("CodeColorView: regex compile failed for LD pattern");
                continue;
            }
        }
        compiled.push_back(std::move(pattern));
    }
    return compiled;
}

// The end of this pattern's match at p, or nullptr.
const char* MatchTokenPattern(CompiledTokenPattern& pattern, const char* p, const char* end) {
    const std::size_t remaining = static_cast<std::size_t>(end - p);
    if (pattern.Quote != '\0') {
        const bool bounded = !pattern.BackslashEscapes && remaining > kRegexMatchWindow;
        return MatchQuotedLiteral(p, bounded ? p + kRegexMatchWindow : end, pattern);
    }
    if (pattern.Misses >= kMaxPatternMisses || !pattern.FirstBytes.test(static_cast<unsigned char>(*p))) {
        return nullptr;
    }
    const std::size_t window = (pattern.Misses < kFullWindowMisses) ? kRegexMatchWindow : kShortRegexMatchWindow;
    const char* const windowEnd = (remaining > window) ? p + window : end;
    try {
        std::cmatch m;
        if (std::regex_search(p, windowEnd, m, pattern.Regex, std::regex_constants::match_continuous) &&
            m.position(0) == 0) {
            return p + m.length(0);
        }
    } catch (const std::regex_error&) {
        // The matcher gave up (error_complexity / error_stack): this pattern does not match here.
        LOG_WARN("CodeColorView: regex match abandoned for LD pattern");
    }
    ++pattern.Misses;
    return nullptr;
}

bool ScanRegexFallback(const char* begin, const char*& p, const char* end, std::vector<CompiledTokenPattern>& patterns,
                       const TextEditor::LanguageDefinition& ld, std::vector<Token>& outTokens) {
    const char* best_end = nullptr;
    TextEditor::PaletteIndex best_idx = TextEditor::PaletteIndex::Default;
    for (CompiledTokenPattern& pattern : patterns) {
        const char* const match_end = MatchTokenPattern(pattern, p, end);
        if (match_end != nullptr && (best_end == nullptr || match_end > best_end)) {
            best_end = match_end;
            best_idx = pattern.Palette;
        }
    }
    if (best_end == nullptr || best_end <= p) {
        return false;
    }
    Token t;
    t.start = static_cast<int>(p - begin);
    t.length = static_cast<int>(best_end - p);
    t.palette = ToTokenPalette(best_idx);
    ReclassifyIdentifier(p, best_end, ld, t);
    outTokens.push_back(t);
    p = best_end;
    return true;
}

void TokenizeWithLd(const char* begin, const char* end, const TextEditor::LanguageDefinition& ld,
                    std::vector<Token>& outTokens) {
    std::vector<CompiledTokenPattern> patterns = CompileTokenPatterns(ld);
    const char* p = begin;
    while (p < end) {
        if (ScanWhitespace(begin, p, end, outTokens)) {
            continue;
        }
        if (ScanSingleLineComment(begin, p, end, ld, outTokens)) {
            continue;
        }
        if (ScanBlockComment(begin, p, end, ld, outTokens)) {
            continue;
        }
        if (ScanLdTokenize(begin, p, end, ld, outTokens)) {
            continue;
        }
        if (ScanRegexFallback(begin, p, end, patterns, ld, outTokens)) {
            continue;
        }

        // 6. Default — advance one byte as Default so the loop terminates.
        Token t;
        t.start = static_cast<int>(p - begin);
        t.length = 1;
        t.palette = TokenPalette::Default;
        outTokens.push_back(t);
        ++p;
    }
}

// Cache — (content_hash, content_length, lang, theme_revision) -> vector<Token>, least recently used first out.
// Two texts with the same FNV-1a hash can be made on purpose, so the length is part of the key: a wrong hit can then
// only colour the wrong words, never read past the end of the text.

std::uint64_t Fnv1a64(const char* data, std::size_t len) {
    std::uint64_t h = 1469598103934665603ULL;
    for (std::size_t i = 0; i < len; ++i) {
        h ^= static_cast<unsigned char>(data[i]);
        h *= 1099511628211ULL;
    }
    return h;
}

struct CacheKey {
    std::uint64_t contentHash;
    std::size_t contentLength;
    CodeLang lang;
    // Slice 3 of code-syntax-coloring-and-tooltips.
    // Snapshot of `SmatchetTheme::GetThemeRevision()` at insert time. Theme
    // swap bumps the live revision; lookup miss fires when the live value
    // doesn't equal the snapshot stored in the key, so per-token colour
    // tables stay current automatically. Same shape as the existing per-
    // theme palette invalidation in SmatchetThemeSyntaxColors.
    std::uint64_t themeRevision;
    bool operator==(const CacheKey& o) const {
        return contentHash == o.contentHash && contentLength == o.contentLength && lang == o.lang &&
               themeRevision == o.themeRevision;
    }
};

struct CacheKeyHasher {
    std::size_t operator()(const CacheKey& k) const noexcept {
        return static_cast<std::size_t>(k.contentHash) ^ (k.contentLength << 7) ^
               (static_cast<std::size_t>(k.lang) << 1) ^ (static_cast<std::size_t>(k.themeRevision) << 17);
    }
};

struct CacheEntry {
    CacheEntry(const CacheKey& k, std::shared_ptr<const std::vector<Token>> t, int frame)
        : key(k), tokens(std::move(t)), lastFrame(frame) {}
    CacheKey key;
    std::shared_ptr<const std::vector<Token>> tokens;
    int lastFrame; // ImGui frame of the last use; 0 outside a frame
};

// Cap: limits::Get().CodeColorCacheMax (default 256), read on the insert path only.
std::mutex g_cacheMutex;
std::list<CacheEntry> g_cacheEntries; // most recently used first
std::unordered_map<CacheKey, std::list<CacheEntry>::iterator, CacheKeyHasher> g_cache;

int CurrentFrame() { return ImGui::GetCurrentContext() != nullptr ? ImGui::GetFrameCount() : 0; }

// Drops the least recently used entries above the cap. An entry drawn in this frame or the last one
// stays even then: a view that draws more texts than the cap would otherwise tokenize them all again in every frame.
void EvictCacheEntries(int frame) {
    const std::size_t cap = static_cast<std::size_t>((std::max)(1, smatchet::limits::Get().CodeColorCacheMax));
    while (g_cacheEntries.size() > cap && (frame <= 0 || g_cacheEntries.back().lastFrame < frame - 1)) {
        g_cache.erase(g_cacheEntries.back().key);
        g_cacheEntries.pop_back();
    }
}

// Cache-rebuild counter — bumped on every first-time tokenize for a (hash, lang)
// key. Production code never reads this; the slice-3 doctest uses it to assert
// theme-revision invalidation works. Always-present per Smatchet's *ForTest
// public-API convention.
std::size_t g_cacheRebuildCount = 0;

// CPP_CODE_AUDIT.md #24: returns a shared_ptr into an immutable, ref-counted entry
// rather than a reference into g_cache — a raw reference would dangle if a later
// concurrent call's eviction erased this exact key while the caller was still
// iterating the (unlocked) returned tokens. Unlike returning by value, the shared_ptr
// keeps the DrawColoredCode hot path zero-copy on a cache hit (code review flagged the
// by-value version as a per-frame vector<Token> copy against this dir's ≤6.94 ms/144 Hz
// UI budget) while still giving every caller its own independent, never-mutated owner.
std::shared_ptr<const std::vector<Token>> TokenizeCached(const char* data, std::size_t len, CodeLang lang,
                                                         std::uint64_t contentHash) {
    const CacheKey key{contentHash, len, lang, SmatchetTheme::GetThemeRevision()};
    const int frame = CurrentFrame();
    std::lock_guard<std::mutex> lk(g_cacheMutex);
    auto it = g_cache.find(key);
    if (it != g_cache.end()) {
        it->second->lastFrame = frame;
        g_cacheEntries.splice(g_cacheEntries.begin(), g_cacheEntries, it->second);
        return it->second->tokens;
    }
    auto fresh = std::make_shared<std::vector<Token>>();
    Tokenize(data, len, lang, *fresh);
    const std::shared_ptr<const std::vector<Token>> tokens = std::move(fresh);
    g_cacheEntries.emplace_front(key, tokens, frame);
    g_cache.emplace(key, g_cacheEntries.begin());
    ++g_cacheRebuildCount;
    EvictCacheEntries(frame);
    return tokens;
}

std::shared_ptr<const std::vector<Token>> TokenizeCached(const char* data, std::size_t len, CodeLang lang) {
    return TokenizeCached(data, len, lang, Fnv1a64(data, len));
}

// Render-side palette mapping

ImVec4 PaletteToThemeColor(TokenPalette p) {
    const SmatchetThemeSyntaxColors& s = SmatchetTheme::GetSyntaxColors();
    switch (p) {
    case TokenPalette::Keyword:
        return ImVec4(s.Keyword[0], s.Keyword[1], s.Keyword[2], s.Keyword[3]);
    case TokenPalette::Number:
        return ImVec4(s.Number[0], s.Number[1], s.Number[2], s.Number[3]);
    case TokenPalette::String:
        return ImVec4(s.String[0], s.String[1], s.String[2], s.String[3]);
    case TokenPalette::CharLiteral:
        return ImVec4(s.String[0], s.String[1], s.String[2], s.String[3]);
    case TokenPalette::Preprocessor:
        return ImVec4(s.Preprocessor[0], s.Preprocessor[1], s.Preprocessor[2], s.Preprocessor[3]);
    case TokenPalette::Comment:
        return ImVec4(s.Comment[0], s.Comment[1], s.Comment[2], s.Comment[3]);
    case TokenPalette::MultiLineComment:
        return ImVec4(s.Comment[0], s.Comment[1], s.Comment[2], s.Comment[3]);
    case TokenPalette::Identifier:
    case TokenPalette::KnownIdentifier:
    case TokenPalette::PreprocIdentifier:
        // Slice 6 — per-theme Identifier tint (was: ImGuiCol_Text default,
        // which blended into plain text). Tackles the user-reported "no
        // coloring" on callstack / annotate views where identifiers dominate.
        return ImVec4(s.Identifier[0], s.Identifier[1], s.Identifier[2], s.Identifier[3]);
    case TokenPalette::Punctuation:
    case TokenPalette::Default:
    default:
        return ImGui::GetStyleColorVec4(ImGuiCol_Text);
    }
}

// Flat-orange fallback for Plain. Matches the pre-existing tint at
// MarkdownPreviewRender.cpp:856 (kept for visual continuity).
constexpr ImVec4 kPlainTint(0.95f, 0.85f, 0.6f, 1.0f);

} // namespace

// Public API

CodeLang FromTag(const std::string& tag) {
    const std::string lower = ToLower(tag);
    const auto it =
        std::find_if(std::begin(kAliases), std::end(kAliases), [&](const TagAlias& a) { return lower == a.tag; });
    return (it != std::end(kAliases)) ? it->lang : CodeLang::Plain;
}

CodeLang LangFromFilePath(const std::string& path) {
    // Strip directories — find the last '/' or '\' separator.
    const std::size_t lastSep = path.find_last_of("/\\");
    const std::string basename = (lastSep == std::string::npos) ? path : path.substr(lastSep + 1);
    // Strip everything before the last '.'. Files with no dot (`Makefile`,
    // `Dockerfile`) fall through to Plain.
    const std::size_t lastDot = basename.find_last_of('.');
    if (lastDot == std::string::npos || lastDot + 1 >= basename.size()) {
        return CodeLang::Plain;
    }
    const std::string ext = basename.substr(lastDot + 1);
    return FromTag(ext);
}

const char* CanonicalName(CodeLang lang) {
    switch (lang) {
    case CodeLang::Plain:
        return "Plain text";
    case CodeLang::CPlusPlus:
        return "C++";
    case CodeLang::C:
        return "C";
    case CodeLang::Lua:
        return "Lua";
    case CodeLang::Glsl:
        return "GLSL";
    case CodeLang::Hlsl:
        return "HLSL";
    case CodeLang::Sql:
        return "SQL";
    case CodeLang::AngelScript:
        return "AngelScript";
    case CodeLang::Markdown:
        return "Markdown";
    case CodeLang::Json:
        return "JSON";
    case CodeLang::Bash:
        return "Bash";
    case CodeLang::Python:
        return "Python";
    }
    return "Unknown";
}

void Tokenize(const char* utf8, std::size_t len, CodeLang lang, std::vector<Token>& outTokens) {
    if (utf8 == nullptr || len == 0) {
        return;
    }
    if (len > kInputCap) {
        len = kInputCap;
    }
    if (lang == CodeLang::Plain) {
        Token t;
        t.start = 0;
        t.length = static_cast<int>(len);
        t.palette = TokenPalette::Default;
        outTokens.push_back(t);
        return;
    }
    const TextEditor::LanguageDefinition* ld = LdForLang(lang);
    if (ld == nullptr) {
        Token t;
        t.start = 0;
        t.length = static_cast<int>(len);
        t.palette = TokenPalette::Default;
        outTokens.push_back(t);
        return;
    }
    TokenizeWithLd(utf8, utf8 + len, *ld, outTokens);
}

void DrawColoredCode(const char* utf8, CodeLang lang) {
    if (utf8 == nullptr || utf8[0] == '\0') {
        ImGui::Dummy(ImVec2(0, ImGui::GetTextLineHeight()));
        return;
    }
    // CPlusPlus / C — delegate to the existing tokenizer to preserve byte-for-byte
    // existing behaviour on Smatchet's most-used path.
    if (lang == CodeLang::CPlusPlus || lang == CodeLang::C) {
        DrawColoredCppText(utf8);
        return;
    }
    if (lang == CodeLang::Plain) {
        ImGui::PushStyleColor(ImGuiCol_Text, kPlainTint);
        ImGui::TextUnformatted(utf8);
        ImGui::PopStyleColor();
        return;
    }

    const std::size_t len = std::strlen(utf8);
    const std::shared_ptr<const std::vector<Token>> tokens = TokenizeCached(utf8, len, lang);

    // Emit tokens with newline-aware ImGui::SameLine layout — same shape as
    // CppSyntaxHighlight's DrawColoredCppText so the rendered output looks
    // identical to the existing C++ path for non-cpp languages.
    bool firstOnLine = true;
    for (const Token& t : *tokens) {
        if (t.length <= 0) {
            continue;
        }
        const char* tok_begin = utf8 + t.start;
        const char* tok_end = tok_begin + t.length;
        // Split on \n so each line emits as its own ImGui row.
        const char* segment_begin = tok_begin;
        const char* p = tok_begin;
        while (p < tok_end) {
            if (*p == '\n') {
                if (p > segment_begin) {
                    if (!firstOnLine) {
                        ImGui::SameLine(0.f, 0.f);
                    }
                    const ImVec4 col = PaletteToThemeColor(t.palette);
                    ImGui::PushStyleColor(ImGuiCol_Text, col);
                    ImGui::TextUnformatted(segment_begin, p);
                    ImGui::PopStyleColor();
                    // No need to set firstOnLine=false here — the line break
                    // below resets to true regardless, making this write dead
                    // (cppcheck redundantAssignment, clang-analyzer dead-store).
                } else if (firstOnLine) {
                    // A blank line still takes a row; the background and the selection count it.
                    ImGui::Dummy(ImVec2(0.0f, ImGui::GetTextLineHeight()));
                }
                // Newline — drop to next ImGui row.
                firstOnLine = true;
                segment_begin = p + 1;
            }
            ++p;
        }
        if (segment_begin < tok_end) {
            if (!firstOnLine) {
                ImGui::SameLine(0.f, 0.f);
            }
            const ImVec4 col = PaletteToThemeColor(t.palette);
            ImGui::PushStyleColor(ImGuiCol_Text, col);
            ImGui::TextUnformatted(segment_begin, tok_end);
            ImGui::PopStyleColor();
            firstOnLine = false;
        }
    }
    if (firstOnLine) {
        // The empty row after a final line end, as DrawColoredCppText draws it.
        ImGui::Dummy(ImVec2(0.0f, ImGui::GetTextLineHeight()));
    }
}

void DrawColoredCodeBlock(const char* utf8, CodeLang lang, const std::string& /*langTagOrigin*/) {
    // Slice 1: just calls DrawColoredCode. Slice 4 will overlay the language
    // badge + tooltip in the block's top-right corner using langTagOrigin.
    DrawColoredCode(utf8, lang);
}

std::size_t GetCacheRebuildCountForTest() {
    std::lock_guard<std::mutex> lk(g_cacheMutex);
    return g_cacheRebuildCount;
}

void ResetCacheForTest() {
    std::lock_guard<std::mutex> lk(g_cacheMutex);
    g_cache.clear();
    g_cacheEntries.clear();
    g_cacheRebuildCount = 0;
}

std::shared_ptr<const std::vector<Token>> TokenizeCachedForTest(const char* utf8, std::size_t len, CodeLang lang) {
    return TokenizeCached(utf8, len, lang);
}

std::shared_ptr<const std::vector<Token>> TokenizeCachedWithHashForTest(const char* utf8, std::size_t len,
                                                                        CodeLang lang, std::uint64_t contentHash) {
    return TokenizeCached(utf8, len, lang, contentHash);
}

} // namespace code_color
} // namespace smatchet
