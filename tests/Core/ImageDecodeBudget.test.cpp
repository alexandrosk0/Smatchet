// An image may not take more memory to decode than its size in the header calls for (#3059).

#include "Persistence/ImageDecodeBudget.h"
#include "SmatchetImageTextureCache.h"

#include <doctest/doctest.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace {

using Buffer = std::vector<unsigned char>;

/// A zlib stream that inflates to `count` zero bytes: one literal, then runs of 258 at 13 bits each.
Buffer DeflatedZeros(std::size_t count) {
    Buffer out = {0x78, 0x01};
    unsigned bits = 0;
    unsigned held = 0;
    const auto put = [&](unsigned value, unsigned length) { // low bit first
        bits |= value << held;
        held += length;
        while (held >= 8u) {
            out.push_back(static_cast<unsigned char>(bits & 0xFFu));
            bits >>= 8;
            held -= 8u;
        }
    };
    const auto putCode = [&](unsigned code, unsigned length) { // Huffman codes go in high bit first
        for (unsigned i = length; i-- > 0u;) {
            put((code >> i) & 1u, 1u);
        }
    };
    put(1u, 1u); // last block
    put(1u, 2u); // fixed Huffman codes
    if (count > 0u) {
        putCode(0x30u, 8u); // the literal 0
        --count;
    }
    for (; count >= 258u; count -= 258u) {
        putCode(0xC5u, 8u); // length 258
        putCode(0u, 5u);    // distance 1
    }
    for (; count > 0u; --count) {
        putCode(0x30u, 8u);
    }
    putCode(0u, 7u); // end of block
    put(0u, 7u);
    out.insert(out.end(), 4u, 0u); // Adler-32, which stb_image does not check
    return out;
}

void PutU32(Buffer& b, std::uint32_t v) {
    for (int shift = 24; shift >= 0; shift -= 8) {
        b.push_back(static_cast<unsigned char>((v >> shift) & 0xFFu));
    }
}

void PutChunk(Buffer& b, const char* type, const Buffer& data) {
    PutU32(b, static_cast<std::uint32_t>(data.size()));
    b.insert(b.end(), type, type + 4);
    b.insert(b.end(), data.begin(), data.end());
    PutU32(b, 0u); // CRC, which stb_image does not check
}

/// A PNG of that size (RGBA, `depth` bits a channel) whose pixel data inflates to `inflated` zero bytes.
Buffer Png(std::uint32_t w, std::uint32_t h, unsigned char depth, bool interlaced, std::size_t inflated) {
    Buffer b = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    Buffer header;
    PutU32(header, w);
    PutU32(header, h);
    header.push_back(depth);
    header.push_back(6); // RGBA
    header.push_back(0);
    header.push_back(0);
    header.push_back(interlaced ? 1 : 0);
    PutChunk(b, "IHDR", header);
    PutChunk(b, "IDAT", DeflatedZeros(inflated));
    PutChunk(b, "IEND", Buffer());
    return b;
}

bool Decodes(const Buffer& png) {
    return SmatchetImageTextureCache::DecodeIconBytesAnyThread(png.data(), png.size()).has_value();
}

} // namespace

TEST_CASE("icon decode: a PNG that inflates far past its size is refused (#3059)") {
    const Buffer bomb = Png(16, 16, 8, false, 32u * 1024u * 1024u);
    CHECK(bomb.size() < 512u * 1024u); // small enough to be fetched as an icon
    CHECK_FALSE(Decodes(bomb));
    CHECK(Decodes(Png(16, 16, 8, false, 16u * (16u * 4u + 1u)))); // the bound ends with that decode
}

TEST_CASE("ImageDecodeBlockCap: a very thin image gets no more than its few pixels need (#3059)") {
    const std::size_t pixels = 4096u * 4096u; // the most the attachment thumbnail decoder accepts
    const std::size_t square = smatchet::ImageDecodeBlockCap(4096, 4096, 0);
    CHECK(square >= pixels * 16u);
    CHECK(smatchet::ImageDecodeBlockCap(1, 4096 * 4096, 0) < square * 2u);
    CHECK(smatchet::ImageDecodeBlockCap(4096 * 4096, 1, 0) < square * 2u);
}

TEST_CASE("icon decode: ordinary PNGs of every shape still fit the bound (#3059)") {
    CHECK(Decodes(Png(1, 1, 8, false, 5)));
    CHECK(Decodes(Png(512, 512, 8, false, 512u * (512u * 4u + 1u))));
    CHECK(Decodes(Png(512, 512, 16, false, 512u * (512u * 8u + 1u))));
    CHECK(Decodes(Png(512, 1, 16, false, 512u * 8u + 1u)));
    CHECK(Decodes(Png(1, 512, 16, false, 512u * 9u)));
    // Interlaced: seven passes, each row with its own filter byte. 960 rows in all for 512 x 512.
    CHECK(Decodes(Png(512, 512, 16, true, 512u * 512u * 8u + 960u)));
}
