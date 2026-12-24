#include "ClipboardImagePure.h"

#include "TextMatchPure.h"
#include "Ui/ImageDimensionsPure.h"

#include <algorithm>
#include <limits>
#include <utility>

namespace smatchet {

PasteRoute DecidePasteRoute(const ClipboardAttachmentProbe& probe) {
    if (probe.HasText) {
        return PasteRoute::Text;
    }
    if (probe.HasFiles) {
        return PasteRoute::Files;
    }
    if (probe.HasImage) {
        return PasteRoute::Image;
    }
    return PasteRoute::None;
}

namespace clipboard {
namespace {

constexpr std::uint32_t kBiRgb = 0;
constexpr std::uint32_t kBiBitfields = 3;
constexpr std::size_t kDropFilesHeaderBytes = 20; // DWORD pFiles; POINT pt; BOOL fNC; BOOL fWide

std::uint16_t ReadU16LE(const unsigned char* p) {
    return static_cast<std::uint16_t>(static_cast<unsigned>(p[0]) | (static_cast<unsigned>(p[1]) << 8u));
}

std::uint32_t ReadU32LE(const unsigned char* p) {
    return static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8u) |
           (static_cast<std::uint32_t>(p[2]) << 16u) | (static_cast<std::uint32_t>(p[3]) << 24u);
}

bool IsKnownDibHeaderSize(std::uint32_t headerSize) {
    return headerSize == 40 || headerSize == 52 || headerSize == 56 || headerSize == 108 || headerSize == 124;
}

// A mask is usable when it is a single run of set bits.
bool IsContiguousMask(std::uint32_t mask) {
    if (mask == 0) {
        return false;
    }
    while ((mask & 1u) == 0u) {
        mask >>= 1u;
    }
    return (mask & (mask + 1u)) == 0u;
}

DibInfo DibError(const char* message) {
    DibInfo info;
    info.Error = message;
    return info;
}

constexpr std::size_t kMaskBytes = 12; // the red, green and blue mask

// Fills the four masks of a BI_BITFIELDS header. outTrailingMaskBytes is 12 when
// the masks follow a 40-byte header, 0 when they sit inside a longer header.
// False when the trailing masks do not fit the block.
bool ReadBitfieldMasks(const unsigned char* data, std::size_t size, std::uint32_t headerSize, DibInfo& info,
                       std::size_t& outTrailingMaskBytes) {
    outTrailingMaskBytes = 0;
    const std::size_t maskBase = 40;
    if (headerSize == 40) {
        if (size < 52) {
            return false;
        }
        outTrailingMaskBytes = 12;
    }
    info.RedMask = ReadU32LE(data + maskBase);
    info.GreenMask = ReadU32LE(data + maskBase + 4);
    info.BlueMask = ReadU32LE(data + maskBase + 8);
    info.AlphaMask = headerSize >= 56 ? ReadU32LE(data + 52) : 0u;
    return true;
}

// True when a longer header, which holds the masks itself, is followed by a second copy of the three colour masks:
// the CF_DIBV5 block Windows makes from a plain bitmap. Pixels that merely look like the masks do not count: the
// block must have room for the copy beyond the `needed` bytes it has without one.
bool RepeatsMasks(const unsigned char* data, std::size_t size, std::uint32_t headerSize, std::uint64_t needed) {
    return headerSize > 40u && needed + kMaskBytes <= size &&
           std::equal(data + 40, data + 40 + kMaskBytes, data + headerSize);
}

bool MasksUsable(const DibInfo& info) {
    if (!IsContiguousMask(info.RedMask) || !IsContiguousMask(info.GreenMask) || !IsContiguousMask(info.BlueMask)) {
        return false;
    }
    if (info.AlphaMask != 0u && !IsContiguousMask(info.AlphaMask)) {
        return false;
    }
    const std::uint32_t all[4] = {info.RedMask, info.GreenMask, info.BlueMask, info.AlphaMask};
    for (int a = 0; a < 4; ++a) {
        for (int b = a + 1; b < 4; ++b) {
            if ((all[a] & all[b]) != 0u) {
                return false;
            }
        }
    }
    return true;
}

// Extracts one channel and scales it to 0..255.
unsigned char Channel(std::uint32_t pixel, std::uint32_t mask) {
    if (mask == 0u) {
        return 255u;
    }
    unsigned shift = 0;
    while (((mask >> shift) & 1u) == 0u) {
        ++shift;
    }
    const std::uint32_t maxValue = mask >> shift;
    const std::uint32_t value = (pixel & mask) >> shift;
    if (maxValue == 255u) {
        return static_cast<unsigned char>(value);
    }
    const std::uint64_t scaled = (static_cast<std::uint64_t>(value) * 255u + maxValue / 2u) / maxValue;
    return static_cast<unsigned char>(scaled > 255u ? 255u : scaled);
}

// Validates the geometry fields of a DIB header into `info`; returns an error
// message, or nullptr when the header is acceptable so far.
const char* ParseDibGeometry(const unsigned char* data, const ClipboardImageLimits& limits, DibInfo& info) {
    const std::int32_t width = static_cast<std::int32_t>(ReadU32LE(data + 4));
    const std::int32_t height = static_cast<std::int32_t>(ReadU32LE(data + 8));
    const std::uint16_t planes = ReadU16LE(data + 12);
    if (planes != 1u || width <= 0 || height == 0) {
        return "The clipboard image has invalid dimensions.";
    }
    if (height == std::numeric_limits<std::int32_t>::min()) {
        return "The clipboard image has invalid dimensions.";
    }
    info.TopDown = height < 0;
    info.Width = static_cast<std::uint32_t>(width);
    info.Height = static_cast<std::uint32_t>(height < 0 ? -height : height);
    const std::uint32_t maxSide = std::min(limits.MaxSide, kMaxDibSide);
    if (info.Width > maxSide || info.Height > maxSide) {
        return "The clipboard image is too large.";
    }
    const std::uint64_t pixels = static_cast<std::uint64_t>(info.Width) * info.Height;
    if (pixels > limits.MaxPixels) {
        return "The clipboard image is too large.";
    }
    return nullptr;
}

} // namespace

DibInfo ParseDibHeader(const unsigned char* data, std::size_t size, const ClipboardImageLimits& limits) {
    if (data == nullptr || size < 40) {
        return DibError("The clipboard image is truncated.");
    }
    const std::uint32_t headerSize = ReadU32LE(data);
    if (!IsKnownDibHeaderSize(headerSize)) {
        return DibError("The clipboard image format is not supported.");
    }
    if (size < headerSize) {
        return DibError("The clipboard image is truncated.");
    }
    DibInfo info;
    if (const char* geometryError = ParseDibGeometry(data, limits, info)) {
        return DibError(geometryError);
    }
    info.BitCount = ReadU16LE(data + 14);
    const std::uint32_t compression = ReadU32LE(data + 16);
    const std::uint32_t colorsUsed = ReadU32LE(data + 32);
    if (info.BitCount != 24u && info.BitCount != 32u) {
        return DibError("The clipboard image format is not supported.");
    }
    std::size_t trailingMaskBytes = 0;
    if (compression == kBiBitfields && info.BitCount == 32u) {
        info.Bitfields = true;
        if (!ReadBitfieldMasks(data, size, headerSize, info, trailingMaskBytes)) {
            return DibError("The clipboard image is truncated.");
        }
        if (!MasksUsable(info)) {
            return DibError("The clipboard image format is not supported.");
        }
    } else if (compression != kBiRgb) {
        return DibError("The clipboard image format is not supported.");
    }
    if (colorsUsed > kMaxDibColorTableEntries) {
        return DibError("The clipboard image format is not supported.");
    }
    std::uint64_t pixelOffset =
        static_cast<std::uint64_t>(headerSize) + trailingMaskBytes + static_cast<std::uint64_t>(colorsUsed) * 4u;
    const std::uint64_t stride = ((static_cast<std::uint64_t>(info.Width) * info.BitCount + 31u) / 32u) * 4u;
    std::uint64_t needed = pixelOffset + stride * info.Height;
    if (info.Bitfields && RepeatsMasks(data, size, headerSize, needed)) {
        pixelOffset += kMaskBytes;
        needed += kMaskBytes;
    }
    if (needed > size) {
        return DibError("The clipboard image is truncated.");
    }
    info.PixelOffset = static_cast<std::size_t>(pixelOffset);
    info.Stride = static_cast<std::size_t>(stride);
    info.Ok = true;
    return info;
}

bool DibToRgba(const unsigned char* data, std::size_t size, const DibInfo& info, std::vector<unsigned char>& outRgba) {
    outRgba.clear();
    if (!info.Ok || data == nullptr || info.Width == 0u || info.Height == 0u) {
        return false;
    }
    if ((info.BitCount != 24u && info.BitCount != 32u) || (info.Bitfields && info.BitCount != 32u) ||
        static_cast<std::uint64_t>(info.Stride) < static_cast<std::uint64_t>(info.Width) * (info.BitCount / 8u)) {
        return false;
    }
    // Division form: a hand-built DibInfo with a huge Stride cannot wrap the product.
    if (info.PixelOffset > size || info.Stride > (size - info.PixelOffset) / info.Height) {
        return false;
    }
    const std::size_t width = info.Width;
    const std::size_t height = info.Height;
    outRgba.resize(width * height * 4u);
    const std::size_t bytesPerPixel = info.BitCount / 8u;
    bool anyAlpha = false;
    for (std::size_t y = 0; y < height; ++y) {
        const std::size_t srcRow = info.TopDown ? y : (height - 1u - y);
        const unsigned char* src = data + info.PixelOffset + srcRow * info.Stride;
        unsigned char* dst = &outRgba[y * width * 4u];
        for (std::size_t x = 0; x < width; ++x, src += bytesPerPixel, dst += 4) {
            if (info.Bitfields) {
                const std::uint32_t px = ReadU32LE(src);
                dst[0] = Channel(px, info.RedMask);
                dst[1] = Channel(px, info.GreenMask);
                dst[2] = Channel(px, info.BlueMask);
                dst[3] = info.AlphaMask != 0u ? Channel(px, info.AlphaMask) : 0u;
            } else {
                dst[0] = src[2];
                dst[1] = src[1];
                dst[2] = src[0];
                dst[3] = bytesPerPixel == 4u ? src[3] : 0u;
            }
            anyAlpha = anyAlpha || dst[3] != 0u;
        }
    }
    if (!anyAlpha) {
        for (std::size_t i = 3; i < outRgba.size(); i += 4) {
            outRgba[i] = 255u;
        }
    }
    return true;
}

PngCheck CheckPngBlob(const std::vector<unsigned char>& bytes, const ClipboardImageLimits& limits,
                      std::uint64_t maxBytes) {
    PngCheck check;
    static const unsigned char kSignature[8] = {0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A};
    if (bytes.size() < 24 || !std::equal(kSignature, kSignature + 8, bytes.begin()) || bytes[12] != 'I' ||
        bytes[13] != 'H' || bytes[14] != 'D' || bytes[15] != 'R') {
        check.Error = "The clipboard image is not a valid PNG.";
        return check;
    }
    if (bytes.size() > maxBytes) {
        check.Error = "The clipboard image is too large.";
        return check;
    }
    const image_dim::ParsedImageInfo dims = image_dim::ParseImageDimensionsFromBytes(bytes, "image/png");
    if (!dims.Ok) {
        check.Error = "The clipboard image has invalid dimensions.";
        return check;
    }
    const std::uint32_t width = static_cast<std::uint32_t>(dims.Width);
    const std::uint32_t height = static_cast<std::uint32_t>(dims.Height);
    const std::uint32_t maxSide = std::min(limits.MaxSide, kMaxDibSide);
    if (width > maxSide || height > maxSide || static_cast<std::uint64_t>(width) * height > limits.MaxPixels) {
        check.Error = "The clipboard image is too large.";
        return check;
    }
    check.Ok = true;
    check.Width = width;
    check.Height = height;
    return check;
}

bool Utf16ToUtf8Strict(const std::uint16_t* units, std::size_t count, std::string& out) {
    out.clear();
    if (units == nullptr && count != 0u) {
        return false;
    }
    out.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
        const std::uint32_t u = units[i];
        if (u >= 0xD800u && u <= 0xDBFFu) {
            if (i + 1u >= count) {
                return false;
            }
            const std::uint32_t low = units[i + 1u];
            if (low < 0xDC00u || low > 0xDFFFu) {
                return false;
            }
            textmatch::AppendUtf8(out, static_cast<char32_t>(0x10000u + ((u - 0xD800u) << 10u) + (low - 0xDC00u)));
            ++i;
        } else if (u >= 0xDC00u && u <= 0xDFFFu) {
            return false;
        } else {
            textmatch::AppendUtf8(out, static_cast<char32_t>(u));
        }
    }
    return true;
}

