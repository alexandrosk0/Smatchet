// Bucket-A coverage of the clipboard attachment parsers (plan
// input-ux-w3-attachments-drop-paste, contract 12, slice S4). Every input here
// stands for bytes another process put on the clipboard, so each case pins one
// bound or offset check: the DIB header table, the pixel conversion, the PNG
// gate, the CF_HDROP list parser, strict UTF-16 and the paste route.

#include "ClipboardImagePure.h"

#include <doctest/doctest.h>

#include <cstdint>
#include <initializer_list>
#include <limits>
#include <string>
#include <vector>

using smatchet::ClipboardAttachmentProbe;
using smatchet::DecidePasteRoute;
using smatchet::PasteRoute;
namespace cb = smatchet::clipboard;

namespace {

void PutU16(std::vector<unsigned char>& b, std::size_t at, std::uint16_t v) {
    b[at] = static_cast<unsigned char>(v & 0xFFu);
    b[at + 1] = static_cast<unsigned char>(v >> 8u);
}

void PutU32(std::vector<unsigned char>& b, std::size_t at, std::uint32_t v) {
    for (int i = 0; i < 4; ++i) {
        b[at + static_cast<std::size_t>(i)] = static_cast<unsigned char>((v >> (8 * i)) & 0xFFu);
    }
}

cb::ClipboardImageLimits Limits(std::uint32_t side = 16384, std::uint64_t pixels = 64ull * 1000 * 1000) {
    cb::ClipboardImageLimits l;
    l.MaxSide = side;
    l.MaxPixels = pixels;
    return l;
}

struct DibSpec {
    std::uint32_t HeaderSize = 40;
    std::int32_t Width = 2;
    std::int32_t Height = 2;
    std::uint16_t Planes = 1;
    std::uint16_t BitCount = 32;
    std::uint32_t Compression = 0;
    std::uint32_t ColorsUsed = 0;
    std::uint32_t Masks[4] = {0x00FF0000u, 0x0000FF00u, 0x000000FFu, 0xFF000000u};
    bool PixelRows = true;
};

std::size_t StrideOf(const DibSpec& s) { return ((static_cast<std::size_t>(s.Width) * s.BitCount + 31u) / 32u) * 4u; }

// Builds a DIB block: header, trailing masks for a 40-byte BI_BITFIELDS header,
// a zeroed colour table, then zeroed pixel rows.
std::vector<unsigned char> MakeDib(const DibSpec& s) {
    const bool trailingMasks = s.Compression == 3u && s.HeaderSize == 40u;
    const std::size_t pixelOffset = s.HeaderSize + (trailingMasks ? 12u : 0u) + s.ColorsUsed * 4u;
    const std::int64_t absH = s.Height < 0 ? -static_cast<std::int64_t>(s.Height) : s.Height;
    const std::size_t pixelBytes = s.PixelRows && s.Width > 0 ? StrideOf(s) * static_cast<std::size_t>(absH) : 0u;
    std::vector<unsigned char> b(pixelOffset + pixelBytes, 0u);
    PutU32(b, 0, s.HeaderSize);
    PutU32(b, 4, static_cast<std::uint32_t>(s.Width));
    PutU32(b, 8, static_cast<std::uint32_t>(s.Height));
    PutU16(b, 12, s.Planes);
    PutU16(b, 14, s.BitCount);
    PutU32(b, 16, s.Compression);
    PutU32(b, 32, s.ColorsUsed);
    if (s.Compression == 3u) {
        PutU32(b, 40, s.Masks[0]);
        PutU32(b, 44, s.Masks[1]);
        PutU32(b, 48, s.Masks[2]);
        if (s.HeaderSize >= 56u) {
            PutU32(b, 52, s.Masks[3]);
        }
    }
    return b;
}

cb::DibInfo Parse(const std::vector<unsigned char>& b, const cb::ClipboardImageLimits& l = Limits()) {
    return cb::ParseDibHeader(b.data(), b.size(), l);
}

std::vector<unsigned char> MakePng(std::uint32_t w, std::uint32_t h, std::size_t total = 64) {
    std::vector<unsigned char> b(total, 0u);
    const unsigned char sig[8] = {0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A};
    for (int i = 0; i < 8; ++i) {
        b[static_cast<std::size_t>(i)] = sig[i];
    }
    b[11] = 13;
    b[12] = 'I';
    b[13] = 'H';
    b[14] = 'D';
    b[15] = 'R';
    for (int i = 0; i < 4; ++i) {
        b[16 + static_cast<std::size_t>(i)] = static_cast<unsigned char>((w >> (24 - 8 * i)) & 0xFFu);
        b[20 + static_cast<std::size_t>(i)] = static_cast<unsigned char>((h >> (24 - 8 * i)) & 0xFFu);
    }
    return b;
}

// A DROPFILES block (20-byte header, wide) followed by the given UTF-16 units.
std::vector<unsigned char> MakeDrop(const std::vector<std::uint16_t>& units, std::uint32_t wide = 1,
                                    std::uint32_t listOffset = 20) {
    std::vector<unsigned char> b(20 + units.size() * 2u, 0u);
    PutU32(b, 0, listOffset);
    PutU32(b, 16, wide);
    for (std::size_t i = 0; i < units.size(); ++i) {
        PutU16(b, 20 + i * 2u, units[i]);
    }
    return b;
}

std::vector<std::uint16_t> U16(const char* ascii) {
    std::vector<std::uint16_t> out;
    for (const char* p = ascii; *p != '\0'; ++p) {
        out.push_back(static_cast<std::uint16_t>(static_cast<unsigned char>(*p)));
    }
    return out;
}

std::vector<std::uint16_t> List(std::initializer_list<const char*> paths) {
    std::vector<std::uint16_t> out;
    for (const char* p : paths) {
        const std::vector<std::uint16_t> u = U16(p);
        out.insert(out.end(), u.begin(), u.end());
        out.push_back(0);
    }
    out.push_back(0);
    return out;
}

} // namespace

