// RedactLogLine's hand-written scans (#2304) checked against the std::regex pipeline they replaced,
// plus long-token inputs that made that pipeline quadratic or throw.
//
// The oracle below is that pipeline. Lines without a secret's name must come out the same; for lines with one the scans
// hide more, and must never show a piece that the pipeline hid. On a standard library whose matcher has a complexity
// budget (MSVC STL 14.51+) the oracle itself can throw on a long sample; such a sample is skipped, and the generated
// lines are kept short so that stays rare.

#include "TextRedaction.h"

#include <doctest/doctest.h>

#include <cstdint>
#include <ctime>
#include <random>
#include <regex>
#include <string>
#include <vector>

using smatchet::privacy::RedactLogLine;

namespace {

namespace oracle {

const char* const kRedacted = "<redacted>";

const std::regex& AuthHeaderRe() {
    static const std::regex re(R"((Authorization\s*:\s*)(Bearer|Basic)\s+[A-Za-z0-9._~+/=\-]+)",
                               std::regex::icase | std::regex::optimize);
    return re;
}
const std::regex& SecretParamRe() {
    static const std::regex re(
        R"(((?:api[_-]?key|access[_-]?token|client[_-]?secret|token|password|passwd|pwd|secret)\s*=\s*)([^&\s"']+))",
        std::regex::icase | std::regex::optimize);
    return re;
}
const std::regex& UserInfoRe() {
    static const std::regex re(R"(([a-zA-Z][a-zA-Z0-9+.\-]*://[^:/?#\s]+:)([^@/?#\s]+)(@))", std::regex::optimize);
    return re;
}
const std::regex& EmailRe() {
    static const std::regex re(R"([A-Za-z0-9._%+\-]+@[A-Za-z0-9.\-]+\.[A-Za-z]{2,})", std::regex::optimize);
    return re;
}
const std::regex& LongTokenRe() {
    static const std::regex re(R"([A-Za-z0-9+/=_\-]{40,})", std::regex::optimize);
    return re;
}
const std::regex& Sha1Re() {
    static const std::regex re(R"(^[0-9a-f]{40}$)", std::regex::optimize);
    return re;
}
const std::regex& UuidRe() {
    static const std::regex re(R"([0-9A-Fa-f]{8}-[0-9A-Fa-f]{4}-[0-9A-Fa-f]{4}-[0-9A-Fa-f]{4}-[0-9A-Fa-f]{12})",
                               std::regex::optimize);
    return re;
}
const std::regex& PrefixedTokenRe() {
    static const std::regex re(
        R"((^|[^A-Za-z0-9])(?:lin_api_|lin_oauth_|plane_api_|github_pat_|gh[pousr]_|sk-|ATATT)[A-Za-z0-9_=\-]{16,})",
        std::regex::optimize);
    return re;
}
const std::regex& ControlAndAnsiRe() {
    static const std::regex re(R"(\x1b\[[0-9;?]*[ -/]*[@-~]|\x1b\][^\x07\x1b]*(?:\x07|\x1b\\)?|[\x00-\x1f\x7f])",
                               std::regex::optimize);
    return re;
}

std::string RedactLongTokens(const std::string& in) {
    std::string out;
    auto it = std::sregex_iterator(in.begin(), in.end(), LongTokenRe());
    const auto end = std::sregex_iterator();
    std::size_t last = 0;
    for (; it != end; ++it) {
        const std::smatch& m = *it;
        const std::size_t pos = static_cast<std::size_t>(m.position(0));
        const std::string tok = m.str(0);
        out.append(in, last, pos - last);
        out.append((tok.size() == 40 && std::regex_match(tok, Sha1Re())) ? tok : std::string(kRedacted));
        last = pos + tok.size();
    }
    out.append(in, last, in.size() - last);
    return out;
}

std::string RedactLogLine(const std::string& line) {
    std::string s = std::regex_replace(line, ControlAndAnsiRe(), " ");
    s = std::regex_replace(s, AuthHeaderRe(), std::string("$1") + kRedacted);
    s = std::regex_replace(s, SecretParamRe(), std::string("$1") + kRedacted);
    s = std::regex_replace(s, UserInfoRe(), std::string("$1") + kRedacted + "$3");
    s = std::regex_replace(s, EmailRe(), "<redacted-email>");
    s = std::regex_replace(s, PrefixedTokenRe(), std::string("$1") + kRedacted);
    s = std::regex_replace(s, UuidRe(), kRedacted);
    return RedactLongTokens(s);
}

} // namespace oracle

// Pieces that steer generated lines into every branch of every pass: the shape keywords in mixed
// case, their near misses, the separators each run stops at, and the escape-sequence bytes.
const char* const kFragments[] = {
    "Authorization",
    "AUTHORIZATION:",
    "authorization :",
    "Bearer ",
    "bearer",
    "BASIC ",
    "Basicx",
    ": ",
    "api_key",
    "API-KEY",
    "apikey",
    "access_token",
    "Access-Token",
    "client_secret",
    "clientsecret",
    "token",
    "TOKEN",
    "password",
    "Passwd",
    "pwd",
    "secret",
    "secretkey",
    "=",
    " = ",
    "&",
    "\"",
    "'",
    "https://",
    "x+y.z-1://",
    "1http://",
    "://",
    "user",
    ":",
    "pa:ss",
    "@",
    "@@",
    "host",
    "/",
    "?",
    "#",
    "bob",
    "a.b",
    "example",
    ".com",
    ".c",
    ".co1",
    ".io.",
    "-",
    "_",
    "%",
    "+",
    ".",
    "0123abcd",
    "lin_api_",
    "lin_oauth_",
    "plane_api_",
    "ghp_",
    "github_pat_",
    "sk-",
    "ATATT",
    "-1234-",
    "5678",
    "ABCDEF",
    "9abc-def0-1234-5678-9abcdef01234",
    "deadbeef",
    "\\",
    "\\\"",
    "\":\"",
    "\\\":\\\"",
    "\":",
    "x-api-key: ",
    "token ",
    "::",
    "0123456789abcdef0123456789abcdef01234567",
    "0123456789ABCDEF0123456789ABCDEF01234567",
    "aaaaaaaaaaaaaaaaaaaa",
    "QUJDREVGR0hJSktMTU5PUFFSU1RVVldYWVo=",
    "~",
    " ",
    "  ",
    "\t",
    "\x1b",
    "\x1b[",
    "\x1b[31m",
    "\x1b[1;2?;3 !@",
    "\x1b]0;title\x07",
    "\x1b]8;;",
    "\x1b\\",
    "\x07",
    "\r",
    "\n",
    "\x7f",
    "\x01",
    "\xc3\xa9",
    "\xff",
    "[",
    "]",
    ";",
    "?",
    "x",
    "Z",
    "9",
};

std::string GenerateLine(std::mt19937& rng) {
    const std::size_t fragmentCount = sizeof(kFragments) / sizeof(kFragments[0]);
    const std::uint32_t pieces = 1 + rng() % 18;
    std::string line;
    for (std::uint32_t i = 0; i < pieces; ++i) {
        line += kFragments[rng() % fragmentCount];
    }
    return line;
}

// Whether a pass for named secrets can match in `line`.
bool NamesASecret(const std::string& line) {
    static const std::regex re(R"(authorization|key|token|password|passwd|pwd|secret)",
                               std::regex::icase | std::regex::optimize);
    return std::regex_search(line, re);
}

std::size_t CountOf(const std::string& text, const std::string& piece) {
    std::size_t count = 0;
    for (std::size_t at = text.find(piece); at != std::string::npos; at = text.find(piece, at + piece.size())) {
        ++count;
    }
    return count;
}

// Returns false (sample skipped) when the oracle's matcher refuses the input.
bool OracleRedact(const std::string& line, std::string& out) {
    try {
        out = oracle::RedactLogLine(line);
        return true;
    } catch (const std::regex_error&) {
        return false;
    }
}

} // namespace

