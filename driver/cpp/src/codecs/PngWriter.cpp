// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at http://mozilla.org/MPL/2.0/.

#include "PngWriter.h"

#include <cstddef>
#include <zlib.h>

namespace Dud
{
namespace
{
auto Encode(const std::vector<uint8_t> &pixels, uint32_t width, uint32_t height, bool alpha) -> std::vector<uint8_t>
{
    const auto stride = static_cast<size_t>(width) * (alpha ? 4 : 3);
    std::vector<uint8_t> raw;
    raw.reserve(static_cast<size_t>(height) * (stride + 1));
    for (uint32_t y = 0; y < height; ++y)
    {
        raw.push_back(0);
        raw.insert(raw.end(), pixels.begin() + static_cast<ptrdiff_t>(y * stride),
                   pixels.begin() + static_cast<ptrdiff_t>((y + 1) * stride));
    }
    uLongf packedSize = compressBound(static_cast<uLong>(raw.size()));
    std::vector<uint8_t> packed(packedSize);
    if (compress2(packed.data(), &packedSize, raw.data(), static_cast<uLong>(raw.size()), Z_BEST_SPEED) != Z_OK)
        return {};
    packed.resize(packedSize);
    std::vector<uint8_t> png = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
    const auto chunk = [&png](const char *type, const std::vector<uint8_t> &data) {
        const auto length = static_cast<uint32_t>(data.size());
        png.insert(png.end(), {static_cast<uint8_t>(length >> 24), static_cast<uint8_t>(length >> 16), static_cast<uint8_t>(length >> 8), static_cast<uint8_t>(length)});
        const size_t start = png.size();
        png.insert(png.end(), type, type + 4);
        png.insert(png.end(), data.begin(), data.end());
        const auto crc = static_cast<uint32_t>(crc32(0, png.data() + start, static_cast<uInt>(png.size() - start)));
        png.insert(png.end(), {static_cast<uint8_t>(crc >> 24), static_cast<uint8_t>(crc >> 16), static_cast<uint8_t>(crc >> 8), static_cast<uint8_t>(crc)});
    };
    chunk("IHDR", {static_cast<uint8_t>(width >> 24), static_cast<uint8_t>(width >> 16), static_cast<uint8_t>(width >> 8), static_cast<uint8_t>(width),
                   static_cast<uint8_t>(height >> 24), static_cast<uint8_t>(height >> 16), static_cast<uint8_t>(height >> 8), static_cast<uint8_t>(height),
                   8, static_cast<uint8_t>(alpha ? 6 : 2), 0, 0, 0});
    chunk("IDAT", packed);
    chunk("IEND", {});
    return png;
}
} // namespace

auto EncodePng(const std::vector<uint8_t> &rgb, uint32_t width, uint32_t height) -> std::vector<uint8_t>
{
    return Encode(rgb, width, height, false);
}

auto EncodeRgbaPng(const std::vector<uint8_t> &rgba, uint32_t width, uint32_t height) -> std::vector<uint8_t>
{
    return Encode(rgba, width, height, true);
}
} // namespace Dud