TEST_CASE("DecidePasteRoute: text wins, then files, then an image") {
    ClipboardAttachmentProbe p;
    CHECK(DecidePasteRoute(p) == PasteRoute::None);
    p.HasImage = true;
    CHECK(DecidePasteRoute(p) == PasteRoute::Image);
    p.HasFiles = true;
    CHECK(DecidePasteRoute(p) == PasteRoute::Files);
    p.HasText = true;
    CHECK(DecidePasteRoute(p) == PasteRoute::Text);
    ClipboardAttachmentProbe textOnly;
    textOnly.HasText = true;
    CHECK(DecidePasteRoute(textOnly) == PasteRoute::Text);
}

TEST_CASE("ParseDibHeader: accepted headers") {
    SUBCASE("bottom-up 32-bit BI_RGB, 40-byte header") {
        DibSpec s;
        const cb::DibInfo info = Parse(MakeDib(s));
        REQUIRE(info.Ok);
        CHECK(info.Width == 2u);
        CHECK(info.Height == 2u);
        CHECK_FALSE(info.TopDown);
        CHECK(info.PixelOffset == 40u);
        CHECK(info.Stride == 8u);
        CHECK_FALSE(info.Bitfields);
    }
    SUBCASE("top-down 24-bit, rows padded to four bytes") {
        DibSpec s;
        s.BitCount = 24;
        s.Width = 3;
        s.Height = -2;
        const cb::DibInfo info = Parse(MakeDib(s));
        REQUIRE(info.Ok);
        CHECK(info.TopDown);
        CHECK(info.Height == 2u);
        CHECK(info.Stride == 12u);
    }
    SUBCASE("BI_BITFIELDS with masks after a 40-byte header") {
        DibSpec s;
        s.Compression = 3;
        const cb::DibInfo info = Parse(MakeDib(s));
        REQUIRE(info.Ok);
        CHECK(info.Bitfields);
        CHECK(info.PixelOffset == 52u);
        CHECK(info.RedMask == 0x00FF0000u);
        CHECK(info.AlphaMask == 0u);
    }
    SUBCASE("BITMAPV5HEADER with an alpha mask") {
        DibSpec s;
        s.HeaderSize = 124;
        s.Compression = 3;
        const cb::DibInfo info = Parse(MakeDib(s));
        REQUIRE(info.Ok);
        CHECK(info.PixelOffset == 124u);
        CHECK(info.AlphaMask == 0xFF000000u);
    }
    SUBCASE("52-byte header: RGB masks inside it, no alpha") {
        DibSpec s;
        s.HeaderSize = 52;
        s.Compression = 3;
        const cb::DibInfo info = Parse(MakeDib(s));
        REQUIRE(info.Ok);
        CHECK(info.PixelOffset == 52u);
        CHECK(info.BlueMask == 0x000000FFu);
        CHECK(info.AlphaMask == 0u);
    }
    SUBCASE("56-byte and BITMAPV4HEADER headers read the alpha mask") {
        const std::uint32_t sizes[] = {56u, 108u};
        for (const std::uint32_t size : sizes) {
            DibSpec s;
            s.HeaderSize = size;
            s.Compression = 3;
            const cb::DibInfo info = Parse(MakeDib(s));
            REQUIRE(info.Ok);
            CHECK(info.PixelOffset == size);
            CHECK(info.AlphaMask == 0xFF000000u);
        }
    }
    SUBCASE("40-byte BI_BITFIELDS with a colour table: masks, then the table") {
        DibSpec s;
        s.Compression = 3;
        s.ColorsUsed = 2;
        const cb::DibInfo info = Parse(MakeDib(s));
        REQUIRE(info.Ok);
        CHECK(info.PixelOffset == 60u);
    }
    SUBCASE("a colour table is skipped") {
        DibSpec s;
        s.ColorsUsed = 2;
        const cb::DibInfo info = Parse(MakeDib(s));
        REQUIRE(info.Ok);
        CHECK(info.PixelOffset == 48u);
    }
}