TEST_CASE("RedactLogLine scans agree with the regex pipeline they replaced (differential)" *
          doctest::test_suite("[high-risk]")) {
    std::mt19937 rng(0x2304u);
    int compared = 0;
    for (int i = 0; i < 60000; ++i) {
        const std::string line = GenerateLine(rng);
        std::string expected;
        if (NamesASecret(line) || !OracleRedact(line, expected)) {
            continue;
        }
        ++compared;
        const std::string actual = RedactLogLine(line);
        if (actual != expected) {
            // One readable failure is enough; the line is shown escaped by doctest.
            CAPTURE(line);
            CHECK(actual == expected);
            break;
        }
    }
    CHECK(compared > 10000);
}

TEST_CASE("RedactLogLine never shows a piece of a named value that the regex pipeline hid (differential)" *
          doctest::test_suite("[high-risk]")) {
    std::mt19937 rng(0x2305u);
    const std::string piece = "Zq9";
    int compared = 0;
    for (int i = 0; i < 40000; ++i) {
        // Names, separators, quotes and the piece are drawn more often than from the common list.
        static const char* const kDense[] = {"token",
                                             "password",
                                             "api_key",
                                             "access-token",
                                             "secret",
                                             ":",
                                             "=",
                                             " ",
                                             " ",
                                             "\"",
                                             "'",
                                             "\\\"",
                                             "Zq9",
                                             "Zq9",
                                             "Zq9",
                                             "Bearer ",
                                             "&",
                                             "[",
                                             "https://",
                                             "Authorization:",
                                             "@",
                                             "{",
                                             "]",
                                             ",",
                                             "[x]",
                                             "{x}",
                                             "http://h.io:80",
                                             ";",
                                             "@"};
        std::string line;
        const std::uint32_t pieces = 2 + rng() % 12;
        for (std::uint32_t k = 0; k < pieces; ++k) {
            line += (rng() % 5 == 0) ? GenerateLine(rng).substr(0, 12) : kDense[rng() % 29];
        }
        std::string before;
        if (!OracleRedact(line, before)) {
            continue;
        }
        ++compared;
        const std::string after = RedactLogLine(line);
        const std::string again = RedactLogLine(after);
        if (CountOf(after, piece) > CountOf(before, piece) || CountOf(again, piece) > CountOf(after, piece)) {
            CAPTURE(line);
            CAPTURE(before);
            CAPTURE(again);
            CHECK(after == before);
            break;
        }
    }
    CHECK(compared > 30000);
}

