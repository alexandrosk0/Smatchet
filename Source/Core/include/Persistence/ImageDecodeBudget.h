#ifndef SMATCHET_IMAGE_DECODE_BUDGET_H
#define SMATCHET_IMAGE_DECODE_BUDGET_H

// ImageDecodeBudget: bounds the memory stb_image may take while it decodes one image. Checking the size in the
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

/// While one is alive, stb_image's allocations on this thread fail above `blockCap` bytes, which ends the decode with
/// an error. Defined in SmatchetImageTextureCache.cpp, which holds stb_image's implementation. Not nestable.
class ImageDecodeBudget {
  public:
    explicit ImageDecodeBudget(std::size_t blockCap);
    ~ImageDecodeBudget();
    ImageDecodeBudget(const ImageDecodeBudget&) = delete;
    ImageDecodeBudget& operator=(const ImageDecodeBudget&) = delete;
};

} // namespace smatchet

#endif // SMATCHET_IMAGE_DECODE_BUDGET_H