// Each refusal below keeps every other part of the block valid (pixel rows
// included, exact-size vectors) and asserts the message, so a case can only
// pass through the check it names.
namespace {

const char* const kTruncated = "The clipboard image is truncated.";
const char* const kUnsupported = "The clipboard image format is not supported.";
const char* const kInvalidDims = "The clipboard image has invalid dimensions.";
const char* const kTooLarge = "The clipboard image is too large.";

std::string RefusedWith(const std::vector<unsigned char>& b, const cb::ClipboardImageLimits& l = Limits()) {
    const cb::DibInfo info = Parse(b, l);
    return info.Ok ? std::string("<accepted>") : info.Error;
}

} // namespace

TEST_CASE("ParseDibHeader: refused headers") {
    DibSpec s;
    SUBCASE("null and short blocks") {
        CHECK(cb::ParseDibHeader(nullptr, 100, Limits()).Error == kTruncated);
        const std::vector<unsigned char> full = MakeDib(s);
        const std::vector<unsigned char> b(full.begin(), full.begin() + 39);
        CHECK(RefusedWith(b) == kTruncated);
    }
    SUBCASE("unknown header sizes, including BITMAPCOREHEADER") {
        const std::uint32_t sizes[] = {12u, 41u, 64u, 125u};
        for (const std::uint32_t size : sizes) {
            std::vector<unsigned char> b = MakeDib(s);
            PutU32(b, 0, size);
            CHECK(RefusedWith(b) == kUnsupported);
        }
    }
    SUBCASE("a header longer than the block") {
        s.HeaderSize = 124;
        s.Compression = 3;
        const std::vector<unsigned char> full = MakeDib(s);
        const std::vector<unsigned char> b(full.begin(), full.begin() + 100);
        CHECK(RefusedWith(b) == kTruncated);
    }
    SUBCASE("height INT32_MIN, zero sides, negative width, two planes") {
        // INT32_MIN rows cannot be built; the header alone must be refused for its height.
        DibSpec m = s;
        m.Height = std::numeric_limits<std::int32_t>::min();
        m.PixelRows = false;
        CHECK(RefusedWith(MakeDib(m)) == kInvalidDims);
        m = s;
        m.Height = 0;
        CHECK(RefusedWith(MakeDib(m)) == kInvalidDims);
        m = s;
        m.Width = 0;
        CHECK(RefusedWith(MakeDib(m)) == kInvalidDims);
        m = s;
        m.Width = -2;
        m.PixelRows = false;
        CHECK(RefusedWith(MakeDib(m)) == kInvalidDims);
        m = s;
        m.Planes = 2;
        CHECK(RefusedWith(MakeDib(m)) == kInvalidDims);
    }
    SUBCASE("oversize: side over the tunable, over 16384, pixels over the cap") {
        DibSpec m = s;
        m.Width = 100;
        m.Height = 2;
        CHECK(RefusedWith(MakeDib(m), Limits(100)) == "<accepted>");
        CHECK(RefusedWith(MakeDib(m), Limits(99)) == kTooLarge);
        m.Width = 16385;
        m.Height = 1;
        CHECK(RefusedWith(MakeDib(m), Limits(100000, 1000000)) == kTooLarge);
        m.Width = 16384;
        CHECK(RefusedWith(MakeDib(m), Limits(100000, 1000000)) == "<accepted>");
        m.Width = 10;
        m.Height = 10;
        CHECK(RefusedWith(MakeDib(m), Limits(16384, 100)) == "<accepted>");
        CHECK(RefusedWith(MakeDib(m), Limits(16384, 99)) == kTooLarge);
    }
    SUBCASE("bit depths and compressions outside 24/32 BI_RGB or 32 BI_BITFIELDS") {
        const std::uint16_t depths[] = {1, 4, 8, 16, 48};
        for (const std::uint16_t bits : depths) {
            DibSpec m = s;
            m.BitCount = bits;
            CHECK(RefusedWith(MakeDib(m)) == kUnsupported);
        }
        DibSpec m = s;
        m.Compression = 1; // BI_RLE8
        CHECK(RefusedWith(MakeDib(m)) == kUnsupported);
        m.Compression = 4; // BI_JPEG
        CHECK(RefusedWith(MakeDib(m)) == kUnsupported);
        m.Compression = 6; // BI_ALPHABITFIELDS
        CHECK(RefusedWith(MakeDib(m)) == kUnsupported);
        m = s;
        m.BitCount = 24;
        m.Compression = 3;
        CHECK(RefusedWith(MakeDib(m)) == kUnsupported);
    }
    SUBCASE("bad masks: zero, gapped, overlapping") {
        DibSpec m = s;
        m.Compression = 3;
        m.Masks[0] = 0;
        CHECK(RefusedWith(MakeDib(m)) == kUnsupported);
        m.Masks[0] = 0x00F0F000u;
        CHECK(RefusedWith(MakeDib(m)) == kUnsupported);
        m.Masks[0] = 0x0000FF00u;
        CHECK(RefusedWith(MakeDib(m)) == kUnsupported);
        m = s;
        m.HeaderSize = 124;
        m.Compression = 3;
        m.Masks[3] = 0x00FF0000u; // alpha overlaps red
        CHECK(RefusedWith(MakeDib(m)) == kUnsupported);
    }
    SUBCASE("trailing masks missing after a 40-byte BI_BITFIELDS header") {
        DibSpec m = s;
        m.Compression = 3;
        const std::vector<unsigned char> full = MakeDib(m);
        const std::vector<unsigned char> b(full.begin(), full.begin() + 48); // exact size: no spare capacity
        CHECK(RefusedWith(b) == kTruncated);
    }
    SUBCASE("a colour table over 256 entries") {
        DibSpec m = s;
        m.ColorsUsed = 257;
        CHECK(RefusedWith(MakeDib(m)) == kUnsupported);
        m.ColorsUsed = 256;
        CHECK(RefusedWith(MakeDib(m)) == "<accepted>");
    }
    SUBCASE("pixel rows truncated by one byte") {
        const std::vector<unsigned char> full = MakeDib(s);
        const std::vector<unsigned char> b(full.begin(), full.end() - 1);
        CHECK(RefusedWith(b) == kTruncated);
        CHECK(RefusedWith(full) == "<accepted>");
    }
}