TEST_CASE("RedactLogLine hides every part of a quoted named value" * doctest::test_suite("[high-risk]")) {
    std::mt19937 rng(0x2306u);
    static const char* const kBefore[] = {"",
                                          R"({"url":"https://h.io",)",
                                          R"({"url":"https://u:p@h.io/x",)",
                                          "{",
                                          "GET https://h.io ",
                                          R"({"user":"a@b.io","token":null,)",
                                          R"({"url":"http://h.io:80",)",
                                          R"({"url":"https://h.io","user":"bob",)",
                                          "url=https://h.io:80;",
                                          "url=https://h.io,"};
    static const char* const kName[] = {R"("password":)", R"("token": )",
                                        "secret=", "api_key := ", R"("client_secret" => )"};
    static const char* const kPart[] = {"Zq9", "@", " ", ":",      "https://", "[", "]",
                                        "}",   ",", "'", "token=", "Bearer ",  "&"};
    for (int i = 0; i < 20000; ++i) {
        std::string line = std::string(kBefore[rng() % 10]) + kName[rng() % 5] + '"';
        const std::uint32_t parts = 1 + rng() % 8;
        for (std::uint32_t k = 0; k < parts; ++k) {
            line += kPart[rng() % 13];
        }
        line += R"(Zq9","n":1})";
        const std::string actual = RedactLogLine(line);
        if (CountOf(actual, "Zq9") != 0) {
            CAPTURE(line);
            CHECK(actual == "");
            break;
        }
    }
}

TEST_CASE("RedactLogLine shows no part of a user's name after the name of a secret" *
          doctest::test_suite("[high-risk]")) {
    for (const char* label : {"token: ", "secret=", "password: Bearer ", "https://h.io:80;token="}) {
        for (const char* root : {R"(C:\Users\)", "/home/", "D:/Profiles/", R"(C:\Users\Ann Lee\b\home\)"}) {
            for (const char* name : {"annlee", "Ann Lee", "Ann Marie Lee", "Ann O'Lee", "Ann&Lee", "Ann & Lee"}) {
                const std::string line = std::string("x ") + label + root + name + "/AppData/f.txt next";
                CAPTURE(line);
                const std::string actual = RedactLogLine(line);
                for (const char* part : {"ann", "Ann", "Marie", "Lee"}) {
                    CHECK(CountOf(actual, part) == 0);
                }
                CHECK(CountOf(actual, " next") == 1);
            }
        }
    }
}

