#ifndef SMATCHET_IMAGE_DECODE_BUDGET_H
#define SMATCHET_IMAGE_DECODE_BUDGET_H

// Bounds the memory and the time stb_image may take to decode one image. Checking the size in the
// header is not enough: a PNG's compressed data may inflate far past the size its header gives, and stb_image grows
// its buffer until the data ends (#3059).

#include <algorithm>
#include <cstddef>

namespace smatchet {

/// The largest block one decode may ask for: the pixels at stb_image's widest (four 16-bit channels) with room for
/// the buffer to double once, a filter byte per PNG row, the file's own bytes (stb_image collects a PNG's data in a
/// buffer that doubles), and its fixed-size tables. A JPEG is decoded in blocks of up to 32 x 32 pixels, so its sides
/// (65,535 at most) are rounded up. `width` and `height` are positive and have passed a dimension cap.
inline std::size_t ImageDecodeBlockCap(int width, int height, std::size_t fileBytes) {
    const std::size_t w = static_cast<std::size_t>(width);
    const std::size_t h = static_cast<std::size_t>(height);
    const std::size_t jpegMax = 65535u;
    const std::size_t blockEdge = 32u * ((std::min)(w, jpegMax) + (std::min)(h, jpegMax) + 32u);
    return (w * h + blockEdge) * 16u + (w + h) * 4u + fileBytes * 2u + 64u * 1024u;
}

/// The most scans a JPEG may have. An encoder writes about ten; stb_image goes over the whole picture for each, so a
/// small file with thousands of them would keep it busy for minutes.
constexpr int kMaxJpegScans = 100;
/// The same for a JPEG that is not progressive: it has one scan for each of at most four components, or one for all.
constexpr int kMaxBaselineJpegScans = 4;

/// True for a JPEG with more scans than its kind may have. Follows the markers the way stb_image does, so a marker
/// inside a segment (a thumbnail, a colour profile) or after the end of the image does not count.
inline bool JpegHasTooManyScans(const unsigned char* bytes, std::size_t size) {
    if (bytes == nullptr || size < 4u || bytes[0] != 0xFFu) {
        return false;
    }
    int scans = 0;
    int most = kMaxJpegScans;
    std::size_t at = 0;
    while (at < size) {
        // Next marker: 0xFF, any number of times, then a byte that is not zero (0xFF 0x00 is a data byte).
        if (bytes[at] != 0xFFu) {
            ++at;
            continue;
        }
        while (at < size && bytes[at] == 0xFFu) {
            ++at;
        }
        if (at >= size) {
            return false;
        }
        const unsigned marker = bytes[at++];
        if (marker == 0x00u || (marker >= 0xD0u && marker <= 0xD8u)) { // data, a restart, or the start of the image
            continue;
        }
        if (marker == 0xD9u) { // the end of the image
            return false;
        }
        if (marker == 0xC0u || marker == 0xC1u) {
            most = kMaxBaselineJpegScans;
        }
        if (marker == 0xDAu && ++scans > most) {
            return true;
        }
        if (size - at < 2u) {
            return false;
        }
        // The length counts its own two bytes.
        const std::size_t length = (static_cast<std::size_t>(bytes[at]) << 8) | bytes[at + 1];
        at += (std::max)(length, static_cast<std::size_t>(2u));
    }
    return false;
}

/// Decodes an image to 8-bit RGBA with stb_image inside the bounds above. `headerWidth` and `headerHeight` are what
/// stbi_info says and have passed a dimension cap. Returns null on failure; the caller frees the pixels with
/// stbi_image_free. Defined in SmatchetImageTextureCache.cpp, which holds stb_image's implementation.
unsigned char* DecodeImageWithinBudget(const unsigned char* bytes, std::size_t size, int headerWidth, int headerHeight,
                                       int& width, int& height);

} // namespace smatchet

#endif // SMATCHET_IMAGE_DECODE_BUDGET_H