TEST_CASE("DibToRgba: channel order, row order and alpha") {
    SUBCASE("bottom-up 32-bit BI_RGB with zero alpha becomes opaque") {
        DibSpec s;
        s.Width = 1;
        std::vector<unsigned char> b = MakeDib(s);
        // Bottom row first in memory: row 0 of the file is the image's last row.
        b[40] = 1;
        b[41] = 2;
        b[42] = 3; // bottom pixel B,G,R
        b[44] = 4;
        b[45] = 5;
        b[46] = 6; // top pixel B,G,R
        const cb::DibInfo info = Parse(b);
        REQUIRE(info.Ok);
        std::vector<unsigned char> rgba;
        REQUIRE(cb::DibToRgba(b.data(), b.size(), info, rgba));
        REQUIRE(rgba.size() == 8u);
        CHECK(rgba[0] == 6);
        CHECK(rgba[1] == 5);
        CHECK(rgba[2] == 4);
        CHECK(rgba[3] == 255);
        CHECK(rgba[4] == 3);
        CHECK(rgba[5] == 2);
        CHECK(rgba[6] == 1);
        CHECK(rgba[7] == 255);
    }
    SUBCASE("32-bit alpha is kept when any pixel has it") {
        DibSpec s;
        s.Width = 1;
        s.Height = -2;
        std::vector<unsigned char> b = MakeDib(s);
        b[43] = 128;
        const cb::DibInfo info = Parse(b);
        std::vector<unsigned char> rgba;
        REQUIRE(cb::DibToRgba(b.data(), b.size(), info, rgba));
        CHECK(rgba[3] == 128);
        CHECK(rgba[7] == 0);
    }
    SUBCASE("24-bit top-down with row padding") {
        DibSpec s;
        s.BitCount = 24;
        s.Width = 1;
        s.Height = -2;
        std::vector<unsigned char> b = MakeDib(s);
        b[40] = 10;
        b[41] = 20;
        b[42] = 30; // row 0
        b[44] = 40;
        b[45] = 50;
        b[46] = 60; // row 1 (stride 4)
        const cb::DibInfo info = Parse(b);
        std::vector<unsigned char> rgba;
        REQUIRE(cb::DibToRgba(b.data(), b.size(), info, rgba));
        CHECK(rgba[0] == 30);
        CHECK(rgba[2] == 10);
        CHECK(rgba[3] == 255);
        CHECK(rgba[4] == 60);
        CHECK(rgba[6] == 40);
    }
    SUBCASE("BI_BITFIELDS with 5-bit masks scales to 8 bits") {
        DibSpec s;
        s.HeaderSize = 124;
        s.Compression = 3;
        s.Width = 1;
        s.Height = -1;
        s.Masks[0] = 0x7C00u;
        s.Masks[1] = 0x03E0u;
        s.Masks[2] = 0x001Fu;
        s.Masks[3] = 0;
        std::vector<unsigned char> b = MakeDib(s);
        PutU32(b, 124, 0x7C00u | 0x0010u); // red full, blue half
        const cb::DibInfo info = Parse(b);
        REQUIRE(info.Ok);
        std::vector<unsigned char> rgba;
        REQUIRE(cb::DibToRgba(b.data(), b.size(), info, rgba));
        CHECK(rgba[0] == 255);
        CHECK(rgba[1] == 0);
        CHECK(rgba[2] == 132);
        CHECK(rgba[3] == 255);
    }
    SUBCASE("a refused or too-short block converts nothing") {
        DibSpec s;
        std::vector<unsigned char> b = MakeDib(s);
        const cb::DibInfo info = Parse(b);
        std::vector<unsigned char> rgba;
        CHECK_FALSE(cb::DibToRgba(b.data(), b.size() - 1u, info, rgba));
        CHECK(rgba.empty());
        CHECK_FALSE(cb::DibToRgba(b.data(), b.size(), cb::DibInfo(), rgba));
    }
}