TEST_CASE("RedactLogLine pins the leftmost-match choices the scans reproduce") {
    // CSI and OSC sequences collapse to one space each; an unterminated CSI leaves its '['.
    CHECK(RedactLogLine("a\x1b[1;31mb") == "a b");
    CHECK(RedactLogLine("a\x1b]0;title\x07"
                        "b") == "a b");
    CHECK(RedactLogLine("a\x1b]0;t\x1b\\b") == "a b");
    CHECK(RedactLogLine("a\x1b[12") == "a [12");
    // The header name, scheme and spacing are case- and space-tolerant; the scheme is replaced.
    CHECK(RedactLogLine("authorization :  BEARER abc.def") == "authorization :  <redacted>");
    CHECK(RedactLogLine("Authorization: Bearerx abc") == "Authorization: <redacted>");
    // A parameter name may end a longer word; the value runs to '&', a quote or whitespace.
    CHECK(RedactLogLine("xtoken=abc&y=1") == "xtoken=<redacted>&y=1");
    CHECK(RedactLogLine("api-key = v1 next") == "api-key = <redacted> next");
    CHECK(RedactLogLine("secretkey=v") == "secretkey=v");
    // Userinfo: the scheme is the run before "://" from its first letter; the password may hold ':'.
    CHECK(RedactLogLine("1http://u:p:w@h") == "1http://u:<redacted>@h");
    CHECK(RedactLogLine("x://a b://c:d@e") == "x://a b://c:<redacted>@e");
    // Email: the domain match ends after the letters that follow its last usable dot.
    CHECK(RedactLogLine("mail a@b.co1 now") == "mail <redacted-email>1 now");
    CHECK(RedactLogLine("a@b.com.x1") == "<redacted-email>.x1");
    // UUID inside a longer hex run is found at the position where the dash layout fits.
    CHECK(RedactLogLine("ff01234567-89ab-cdef-0123-456789abcdef") == "ff<redacted>");
    // 40 lowercase hex = git SHA-1, kept; the same in uppercase or one longer is redacted.
    const std::string sha = "0123456789abcdef0123456789abcdef01234567";
    CHECK(RedactLogLine(sha) == sha);
    CHECK(RedactLogLine("0123456789ABCDEF0123456789ABCDEF01234567") == "<redacted>");
    CHECK(RedactLogLine(sha + "8") == "<redacted>");
}

TEST_CASE("RedactLogLine redacts the keys of the services the app signs in to, by prefix") {
    const std::string body = "abcd1234EFGH5678"; // 16 characters, the shortest that counts
    for (const char* prefix : {"lin_api_", "lin_oauth_", "plane_api_", "github_pat_", "ghp_", "gho_", "ghu_", "ghs_",
                               "ghr_", "sk-", "sk-ant-", "ATATT"}) {
        CAPTURE(prefix);
        CHECK(RedactLogLine(prefix + body) == "<redacted>");
        CHECK(RedactLogLine("key: \"" + (prefix + body) + "\", next") == "key: \"<redacted>\", next");
    }
    // Too short to be a key, inside a word, or not the prefix's own letter case.
    CHECK(RedactLogLine("sk-abcd1234EFGH567") == "sk-abcd1234EFGH567");
    CHECK(RedactLogLine("task-with-a-long-name-x") == "task-with-a-long-name-x");
    CHECK(RedactLogLine("LIN_API_abcd1234EFGH5678") == "LIN_API_abcd1234EFGH5678");
    CHECK(RedactLogLine("smatchet::sk-") == "smatchet::sk-");
}

namespace {

std::clock_t CostOfRepeated(const std::string& unit, std::size_t length) {
    std::string line;
    line.reserve(length + unit.size());
    while (line.size() < length) {
        line += unit;
    }
    const std::clock_t begin = std::clock();
    const std::string redacted = RedactLogLine(line);
    const std::clock_t cost = std::clock() - begin;
    CHECK_FALSE(redacted.empty());
    return cost;
}

// Eight times the text costs about eight times as much, or 64 times when a pass is quadratic. The limit lies well
// between the two; the added second keeps a slow or busy machine from failing a cheap line.
bool CostGrowsWithLength(const std::string& unit, std::size_t length) {
    const std::clock_t part = CostOfRepeated(unit, length / 8);
    return CostOfRepeated(unit, length) <= 30 * part + CLOCKS_PER_SEC;
}

} // namespace

