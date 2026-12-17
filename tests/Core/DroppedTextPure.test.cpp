// Bucket-A coverage of the pure drop helpers (DroppedTextPure.h). Every input here stands for bytes another
// process dropped on the window, so each case pins one rule: the drop kind, the drop effect (never move), the
// bounded UTF-16 decode and its caps, and the split of a dropped entry list into paths and link text.

#include "DroppedTextPure.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <cstdint>
#include <initializer_list>
#include <string>
#include <vector>

namespace dt = smatchet::droptext;
using dt::DropKind;

namespace {

std::vector<unsigned char> Utf16Le(const std::vector<std::uint16_t>& units) {
    std::vector<unsigned char> out;
    out.reserve(units.size() * 2u);
    for (const std::uint16_t u : units) {
        out.push_back(static_cast<unsigned char>(u & 0xFFu));
        out.push_back(static_cast<unsigned char>(u >> 8u));
    }
    return out;
}

std::vector<std::uint16_t> Units(const char* ascii) {
    std::vector<std::uint16_t> out;
    for (const char* p = ascii; *p != '\0'; ++p) {
        out.push_back(static_cast<std::uint16_t>(static_cast<unsigned char>(*p)));
    }
    return out;
}

bool Decode(const std::vector<unsigned char>& block, std::string& out, bool& truncated) {
    return dt::DecodeUtf16TextBlock(block.data(), block.size(), out, truncated);
}

std::vector<std::string> Entries(std::initializer_list<const char*> list) {
    std::vector<std::string> out;
    for (const char* e : list) {
        out.emplace_back(e);
    }
    return out;
}

} // namespace