TEST_CASE("CheckPngBlob: signature, IHDR, caps") {
    CHECK(cb::CheckPngBlob(MakePng(10, 20), Limits(), 1000).Ok);
    const cb::PngCheck ok = cb::CheckPngBlob(MakePng(10, 20), Limits(), 1000);
    CHECK(ok.Width == 10u);
    CHECK(ok.Height == 20u);

    std::vector<unsigned char> badSig = MakePng(10, 20);
    badSig[1] = 'Q';
    CHECK_FALSE(cb::CheckPngBlob(badSig, Limits(), 1000).Ok);
    std::vector<unsigned char> notIhdr = MakePng(10, 20);
    notIhdr[12] = 'X';
    CHECK_FALSE(cb::CheckPngBlob(notIhdr, Limits(), 1000).Ok);
    const std::vector<unsigned char> full = MakePng(1, 1);
    const std::vector<unsigned char> truncated(full.begin(), full.begin() + 20);
    CHECK_FALSE(cb::CheckPngBlob(truncated, Limits(), 1000).Ok);
    CHECK_FALSE(cb::CheckPngBlob(MakePng(10, 20), Limits(), 63).Ok);      // over the byte cap
    CHECK_FALSE(cb::CheckPngBlob(MakePng(0, 20), Limits(), 1000).Ok);     // zero side
    CHECK_FALSE(cb::CheckPngBlob(MakePng(20000, 20), Limits(), 1000).Ok); // over 16384
    CHECK_FALSE(cb::CheckPngBlob(MakePng(100, 20), Limits(99), 1000).Ok); // over the side tunable
    CHECK_FALSE(cb::CheckPngBlob(MakePng(10, 10), Limits(16384, 99), 1000).Ok);
}