DropFilesParse ParseDropFilesBlock(const unsigned char* data, std::size_t size, std::size_t maxFiles,
                                   std::size_t maxPathChars, bool truncateExtra) {
    DropFilesParse result;
    if (data == nullptr || size < kDropFilesHeaderBytes) {
        result.Error = "The copied file list is malformed.";
        return result;
    }
    const std::uint32_t listOffset = ReadU32LE(data);
    const std::uint32_t wide = ReadU32LE(data + 16);
    if (listOffset < kDropFilesHeaderBytes || listOffset >= size) {
        result.Error = "The copied file list is malformed.";
        return result;
    }
    if (wide == 0u) {
        result.Error = "The copied file list is not supported.";
        return result;
    }
    const std::size_t unitCount = (size - listOffset) / 2u;
    const unsigned char* list = data + listOffset;
    // Pass 1: find each entry's bounds and the double NUL, converting nothing.
    std::vector<std::pair<std::size_t, std::size_t>> entries; // (first unit, length)
    std::size_t start = 0;
    bool terminated = false;
    for (std::size_t i = 0; i < unitCount; ++i) {
        if (ReadU16LE(list + i * 2u) != 0u) {
            continue;
        }
        if (i == start) {
            terminated = true;
            break;
        }
        ++result.Listed;
        if (entries.size() >= maxFiles) {
            if (!truncateExtra) {
                result.Error = "Too many files were copied.";
                return result;
            }
        } else {
            entries.emplace_back(start, i - start);
        }
        start = i + 1u;
    }
    if (!terminated) {
        result.Error = "The copied file list is malformed.";
        return result;
    }
    std::vector<std::uint16_t> units;
    for (const auto& entry : entries) {
        if (entry.second > maxPathChars) {
            ++result.Skipped;
            continue;
        }
        units.resize(entry.second);
        for (std::size_t k = 0; k < entry.second; ++k) {
            units[k] = ReadU16LE(list + (entry.first + k) * 2u);
        }
        std::string utf8;
        if (!Utf16ToUtf8Strict(units.data(), units.size(), utf8)) {
            ++result.Skipped;
            continue;
        }
        result.PathsUtf8.push_back(std::move(utf8));
    }
    result.Ok = true;
    return result;
}

} // namespace clipboard
} // namespace smatchet