TEST_SUITE("DroppedTextPure") {

    TEST_CASE("ChooseDropKind — a file list wins, any text form makes a text drop") {
        CHECK(dt::ChooseDropKind(false, false, false) == DropKind::None);
        CHECK(dt::ChooseDropKind(false, false, true) == DropKind::Text);
        CHECK(dt::ChooseDropKind(false, true, false) == DropKind::Text);
        CHECK(dt::ChooseDropKind(false, true, true) == DropKind::Text);
        CHECK(dt::ChooseDropKind(true, false, false) == DropKind::Files);
        CHECK(dt::ChooseDropKind(true, false, true) == DropKind::Files);
        CHECK(dt::ChooseDropKind(true, true, false) == DropKind::Files);
        CHECK(dt::ChooseDropKind(true, true, true) == DropKind::Files);
    }

    TEST_CASE("ChooseDropEffect — copy first, link for text only, never move") {
        CHECK(dt::ChooseDropEffect(dt::kEffectMove, DropKind::Files) == 0u);
        CHECK(dt::ChooseDropEffect(dt::kEffectMove, DropKind::Text) == 0u);
        CHECK(dt::ChooseDropEffect(dt::kEffectCopy | dt::kEffectMove, DropKind::Files) == dt::kEffectCopy);
        CHECK(dt::ChooseDropEffect(dt::kEffectCopy | dt::kEffectMove, DropKind::Text) == dt::kEffectCopy);
        CHECK(dt::ChooseDropEffect(dt::kEffectLink, DropKind::Text) == dt::kEffectLink);
        CHECK(dt::ChooseDropEffect(dt::kEffectLink, DropKind::Files) == 0u);
        CHECK(dt::ChooseDropEffect(dt::kEffectCopy | dt::kEffectLink, DropKind::Text) == dt::kEffectCopy);
        CHECK(dt::ChooseDropEffect(dt::kEffectCopy, DropKind::None) == 0u);
        const DropKind kinds[] = {DropKind::None, DropKind::Files, DropKind::Text};
        for (std::uint32_t mask = 0; mask < 8u; ++mask) {
            for (const DropKind kind : kinds) {
                CAPTURE(mask);
                CHECK(dt::ChooseDropEffect(mask, kind) != dt::kEffectMove);
                CHECK((dt::ChooseDropEffect(mask, kind) & ~mask) == 0u);
            }
        }
    }

    TEST_CASE("ChooseTextFormat — the URL form wins, then Unicode text, else none") {
        CHECK(dt::ChooseTextFormat(false, false) == dt::TextFormat::None);
        CHECK(dt::ChooseTextFormat(false, true) == dt::TextFormat::UnicodeText);
        CHECK(dt::ChooseTextFormat(true, false) == dt::TextFormat::UrlW);
        CHECK(dt::ChooseTextFormat(true, true) == dt::TextFormat::UrlW);
    }

    TEST_CASE("DecideHover — files and no kind reproduce the file hover, text never touches the file seam") {
        using dt::FileSeamCall;
        // Files: copy allowed -> copy and a hover point; anything else -> none and a leave.
        CHECK(dt::DecideHover(DropKind::Files, dt::kEffectCopy, true).Effect == dt::kEffectCopy);
        CHECK(dt::DecideHover(DropKind::Files, dt::kEffectCopy, true).Seam == FileSeamCall::Over);
        CHECK(dt::DecideHover(DropKind::Files, dt::kEffectCopy | dt::kEffectMove | dt::kEffectLink, false).Effect ==
              dt::kEffectCopy);
        CHECK(dt::DecideHover(DropKind::Files, dt::kEffectLink, true).Effect == 0u);
        CHECK(dt::DecideHover(DropKind::Files, dt::kEffectLink, true).Seam == FileSeamCall::Leave);
        CHECK(dt::DecideHover(DropKind::Files, dt::kEffectMove, true).Effect == 0u);
        CHECK(dt::DecideHover(DropKind::Files, dt::kEffectMove, true).Seam == FileSeamCall::Leave);
        CHECK(dt::DecideHover(DropKind::Files, 0u, true).Seam == FileSeamCall::Leave);
        // No kind: none and a leave, whatever the mask or the text slot says.
        for (std::uint32_t mask = 0; mask < 8u; ++mask) {
            CAPTURE(mask);
            CHECK(dt::DecideHover(DropKind::None, mask, true).Effect == 0u);
            CHECK(dt::DecideHover(DropKind::None, mask, true).Seam == FileSeamCall::Leave);
            CHECK(dt::DecideHover(DropKind::None, mask, false).Seam == FileSeamCall::Leave);
        }
        // Text while the slot can take it: copy, else link, else none; never a seam call.
        CHECK(dt::DecideHover(DropKind::Text, dt::kEffectCopy, true).Effect == dt::kEffectCopy);
        CHECK(dt::DecideHover(DropKind::Text, dt::kEffectCopy | dt::kEffectLink, true).Effect == dt::kEffectCopy);
        CHECK(dt::DecideHover(DropKind::Text, dt::kEffectLink, true).Effect == dt::kEffectLink);
        CHECK(dt::DecideHover(DropKind::Text, dt::kEffectMove, true).Effect == 0u);
        CHECK(dt::DecideHover(DropKind::Text, 0u, true).Effect == 0u);
        // Text while the slot cannot take it: none.
        for (std::uint32_t mask = 0; mask < 8u; ++mask) {
            CAPTURE(mask);
            CHECK(dt::DecideHover(DropKind::Text, mask, false).Effect == 0u);
        }
        for (std::uint32_t mask = 0; mask < 8u; ++mask) {
            for (const bool acceptable : {false, true}) {
                CAPTURE(mask);
                CAPTURE(acceptable);
                CHECK(dt::DecideHover(DropKind::Text, mask, acceptable).Seam == FileSeamCall::None);
                CHECK(dt::DecideHover(DropKind::Text, mask, acceptable).Effect != dt::kEffectMove);
            }
        }
    }

    TEST_CASE("DecideDrop — what is read is decided before any byte is read") {
        using dt::DropRead;
        using dt::FileSeamCall;
        // Files: read only when copy is offered, answer copy, end with a leave (also when nothing is read).
        const dt::DropDecision filesCopy = dt::DecideDrop(DropKind::Files, dt::kEffectCopy | dt::kEffectMove, true);
        CHECK(filesCopy.Read == DropRead::Files);
        CHECK(filesCopy.Effect == dt::kEffectCopy);
        CHECK(filesCopy.SeamAfter == FileSeamCall::Leave);
        for (const std::uint32_t mask : {0u, dt::kEffectLink, dt::kEffectMove, dt::kEffectLink | dt::kEffectMove}) {
            CAPTURE(mask);
            const dt::DropDecision d = dt::DecideDrop(DropKind::Files, mask, true);
            CHECK(d.Read == DropRead::None);
            CHECK(d.Effect == 0u);
            CHECK(d.SeamAfter == FileSeamCall::Leave);
        }
        // No kind: nothing is read, none is answered, a leave ends it.
        for (std::uint32_t mask = 0; mask < 8u; ++mask) {
            CAPTURE(mask);
            const dt::DropDecision d = dt::DecideDrop(DropKind::None, mask, true);
            CHECK(d.Read == DropRead::None);
            CHECK(d.Effect == 0u);
            CHECK(d.SeamAfter == FileSeamCall::Leave);
        }
        // Text: read only while the slot can take it and copy or link is offered; no seam call.
        const dt::DropDecision textCopy = dt::DecideDrop(DropKind::Text, dt::kEffectCopy | dt::kEffectMove, true);
        CHECK(textCopy.Read == DropRead::Text);
        CHECK(textCopy.Effect == dt::kEffectCopy);
        CHECK(textCopy.SeamAfter == FileSeamCall::None);
        const dt::DropDecision textLink = dt::DecideDrop(DropKind::Text, dt::kEffectLink | dt::kEffectMove, true);
        CHECK(textLink.Read == DropRead::Text);
        CHECK(textLink.Effect == dt::kEffectLink);
        for (const std::uint32_t mask : {0u, dt::kEffectMove}) {
            CAPTURE(mask);
            const dt::DropDecision d = dt::DecideDrop(DropKind::Text, mask, true);
            CHECK(d.Read == DropRead::None);
            CHECK(d.Effect == 0u);
            CHECK(d.SeamAfter == FileSeamCall::None);
        }
        for (std::uint32_t mask = 0; mask < 8u; ++mask) {
            CAPTURE(mask);
            const dt::DropDecision d = dt::DecideDrop(DropKind::Text, mask, false);
            CHECK(d.Read == DropRead::None);
            CHECK(d.Effect == 0u);
            CHECK(d.SeamAfter == FileSeamCall::None);
        }
        // Whatever is decided, the effect is never move and never outside what the source offered.
        const DropKind kinds[] = {DropKind::None, DropKind::Files, DropKind::Text};
        for (const DropKind kind : kinds) {
            for (std::uint32_t mask = 0; mask < 8u; ++mask) {
                for (const bool acceptable : {false, true}) {
                    CAPTURE(mask);
                    CAPTURE(acceptable);
                    const dt::DropDecision d = dt::DecideDrop(kind, mask, acceptable);
                    CHECK(d.Effect != dt::kEffectMove);
                    CHECK((d.Effect & ~mask) == 0u);
                    CHECK((d.Read == DropRead::None) == (d.Effect == 0u));
                }
            }
        }
    }

    TEST_CASE("DecideHover and DecideDrop — every kind, mask and text flag against an independent oracle") {
        using dt::DropRead;
        using dt::FileSeamCall;
        const DropKind kinds[] = {DropKind::None, DropKind::Files, DropKind::Text};
        for (const DropKind kind : kinds) {
            for (std::uint32_t mask = 0; mask < 8u; ++mask) {
                for (const bool acceptable : {false, true}) {
                    CAPTURE(static_cast<int>(kind));
                    CAPTURE(mask);
                    CAPTURE(acceptable);
                    const bool copy = (mask & dt::kEffectCopy) != 0u;
                    const bool link = (mask & dt::kEffectLink) != 0u;

                    std::uint32_t hoverEffect = 0u;
                    FileSeamCall hoverSeam = FileSeamCall::Leave;
                    std::uint32_t dropEffect = 0u;
                    DropRead dropRead = DropRead::None;
                    FileSeamCall dropAfter = FileSeamCall::Leave;
                    if (kind == DropKind::Files) {
                        // The file path ignores the text flag entirely: copy offered -> copy, a hover point, a read.
                        hoverEffect = copy ? dt::kEffectCopy : 0u;
                        hoverSeam = copy ? FileSeamCall::Over : FileSeamCall::Leave;
                        dropEffect = hoverEffect;
                        dropRead = copy ? DropRead::Files : DropRead::None;
                    } else if (kind == DropKind::Text) {
                        // Text needs the flag and copy or link; it never calls into the file seam.
                        hoverEffect = !acceptable ? 0u : (copy ? dt::kEffectCopy : (link ? dt::kEffectLink : 0u));
                        hoverSeam = FileSeamCall::None;
                        dropEffect = hoverEffect;
                        dropRead = hoverEffect != 0u ? DropRead::Text : DropRead::None;
                        dropAfter = FileSeamCall::None;
                    }
                    const dt::HoverDecision hover = dt::DecideHover(kind, mask, acceptable);
                    CHECK(hover.Effect == hoverEffect);
                    CHECK(hover.Seam == hoverSeam);
                    const dt::DropDecision drop = dt::DecideDrop(kind, mask, acceptable);
                    CHECK(drop.Effect == dropEffect);
                    CHECK(drop.Read == dropRead);
                    CHECK(drop.SeamAfter == dropAfter);
                }
            }
        }
    }

    TEST_CASE("DecodeUtf16TextBlock — terminator, no terminator, odd and tiny sizes") {
        std::string out;
        bool truncated = true;
        std::vector<std::uint16_t> units = Units("hi");
        units.push_back(0u);
        units.push_back(static_cast<std::uint16_t>('x'));
        CHECK(Decode(Utf16Le(units), out, truncated));
        CHECK(out == "hi");
        CHECK_FALSE(truncated);

        CHECK(Decode(Utf16Le(Units("https://a/b")), out, truncated));
        CHECK(out == "https://a/b");
        CHECK_FALSE(truncated);

        std::vector<unsigned char> odd = Utf16Le(Units("hi"));
        odd.push_back('Z');
        CHECK(Decode(odd, out, truncated));
        CHECK(out == "hi");
        CHECK_FALSE(truncated);

        const unsigned char one[1] = {'a'};
        out = "stale";
        CHECK(dt::DecodeUtf16TextBlock(one, 0u, out, truncated));
        CHECK(out.empty());
        CHECK(dt::DecodeUtf16TextBlock(one, 1u, out, truncated));
        CHECK(out.empty());
        CHECK_FALSE(truncated);
        CHECK(dt::DecodeUtf16TextBlock(nullptr, 0u, out, truncated));
        CHECK_FALSE(dt::DecodeUtf16TextBlock(nullptr, 4u, out, truncated));
    }

    TEST_CASE("DecodeUtf16TextBlock — the block cap") {
        std::string out;
        bool truncated = true;
        const std::size_t capUnits = dt::kMaxDropTextBlockBytes / 2u;
        std::vector<std::uint16_t> units(capUnits, static_cast<std::uint16_t>('a'));
        CHECK(Decode(Utf16Le(units), out, truncated));
        CHECK(out.size() == capUnits);
        CHECK_FALSE(truncated);

        units.push_back(static_cast<std::uint16_t>('b'));
        CHECK(Decode(Utf16Le(units), out, truncated));
        CHECK(out == std::string(capUnits, 'a'));
        CHECK(truncated);

        units.assign(capUnits - 1u, static_cast<std::uint16_t>('a'));
        units.push_back(0xD83Du);
        units.push_back(0xDE00u);
        CHECK(Decode(Utf16Le(units), out, truncated));
        CHECK(out == std::string(capUnits - 1u, 'a'));
        CHECK(truncated);
    }

    TEST_CASE("DecodeUtf16TextBlock — a lone surrogate fails with the output cleared") {
        std::string out = "stale";
        bool truncated = true;
        std::vector<std::uint16_t> units = Units("a");
        units.push_back(0xDC00u);
        units.push_back(static_cast<std::uint16_t>('b'));
        CHECK_FALSE(Decode(Utf16Le(units), out, truncated));
        CHECK(out.empty());

        units = Units("a");
        units.push_back(0xD800u);
        units.push_back(static_cast<std::uint16_t>('b'));
        CHECK_FALSE(Decode(Utf16Le(units), out, truncated));
        CHECK(out.empty());

        units = Units("a");
        units.push_back(0xD800u);
        CHECK_FALSE(Decode(Utf16Le(units), out, truncated));
        CHECK(out.empty());
    }

    TEST_CASE("DecodeUtf16TextBlock — UTF-8 cut at 64 KiB on a code-point boundary") {
        std::string out;
        bool truncated = false;
        std::vector<std::uint16_t> euros(21846u, 0x20ACu); // 3 UTF-8 bytes each: 65538 bytes
        CHECK(Decode(Utf16Le(euros), out, truncated));
        CHECK(out.size() == 65535u);
        CHECK(truncated);
        CHECK(out.compare(out.size() - 3u, 3u, "\xE2\x82\xAC") == 0);

        std::vector<std::uint16_t> mixed(2u, 0x20ACu); // 6 bytes, then 16383 four-byte characters
        for (std::size_t i = 0; i < 16383u; ++i) {
            mixed.push_back(0xD83Du);
            mixed.push_back(0xDE00u);
        }
        REQUIRE(mixed.size() * 2u < dt::kMaxDropTextBlockBytes);
        CHECK(Decode(Utf16Le(mixed), out, truncated));
        CHECK(out.size() == 65534u);
        CHECK(truncated);
        CHECK(out.compare(out.size() - 4u, 4u, "\xF0\x9F\x98\x80") == 0);
    }

    TEST_CASE("DecodeUtf16TextBlock — an unaligned input pointer") {
        std::vector<unsigned char> block = Utf16Le(Units("https://x.atlassian.net/browse/AB-1"));
        std::vector<unsigned char> shifted(block.size() + 1u, 0u);
        std::copy(block.begin(), block.end(), shifted.begin() + 1);
        std::string out;
        bool truncated = true;
        CHECK(dt::DecodeUtf16TextBlock(shifted.data() + 1, block.size(), out, truncated));
        CHECK(out == "https://x.atlassian.net/browse/AB-1");
        CHECK_FALSE(truncated);
    }

    TEST_CASE("SplitDroppedEntries — files keep their order, web links become link text") {
        const dt::DroppedEntrySplit split = dt::SplitDroppedEntries(
            Entries({"/home/u/a.md", "https://h/x.md", "C:\\a.md", "HTTPS://H/BROWSE/AB-1", "relative/x.md",
                     "http://h/y", "ftp://h/z", "file:///etc/passwd", "s3+x.y-z://b"}));
        CHECK(split.Paths == Entries({"/home/u/a.md", "C:\\a.md", "relative/x.md"}));
        CHECK(split.LinkText == "https://h/x.md\nHTTPS://H/BROWSE/AB-1\nhttp://h/y");
        CHECK(split.Skipped == 3u);
        CHECK_FALSE(split.Truncated);
    }

    TEST_CASE("SplitDroppedEntries — a link entry keeps its decoded spaces and quotes inside its own URL") {
        const dt::DroppedEntrySplit split =
            dt::SplitDroppedEntries(std::vector<std::string>{"https://h.example/a b?q=\"x\"", "https://h.example/c"});
        CHECK(split.LinkText == "https://h.example/a%20b?q=%22x%22\nhttps://h.example/c");
        CHECK(split.Paths.empty());
    }

    TEST_CASE("SplitDroppedEntries — the encoded size counts toward the 64 KiB budget") {
        // Each entry is 8,000 spaces: acceptable as it comes (under the per-entry cap), 24,000 bytes encoded. Two
        // fit in 65,535 and the third does not, so the text is cut on an entry boundary.
        std::string big = "https://h.example/";
        big.append(8000u, ' ');
        const dt::DroppedEntrySplit split = dt::SplitDroppedEntries(std::vector<std::string>{big, big, big, big});
        CHECK(split.Truncated);
        CHECK(split.Skipped == 0u);
        CHECK(split.LinkText.size() <= dt::kMaxDroppedTextBytes);
        CHECK(std::count(split.LinkText.begin(), split.LinkText.end(), '\n') ==
              2); // one separator and the closing newline
    }

    TEST_CASE("SplitDroppedEntries — an entry with a control byte is never a path") {
        std::vector<std::string> entries =
            Entries({"/home/u/a.md", "h\x01ttps://h/x", "/home/u/b\nc.md", "notes\x7F.md"});
        entries.push_back(std::string("/home/u/c\0d.md", 15));
        entries.push_back("relative/x.md");
        const dt::DroppedEntrySplit split = dt::SplitDroppedEntries(entries);
        CHECK(split.Paths == std::vector<std::string>{"/home/u/a.md", "relative/x.md"});
        CHECK(split.LinkText.empty());
        CHECK(split.Skipped == 4u);
    }

    TEST_CASE("SplitDroppedEntries — a malformed link entry is skipped") {
        const std::string longUrl = "https://h/" + std::string(dt::kMaxDroppedEntryBytes - 10u + 1u, 'a');
        const std::string maxUrl = "https://h/" + std::string(dt::kMaxDroppedEntryBytes - 10u, 'b');
        REQUIRE(longUrl.size() == 8193u);
        std::vector<std::string> entries = Entries({"https://h/a\nhttps://h/b", "https://h/\tx", "https://h/\x7F"});
        entries.push_back(longUrl);
        entries.push_back(maxUrl);
        entries.push_back("https://h/\xC3");
        entries.push_back("https://h/\xED\xA0\x80");
        entries.push_back("https://h/\xC3\xA9");
        const dt::DroppedEntrySplit split = dt::SplitDroppedEntries(entries);
        CHECK(split.Paths.empty());
        CHECK(split.Skipped == 6u);
        CHECK(split.LinkText == maxUrl + "\nhttps://h/%C3%A9"); // a non-ASCII byte is encoded so the URL stays whole
        CHECK_FALSE(split.Truncated);
    }

    TEST_CASE("SplitDroppedEntries — link text stops at 64 KiB on an entry boundary") {
        const std::string entry = "https://h/" + std::string(990u, 'k');
        REQUIRE(entry.size() == 1000u);
        std::vector<std::string> entries(70u, entry);
        entries.push_back("/home/u/after.md");
        const dt::DroppedEntrySplit split = dt::SplitDroppedEntries(entries);
        CHECK(split.Truncated);
        // 65 whole entries, their 64 separators, and the newline that closes a cut text
        REQUIRE(split.LinkText.size() == 65u * 1000u + 64u + 1u);
        CHECK(split.LinkText.size() <= dt::kMaxDroppedTextBytes);
        CHECK(split.LinkText.back() == '\n');
        CHECK(split.LinkText.compare(split.LinkText.size() - 1u - entry.size(), entry.size(), entry) == 0);
        CHECK(split.Skipped == 0u);
        CHECK(split.Paths == Entries({"/home/u/after.md"}));
    }

    TEST_CASE("SplitDroppedEntries — empty input") {
        const dt::DroppedEntrySplit split = dt::SplitDroppedEntries(std::vector<std::string>());
        CHECK(split.Paths.empty());
        CHECK(split.LinkText.empty());
        CHECK_FALSE(split.Truncated);
        CHECK(split.Skipped == 0u);
    }
}