TEST_CASE("ParseDropFilesBlock: a bounded, validated CF_HDROP list") {
    SUBCASE("two paths") {
        const std::vector<unsigned char> b = MakeDrop(List({"C:\\a.png", "D:\\dir\\b.log"}));
        const cb::DropFilesParse p = cb::ParseDropFilesBlock(b.data(), b.size(), 20);
        REQUIRE(p.Ok);
        REQUIRE(p.PathsUtf8.size() == 2u);
        CHECK(p.PathsUtf8[0] == "C:\\a.png");
        CHECK(p.PathsUtf8[1] == "D:\\dir\\b.log");
        CHECK(p.Skipped == 0u);
    }
    SUBCASE("an empty list is Ok with no paths") {
        const std::vector<unsigned char> b = MakeDrop({0, 0});
        const cb::DropFilesParse p = cb::ParseDropFilesBlock(b.data(), b.size(), 20);
        CHECK(p.Ok);
        CHECK(p.PathsUtf8.empty());
    }
    SUBCASE("non-ASCII paths convert to UTF-8, a surrogate pair included") {
        std::vector<std::uint16_t> u = {'C', ':', '\\', 0x00E9, 0xD83D, 0xDE00, 0, 0};
        const std::vector<unsigned char> b = MakeDrop(u);
        const cb::DropFilesParse p = cb::ParseDropFilesBlock(b.data(), b.size(), 20);
        REQUIRE(p.Ok);
        REQUIRE(p.PathsUtf8.size() == 1u);
        CHECK(p.PathsUtf8[0] == "C:\\\xC3\xA9\xF0\x9F\x98\x80");
    }
    SUBCASE("a lone surrogate entry is skipped, the rest kept") {
        std::vector<std::uint16_t> u = {'a', 0xD800, 0};
        const std::vector<std::uint16_t> rest = List({"b"});
        u.insert(u.end(), rest.begin(), rest.end());
        const std::vector<unsigned char> b = MakeDrop(u);
        const cb::DropFilesParse p = cb::ParseDropFilesBlock(b.data(), b.size(), 20);
        REQUIRE(p.Ok);
        CHECK(p.Skipped == 1u);
        REQUIRE(p.PathsUtf8.size() == 1u);
        CHECK(p.PathsUtf8[0] == "b");
    }
    SUBCASE("an over-long entry is skipped") {
        const std::vector<unsigned char> b = MakeDrop(List({"abcdef", "ab"}));
        const cb::DropFilesParse p = cb::ParseDropFilesBlock(b.data(), b.size(), 20, 5);
        REQUIRE(p.Ok);
        CHECK(p.Skipped == 1u);
        REQUIRE(p.PathsUtf8.size() == 1u);
        CHECK(p.PathsUtf8[0] == "ab");
    }
    SUBCASE("more entries than the cap is an error") {
        const std::vector<unsigned char> b = MakeDrop(List({"a", "b", "c"}));
        CHECK(cb::ParseDropFilesBlock(b.data(), b.size(), 3).Ok);
        const cb::DropFilesParse p = cb::ParseDropFilesBlock(b.data(), b.size(), 2);
        CHECK_FALSE(p.Ok);
        CHECK(p.PathsUtf8.empty());
    }
    SUBCASE("truncateExtra keeps the first entries and counts the whole list") {
        const std::vector<unsigned char> b = MakeDrop(List({"a", "b", "c"}));
        const cb::DropFilesParse p = cb::ParseDropFilesBlock(b.data(), b.size(), 2, cb::kMaxDropPathChars, true);
        REQUIRE(p.Ok);
        REQUIRE(p.PathsUtf8.size() == 2u);
        CHECK(p.PathsUtf8[0] == "a");
        CHECK(p.PathsUtf8[1] == "b");
        CHECK(p.Listed == 3u);
        // Truncation still needs the list's double NUL inside the block.
        std::vector<std::uint16_t> u = List({"a", "b"});
        u.pop_back(); // drop the empty entry that ends the list
        const std::vector<unsigned char> open = MakeDrop(u);
        CHECK_FALSE(cb::ParseDropFilesBlock(open.data(), open.size(), 1, cb::kMaxDropPathChars, true).Ok);
    }
    SUBCASE("no double NUL inside the block") {
        std::vector<std::uint16_t> u = U16("C:\\a");
        u.push_back(0);
        u.push_back('b');
        const std::vector<unsigned char> b = MakeDrop(u);
        CHECK_FALSE(cb::ParseDropFilesBlock(b.data(), b.size(), 20).Ok);
    }
    SUBCASE("header too short, pFiles outside the block or inside the header, ANSI list") {
        const std::vector<unsigned char> good = MakeDrop(List({"a"}));
        CHECK_FALSE(cb::ParseDropFilesBlock(good.data(), 19, 20).Ok);
        CHECK_FALSE(cb::ParseDropFilesBlock(nullptr, 40, 20).Ok);
        const std::vector<unsigned char> past = MakeDrop(List({"a"}), 1, static_cast<std::uint32_t>(good.size()));
        CHECK_FALSE(cb::ParseDropFilesBlock(past.data(), past.size(), 20).Ok);
        const std::vector<unsigned char> inHeader = MakeDrop(List({"a"}), 1, 8);
        CHECK_FALSE(cb::ParseDropFilesBlock(inHeader.data(), inHeader.size(), 20).Ok);
        const std::vector<unsigned char> ansi = MakeDrop(List({"a"}), 0);
        CHECK_FALSE(cb::ParseDropFilesBlock(ansi.data(), ansi.size(), 20).Ok);
    }
    SUBCASE("an odd trailing byte is ignored") {
        std::vector<unsigned char> b = MakeDrop(List({"a"}));
        b.push_back(0x41);
        const cb::DropFilesParse p = cb::ParseDropFilesBlock(b.data(), b.size(), 20);
        CHECK(p.Ok);
        CHECK(p.PathsUtf8.size() == 1u);
    }
}

