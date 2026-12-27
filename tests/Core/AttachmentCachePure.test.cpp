// AttachmentCachePure — the rules behind the attachment disk cache (offline-first S13): the entry key, the
// file-name sanitizer (a hostile attachment name can never escape its entry directory or collide with a
// Windows device), the LRU eviction choice with its grace window, and the entry.json codec.

#include "AttachmentCachePure.h"

#include <doctest/doctest.h>

#include <string>
#include <vector>

using smatchet::attachments::CacheEntryInfo;
using smatchet::attachments::EntryFileInfo;
using smatchet::attachments::EntryKeyFor;
using smatchet::attachments::EntryKeyForUrl;
using smatchet::attachments::EntryMeta;
using smatchet::attachments::IsEntryKey;
using smatchet::attachments::kMaxFileNameBytes;
using smatchet::attachments::ParseEntryMeta;
using smatchet::attachments::SanitizeFileName;
using smatchet::attachments::SelectEvictions;
using smatchet::attachments::SelectStaleEntryFiles;
using smatchet::attachments::SerializeEntryMeta;
using smatchet::attachments::StoredFileName;

namespace {

CacheEntryInfo Entry(const std::string& key, std::uint64_t size, std::int64_t lastUsed, bool complete = true) {
    CacheEntryInfo e;
    e.Key = key;
    e.SizeBytes = size;
    e.LastUsedEpochSec = lastUsed;
    e.Complete = complete;
    return e;
}

} // namespace