TEST_CASE("RedactLogLine stays linear and does not throw on long unbroken tokens (#2304)" *
          doctest::test_suite("[high-risk]")) {
    // The quadratic shapes: a long token with no '@' (email), no "://" (userinfo). 256 KiB each —
    // far past the ~576 characters at which the MSVC 14.51 matcher threw, and long enough that a
    // quadratic scan would not finish in any test budget.
    const std::size_t kLen = 256 * 1024;
    SUBCASE("hex run is a long token") {
        std::string hex;
        hex.reserve(kLen);
        for (std::size_t i = 0; i < kLen; ++i) {
            hex += "0123456789abcdef"[i % 16];
        }
        CHECK(RedactLogLine("dump " + hex + " end") == "dump <redacted> end");
    }
    SUBCASE("base64-like run is a long token") {
        std::string b64;
        b64.reserve(kLen);
        for (std::size_t i = 0; i < kLen; ++i) {
            b64 += "ABCxyz019+/="[i % 12];
        }
        CHECK(RedactLogLine(b64) == "<redacted>");
    }
    SUBCASE("dotted name has only short runs and passes through") {
        std::string dotted;
        dotted.reserve(kLen);
        while (dotted.size() < kLen) {
            dotted += "module.";
        }
        CHECK(RedactLogLine(dotted) == dotted);
    }
    SUBCASE("percent-encoded run passes through") {
        std::string pct;
        pct.reserve(kLen);
        while (pct.size() < kLen) {
            pct += "%2F%3A";
        }
        CHECK(RedactLogLine(pct) == pct);
    }
    SUBCASE("repeated names, quotes and brackets") {
        for (const char* unit : {"token \"", "token:\"\\", "Authorization: Bearer \"", "token=[", "token   ",
                                 "token:token ", "token 0123456789abcdef0123456789abcdef01234567 "}) {
            CAPTURE(std::string(unit));
            CHECK(CostGrowsWithLength(unit, kLen));
        }
    }
    SUBCASE("repeated complete matches of every pass") {
        for (const char* unit :
             {"a://b:c@", "https://x:p@h ", "a://b:token=@", "http://h:1;token=", "http://h:1;token=p@ ",
              "\"http://h:1\",\"Authorization\":\"p@s\" ", "token:/home/a b", "token:/home/a b/ ", "token=x ",
              "a@b.cd ", "/home/ann/x ", "ghp_0123456789abcdef0123456789abcdef0123 ",
              "01234567-89ab-cdef-0123-456789abcdef "}) {
            CAPTURE(std::string(unit));
            CHECK(CostGrowsWithLength(unit, kLen));
        }
    }
    SUBCASE("a long local part still becomes one redacted email") {
        std::string local(kLen, 'a');
        CHECK(RedactLogLine(local + "@example.com") == "<redacted-email>");
    }
    SUBCASE("a long scheme-shaped run before a userinfo URL") {
        std::string scheme(kLen, 'h');
        CHECK(RedactLogLine(scheme + "://u:pw@h") == "<redacted>://u:<redacted>@h");
    }
}