TEST_CASE("Utf16ToUtf8Strict: one to four bytes, lone surrogates fail") {
    std::string out;
    const std::uint16_t ok[] = {'A', 0x00E9, 0x20AC, 0xD83D, 0xDE00};
    REQUIRE(cb::Utf16ToUtf8Strict(ok, 5, out));
    CHECK(out == "A\xC3\xA9\xE2\x82\xAC\xF0\x9F\x98\x80");
    const std::uint16_t loneHigh[] = {'A', 0xD800};
    CHECK_FALSE(cb::Utf16ToUtf8Strict(loneHigh, 2, out));
    const std::uint16_t loneLow[] = {0xDC00, 'A'};
    CHECK_FALSE(cb::Utf16ToUtf8Strict(loneLow, 2, out));
    const std::uint16_t highThenAscii[] = {0xD800, 'A'};
    CHECK_FALSE(cb::Utf16ToUtf8Strict(highThenAscii, 2, out));
    CHECK(cb::Utf16ToUtf8Strict(nullptr, 0, out));
    CHECK(out.empty());
    CHECK_FALSE(cb::Utf16ToUtf8Strict(nullptr, 1, out));
}

TEST_CASE("ParseDibHeader: a second copy of the masks after a longer header is skipped (#2909)") {
    const std::uint32_t headerSizes[] = {52u, 56u, 108u, 124u};
    for (const std::uint32_t headerSize : headerSizes) {
        CAPTURE(headerSize);
        DibSpec s;
        s.HeaderSize = headerSize;
        s.Compression = 3u;
        const std::vector<unsigned char> plain = MakeDib(s);
        CHECK(Parse(plain).PixelOffset == headerSize);

        // What Windows makes of a CF_BITMAP: header, the three masks again, pixels.
        std::vector<unsigned char> repeated = plain;
        repeated.insert(repeated.begin() + headerSize, plain.begin() + 40, plain.begin() + 52);
        const cb::DibInfo info = Parse(repeated);
        REQUIRE(info.Ok);
        CHECK(info.PixelOffset == headerSize + 12u);

        // First pixels that equal the masks, with no room for a copy: they are pixels.
        s.Width = 3;
        std::vector<unsigned char> lookalike = MakeDib(s);
        std::copy(lookalike.begin() + 40, lookalike.begin() + 52, lookalike.begin() + headerSize);
        CHECK(Parse(lookalike).PixelOffset == headerSize);
        // Spare bytes that are not the masks: not a copy either.
        std::vector<unsigned char> spare = plain;
        spare.resize(spare.size() + 12u, 0u);
        CHECK(Parse(spare).PixelOffset == headerSize);
    }
}