TEST_SUITE("AttachmentCachePure") {

    TEST_CASE("entry keys are one 64-hex directory per URL") {
        const std::string a = EntryKeyForUrl("https://site.atlassian.net/rest/api/3/attachment/content/1");
        const std::string b = EntryKeyForUrl("https://site.atlassian.net/rest/api/3/attachment/content/2");
        CHECK(IsEntryKey(a));
        CHECK(IsEntryKey(b));
        CHECK(a != b);
        CHECK(a == EntryKeyForUrl("https://site.atlassian.net/rest/api/3/attachment/content/1"));
        CHECK_FALSE(IsEntryKey("notes"));
        CHECK_FALSE(IsEntryKey(a.substr(1)));
        std::string upper = a;
        upper[0] = 'A';
        CHECK_FALSE(IsEntryKey(upper));
    }

    TEST_CASE("the sanitizer keeps a hostile name inside one path component") {
        CHECK(SanitizeFileName("report.pdf") == "report.pdf");
        CHECK(SanitizeFileName("../../etc/passwd") == "_.._etc_passwd");
        CHECK(SanitizeFileName("..\\..\\boot.ini") == "_.._boot.ini");
        CHECK(SanitizeFileName("a:b*c?d\"e<f>g|h") == "a_b_c_d_e_f_g_h");
        CHECK(SanitizeFileName("tab\there\nnew\x7F") == "tabherenew");
        CHECK(SanitizeFileName("  .hidden.txt. ") == "hidden.txt");
        CHECK(SanitizeFileName("..") == "attachment");
        CHECK(SanitizeFileName("") == "attachment");
        CHECK(SanitizeFileName(" . ") == "attachment");
    }

    TEST_CASE("text-direction controls are dropped, so a name is stored in the order it reads") {
        // U+202E (right-to-left override): a file manager would show `invoice<RLO>fdp.exe` as
        // `invoiceexe.pdf`. Without the control the real extension is plain to see.
        CHECK(SanitizeFileName("invoice\xE2\x80\xAE"
                               "fdp.exe") == "invoicefdp.exe");
        // Every control in the three ranges: U+200E/F, U+202A..E, U+2066..9.
        CHECK(SanitizeFileName("a\xE2\x80\x8E\xE2\x80\x8F"
                               "b\xE2\x80\xAA\xE2\x80\xAB\xE2\x80\xAC\xE2\x80\xAD"
                               "c\xE2\x81\xA6\xE2\x81\xA7\xE2\x81\xA8\xE2\x81\xA9"
                               "d.txt") == "abcd.txt");
        // Neighbours stay: U+202F (narrow no-break space, in macOS screenshot names), U+2065, U+206A.
        CHECK(SanitizeFileName("9.41\xE2\x80\xAF"
                               "AM.png") == "9.41\xE2\x80\xAF"
                                            "AM.png");
        CHECK(SanitizeFileName("a\xE2\x81\xA5"
                               "b\xE2\x81\xAA"
                               "c") == "a\xE2\x81\xA5"
                                       "b\xE2\x81\xAA"
                                       "c");
        // Ordinary multi-byte text is untouched, and a truncated sequence at the end is not misread.
        CHECK(SanitizeFileName("r\xC3\xA9sum\xC3\xA9.pdf") == "r\xC3\xA9sum\xC3\xA9.pdf");
        CHECK(SanitizeFileName("a\xE2\x80") == "a\xE2\x80");
        // Still idempotent.
        const std::string once = SanitizeFileName("x\xE2\x80\xAE\xE2\x80\xAEy.png");
        CHECK(SanitizeFileName(once) == once);
    }

    TEST_CASE("Windows device names get a prefix, lookalikes do not") {
        CHECK(SanitizeFileName("CON") == "_CON");
        CHECK(SanitizeFileName("con.txt") == "_con.txt");
        CHECK(SanitizeFileName("nul .log") == "_nul .log");
        CHECK(SanitizeFileName("COM1.log") == "_COM1.log");
        CHECK(SanitizeFileName("lpt9") == "_lpt9");
        CHECK(SanitizeFileName("conout$.txt") == "_conout$.txt");
        CHECK(SanitizeFileName("console.txt") == "console.txt");
        CHECK(SanitizeFileName("com10.txt") == "com10.txt");
        CHECK(SanitizeFileName("COM0") == "COM0");
    }

    TEST_CASE("a long name is shortened on a UTF-8 boundary and keeps its extension") {
        const std::string longName = std::string(300, 'a') + ".pdf";
        const std::string shortened = SanitizeFileName(longName);
        CHECK(shortened.size() == kMaxFileNameBytes);
        CHECK(shortened.substr(shortened.size() - 4) == ".pdf");

        std::string accents;
        for (int i = 0; i < 100; ++i) {
            accents += "\xC3\xA9"; // é: two bytes each
        }
        const std::string cut = SanitizeFileName(accents);
        CHECK(cut.size() <= kMaxFileNameBytes);
        CHECK(cut.size() % 2 == 0); // never half a character
        CHECK(static_cast<unsigned char>(cut.back()) == 0xA9u);
    }

    TEST_CASE("sanitizing is idempotent, so entry.json's check accepts every stored name") {
        const std::vector<std::string> inputs = {
            "report.pdf", "../x", "CON", std::string(300, 'b'), " .a. ", "nul.txt", std::string(250, 'c') + ".jpeg",
            "tab\tname"};
        for (const std::string& in : inputs) {
            const std::string once = SanitizeFileName(in);
            CHECK(SanitizeFileName(once) == once);
            const std::string stored = StoredFileName(in, ".png");
            CHECK(SanitizeFileName(stored) == stored);
            CHECK(stored.size() <= kMaxFileNameBytes);
        }
    }

    TEST_CASE("the stored name gains the MIME extension only when it has none") {
        CHECK(StoredFileName("screenshot", ".png") == "screenshot.png");
        CHECK(StoredFileName("screenshot.jpg", ".png") == "screenshot.jpg");
        CHECK(StoredFileName("", ".pdf") == "attachment.pdf");
        CHECK(StoredFileName("blob", "/evil") == "blob");  // not an extension: not appended
        CHECK(StoredFileName("blob", ".exe..") == "blob"); // not a plain extension
        const std::string stored = StoredFileName(std::string(200, 'z'), ".png");
        CHECK(stored.size() == kMaxFileNameBytes);
        CHECK(stored.substr(stored.size() - 4) == ".png");
    }

    TEST_CASE("under the cap nothing is evicted") {
        const std::vector<std::string> evict =
            SelectEvictions({Entry("a", 10, 100), Entry("b", 10, 200)}, 20, 10000, 600);
        CHECK(evict.empty());
    }

    TEST_CASE("over the cap the least recently used entries go first, until it fits") {
        const std::vector<std::string> evict =
            SelectEvictions({Entry("new", 10, 9000), Entry("old", 10, 1000), Entry("mid", 10, 5000)}, 15, 100000, 600);
        REQUIRE(evict.size() == 2u);
        CHECK(evict[0] == "old");
        CHECK(evict[1] == "mid");
    }

    TEST_CASE("an entry used within the grace window is never evicted, even over the cap") {
        const std::int64_t now = 100000;
        const std::vector<std::string> evict =
            SelectEvictions({Entry("old", 10, 1000), Entry("shown", 10, now - 60)}, 5, now, 600);
        REQUIRE(evict.size() == 1u);
        CHECK(evict[0] == "old");
    }

    TEST_CASE("an interrupted download is removed once its grace window passes, cap or not") {
        const std::int64_t now = 100000;
        const std::vector<std::string> evict = SelectEvictions(
            {Entry("stale-part", 3, 1000, false), Entry("fresh-part", 3, now - 10, false), Entry("ok", 3, 2000)}, 1000,
            now, 600);
        REQUIRE(evict.size() == 1u);
        CHECK(evict[0] == "stale-part");
    }

    TEST_CASE("ties in last use evict in key order, so the choice is deterministic") {
        const std::vector<std::string> evict =
            SelectEvictions({Entry("b", 10, 100), Entry("a", 10, 100), Entry("c", 10, 100)}, 10, 100000, 0);
        REQUIRE(evict.size() == 2u);
        CHECK(evict[0] == "a");
        CHECK(evict[1] == "b");
    }

    TEST_CASE("entry metadata round-trips") {
        EntryMeta meta;
        meta.Url = "https://site.atlassian.net/rest/api/3/attachment/content/10001";
        meta.Mime = "image/png";
        meta.FileName = "diagram.png";
        EntryMeta back;
        REQUIRE(ParseEntryMeta(SerializeEntryMeta(meta), back));
        CHECK(back.Url == meta.Url);
        CHECK(back.Mime == meta.Mime);
        CHECK(back.FileName == meta.FileName);
    }

    TEST_CASE("tampered or malformed metadata is rejected") {
        EntryMeta out;
        CHECK_FALSE(ParseEntryMeta("not json", out));
        CHECK_FALSE(ParseEntryMeta("[1,2]", out));
        CHECK_FALSE(ParseEntryMeta(R"({"file":"a.png"})", out));
        CHECK_FALSE(ParseEntryMeta(R"({"url":"","file":"a.png"})", out));
        CHECK_FALSE(ParseEntryMeta(R"({"url":"https://x","file":"../../outside.png"})", out));
        CHECK_FALSE(ParseEntryMeta(R"({"url":"https://x","file":"a/b.png"})", out));
        CHECK_FALSE(ParseEntryMeta(R"({"url":"https://x","file":"CON"})", out));
        CHECK_FALSE(ParseEntryMeta(R"({"url":7,"file":"a.png"})", out));
        REQUIRE(ParseEntryMeta(R"({"url":"https://x","file":"a.png"})", out));
        CHECK(out.Mime.empty()); // optional: the caller falls back to application/octet-stream
    }

    TEST_CASE("an entry whose file is entry.json itself is not a hit (#3013)") {
        EntryMeta meta;
        meta.Url = "https://x/1";
        meta.FileName = "entry.json";
        EntryMeta read;
        CHECK_FALSE(ParseEntryMeta(SerializeEntryMeta(meta), read));
        meta.FileName = "Entry.JSON";
        CHECK_FALSE(ParseEntryMeta(SerializeEntryMeta(meta), read));
        meta.FileName = "_entry.json";
        CHECK(ParseEntryMeta(SerializeEntryMeta(meta), read));
    }

    TEST_CASE("metadata that is not valid UTF-8 is never stored altered") {
        EntryMeta meta;
        meta.Url = std::string("https://x/\xFF\xFE", 12);
        meta.FileName = "a.png";
        CHECK(SerializeEntryMeta(meta).empty());
    }

    TEST_CASE("stale entry files are exactly the old temp siblings of another file in the entry") {
        const std::int64_t now = 10000;
        const std::int64_t grace = 600;
        const std::vector<EntryFileInfo> files = {
            {"spec.pdf", now - 5000},
            {"entry.json", now - 5000},
            {"spec.pdf.part-12-3", now - 5000},  // old temp of the data file: stale
            {"entry.json.part-12-4", now - 700}, // old temp of the metadata: stale
            {"spec.pdf.part-12-5", now - 100},   // young: a writer may still be producing it
            {"spec.part-2.pdf", now - 5000},     // a different file that merely looks similar
            {"spec.pdf.part-2", now - 5000},     // no counter
            {"orphan.bin.part-1-1", now - 5000}, // temp whose base is not in the entry: left to eviction
        };
        const std::vector<std::string> stale = SelectStaleEntryFiles(files, "spec.pdf", now, grace);
        CHECK(stale == std::vector<std::string>{"entry.json.part-12-4", "spec.pdf.part-12-3"});
    }

    TEST_CASE("the grace boundary is inclusive of the age and nothing is stale in an empty entry") {
        const std::vector<EntryFileInfo> files = {{"a", 0}, {"a.part-1-1", 400}};
        CHECK(SelectStaleEntryFiles(files, "a", 1000, 600) == std::vector<std::string>{"a.part-1-1"}); // age 600 >= 600
        CHECK(SelectStaleEntryFiles(files, "a", 999, 600).empty());                                    // age 599
        CHECK(SelectStaleEntryFiles(std::vector<EntryFileInfo>(), "", 1000, 600).empty());
    }

    TEST_CASE("a temp of a temp is stale only through its own base") {
        const std::vector<EntryFileInfo> files = {{"a", 0}, {"a.part-1-1", 0}, {"a.part-1-1.part-2-2", 0}};
        CHECK(SelectStaleEntryFiles(files, "a", 1000, 10) ==
              std::vector<std::string>{"a.part-1-1", "a.part-1-1.part-2-2"});
    }

    TEST_CASE("the entry's own files are never stale, even when the tracker named the attachment like a temp") {
        // StoredFileName keeps a remote name such as "entry.json.part-1-2" unchanged, and every entry has an
        // entry.json, so shape alone would sweep the live data file.
        const std::string hostile = StoredFileName("entry.json.part-1-2", ".bin");
        CHECK(hostile == "entry.json.part-1-2");
        const std::vector<EntryFileInfo> files = {{"entry.json", 0}, {hostile, 0}, {"entry.json.part-9-9", 0}};
        const std::vector<std::string> stale = SelectStaleEntryFiles(files, hostile, 10000, 600);
        CHECK(stale == std::vector<std::string>{"entry.json.part-9-9"});
        // entry.json itself is protected too (an attachment named so that it is its own temp's base).
        const std::vector<EntryFileInfo> onlyMeta = {{"entry.json", 0}};
        CHECK(SelectStaleEntryFiles(onlyMeta, "entry.json", 10000, 600).empty());
    }

    TEST_CASE("EntryKeyFor: empty namespace is the legacy key, a namespace gives a different 64-hex key") {
        const std::string url = "https://site.atlassian.net/rest/api/3/attachment/content/1";
        CHECK(EntryKeyFor("", url) == EntryKeyForUrl(url));
        const std::string a = EntryKeyFor("Jira@site.atlassian.net#aaaaaaaaaaaa", url);
        const std::string b = EntryKeyFor("Jira@site.atlassian.net#bbbbbbbbbbbb", url);
        CHECK(IsEntryKey(a));
        CHECK(a != b);                   // two accounts on one site never share an entry
        CHECK(a != EntryKeyForUrl(url)); // an older build's entry is never a namespaced hit
        CHECK(a == EntryKeyFor("Jira@site.atlassian.net#aaaaaaaaaaaa", url)); // stable
        CHECK(a != EntryKeyFor("Jira@site.atlassian.net#aaaaaaaaaaaa", url + "2"));
    }

    TEST_CASE("EntryKeyFor: the separator keeps (ns, url) pairs distinct") {
        // Without a separator "ab"+"c" and "a"+"bc" would hash alike.
        CHECK(EntryKeyFor("ab", "c") != EntryKeyFor("a", "bc"));
    }

    TEST_CASE("entry.json carries the namespace, and omits it when empty") {
        EntryMeta meta;
        meta.Url = "https://x/1";
        meta.Mime = "image/png";
        meta.FileName = "a.png";
        const std::string plain = SerializeEntryMeta(meta);
        CHECK(plain.find("\"ns\"") == std::string::npos); // byte-identical to what older builds wrote
        meta.Namespace = "Jira@x#abc";
        const std::string namespaced = SerializeEntryMeta(meta);
        CHECK(namespaced.find("\"ns\"") != std::string::npos);
        EntryMeta back;
        REQUIRE(ParseEntryMeta(namespaced, back));
        CHECK(back.Namespace == "Jira@x#abc");
        REQUIRE(ParseEntryMeta(plain, back));
        CHECK(back.Namespace.empty());
        // A non-string "ns" is ignored (read as no namespace), never a crash.
        REQUIRE(ParseEntryMeta(R"({"url":"https://x/1","file":"a.png","ns":42})", back));
        CHECK(back.Namespace.empty());
    }
}