TEST_CASE("RedactLogLine redacts a named value in every common spelling") {
    struct Row {
        const char* In;
        const char* Out;
    };
    const Row rows[] = {
        // Headers and "name: value".
        {"token: x1", "token: <redacted>"},
        {"x-api-key: short next", "x-api-key: <redacted> next"},
        {"X-Smatchet-Token:abc", "X-Smatchet-Token:<redacted>"},
        {"password : hunter2", "password : <redacted>"},
        {"token := x1 next", "token := <redacted> next"},
        {"'token' => 'x y'", "'token' => '<redacted>'"},
        {"x-relay-key: x1", "x-relay-key: <redacted>"},
        // An authentication scheme belongs to the value that follows it.
        {"x-auth-token: Bearer abc123 next", "x-auth-token: <redacted> next"},
        {R"(token: Basic "a b" next)", R"(token: <redacted>" next)"},
        {"token: Digest abc123 next", "token: <redacted> next"},
        {"x-auth-token: Token abc123 next", "x-auth-token: <redacted> next"},
        // A name inside a value labels a value of its own.
        {"password: token = x1", "password: token = <redacted>"},
        {"api_key:password= x1", "api_key:password= <redacted>"},
        {"secret=abtoken: x1", "secret=<redacted>token: <redacted>"},
        // An unquoted Authorization value has no safe end but the end of the line.
        {"Authorization: token abc123, next", "Authorization: <redacted>"},
        {"Authorization: abc123", "Authorization: <redacted>"},
        {R"(Authorization: Digest username="a", response="b")", "Authorization: <redacted>"},
        {"Authorization=Bearer x1", "Authorization=<redacted>"},
        {"Authorization: token= x1", "Authorization: <redacted>"},
        {R"({"Authorization":"Digest a=\"b\", c","n":1})", R"({"Authorization":"<redacted>","n":1})"},
        // Arrays and objects are hidden whole.
        {R"({"token":["a","b]c"],"n":1})", R"({"token":[<redacted>],"n":1})"},
        {R"({"token":{"value":"a","x":{}},"n":1})", R"({"token":{<redacted>},"n":1})"},
        {R"({"token":["a)", R"({"token":[<redacted>)"},
        {R"("{\"token\":{\"a\":\"b ] c\",\"d\":\"e\"},\"n\":1}")", R"("{\"token\":{<redacted>},\"n\":1}")"},
        // After a plain name a bracket can belong to the secret.
        {"token=[a b] next", "token=[<redacted>] next"},
        {"password=[x]hunter2", "password=<redacted>"},
        {"secret=[password=x]hunter2 next", "secret=<redacted> next"},
        // A host and a port before a named value with an '@' are no URL user and password.
        {"Endpoint=http://h.io:8080;Password=p@ssw0rd next", "Endpoint=http://h.io:<redacted> next"},
        {"proxy=http://h.io:3128&token=ab@cdef", "proxy=http://h.io:<redacted>"},
        {R"({"url":"http://localhost:8080","password":"p@ss word","n":1})",
         R"({"url":"http://localhost:<redacted>","n":1})"},
        {R"({"url":"https://h.io","x":1,"token":["p@ss","word"]})", R"({"url":"https://h.io","x":<redacted>]})"},
        {"https://h.io|password:p@ss next", "https://h.io|password:<redacted> next"},
        {"(https://h.io)password:p@ss next", "(https://h.io)password:<redacted> next"},
        {"http://h.io:80;Authorization=Basic@x y", "http://h.io:<redacted>"},
        {R"({"url":"https://h.io:80","Authorization":"Basic@x y","n":1})",
         R"({"url":"https://h.io:<redacted>","n":1})"},
        {"url=https://h.io,password:p@ss", "url=https://h.io,password:<redacted>"},
        {"https://u:password=p@ss/x", "https://u:<redacted>"},
        {"https://x-access-token:abc@h.io/p", "https://x-access-token:<redacted>@h.io/p"},
        // A path after the name of a secret: the user's name goes whole.
        {R"(cannot read token: C:\Users\Ann Lee\x.txt)", R"(cannot read token: <redacted>)"},
        {R"(cannot open secret: C:\Users\O'Brien\x.txt)", R"(cannot open secret: <redacted>)"},
        {R"(cannot read token: D:\Profiles\Ann Lee\AppData\x)", R"(cannot read token: <redacted>)"},
        {"token: D:/Profiles/Ann Lee/.config/x next", "token: <redacted> next"},
        {R"(token=/home/a&password="b c" next)", R"(token=<redacted>&password="<redacted>" next)"},
        {"token: /home/ann lee/x/home/bob ray/y next", "token: <redacted> next"},
        {"token: /home/ann lee next", "token: <redacted> lee next"}, // where the name ends is not known
        {"cannot read token: /home/ann lee/x", "cannot read token: <redacted>"},
        {"secret=[a b]hunter2 next", "secret=<redacted> next"},
        {"password=[}hunter2]", "password=<redacted>"},
        {"token=[]abc next", "token=<redacted> next"},
        {"password={a}b&c=1", "password=<redacted>&c=1"},
        {"password=<redacted>@hunter2", "password=<redacted>"},
        {"password:<redacted>hunter2 next", "password:<redacted> next"},
        // An address without a path ends at its quote.
        {R"({"url":"https://h.io","password":"p@ss word","n":1})",
         R"({"url":"https://h.io","password":"<redacted>","n":1})"},
        {R"({"url":"https://h.io","Authorization":"Basic@x y","n":1})",
         R"({"url":"https://h.io","Authorization":"<redacted>","n":1})"},
        {R"({"url":"https://h.io","token":["p@ss","word"]})", R"({"url":"https://h.io","token":[<redacted>]})"},
        {R"("{\"url\":\"https://h.io\",\"token\":\"p@ss word\"}")",
         R"("{\"url\":\"https://h.io\",\"token\":\"<redacted>\"}")"},
        // An address that is a secret's value itself.
        {"token=https://x-access-token:abc@h.io/hook/d next", "token=<redacted>access-token:<redacted> next"},
        // The rest of an address stays readable.
        {"https://x-access-token:abc@h.io/o/r.git", "https://x-access-token:<redacted>@h.io/o/r.git"},
        // JSON, also inside a JSON string.
        {R"({"password":"a://b:token=x@\"c d","n":1})", R"({"password":"<redacted>","n":1})"},
        {R"(say \"token=abc\" next)", R"(say \"token=<redacted>\" next)"},
        {R"("{\"a\":\"say \\\"token=abc\\\" next\"}")", R"("{\"a\":\"say \\\"token=<redacted>\\\" next\"}")"},
        {R"({"cmd":"login password=abc\\","n":1})", R"({"cmd":"login password=<redacted>","n":1})"},
        {R"({"cmd":"login password=\\\\\\","n":1})", R"({"cmd":"login password=<redacted>","n":1})"},
        {R"({"password":"x","user":"bob"})", R"({"password":"<redacted>","user":"bob"})"},
        {R"({"password" : "two words & more"})", R"({"password" : "<redacted>"})"},
        {R"({"client_secret":"a\"b","n":1})", R"({"client_secret":"<redacted>","n":1})"},
        {R"({"password":"a\\","user":"bob"})", R"({"password":"<redacted>","user":"bob"})"},
        {R"("{\"token\":\"x\\\"y\",\"n\":1}")", R"("{\"token\":\"<redacted>\",\"n\":1}")"},
        {R"("{\"token\":\"x y\",\"n\":1}")", R"("{\"token\":\"<redacted>\",\"n\":1}")"},
        {R"({"Authorization":"Bearer x","n":1})", R"({"Authorization":"<redacted>","n":1})"},
        {"{'api_key': 'v w'}", "{'api_key': '<redacted>'}"},
        {R"(password="two words" next)", R"(password="<redacted>" next)"},
        // Cut off before the closing quote: nothing after it is shown.
        {R"({"password":"two wor)", R"({"password":"<redacted>)"},
        // Forty lowercase hex digits are a commit unless they are named as a secret.
        {"commit 0123456789abcdef0123456789abcdef01234567", "commit 0123456789abcdef0123456789abcdef01234567"},
        {"token 0123456789abcdef0123456789abcdef01234567", "token <redacted>"},
        {"authorization 0123456789abcdef0123456789abcdef01234567", "authorization <redacted>"},
        {"api_key  0123456789abcdef0123456789abcdef01234567", "api_key  <redacted>"},
    };
    for (const Row& row : rows) {
        CAPTURE(row.In);
        const std::string once = RedactLogLine(row.In);
        CHECK(once == row.Out);
        CHECK(RedactLogLine(once) == once); // a line that is redacted again does not change
    }
}

TEST_CASE("RedactLogLine keeps text that only looks like a named value") {
    for (const char* line : {"CancelToken::Check done", "tokens: 5", "secretary: Ann", R"("password":"")",
                             "token:", "Authorization::Check done", R"("token":[])", R"(\"token\":\"\")",
                             "token (3) expired", "Authorization:"}) {
        CAPTURE(line);
        CHECK(RedactLogLine(line) == line);
    }
}
