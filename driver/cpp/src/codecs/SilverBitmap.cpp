// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at http://mozilla.org/MPL/2.0/.

#include "SilverBitmap.h"

#include "PngWriter.h"
#include "Reader.h"

#include <algorithm>

namespace Dud
{
auto EncodeSilverBitmap(Reader &file, int64_t offset, const SilverBitmapPalette &palette,
                        uint32_t width, uint32_t height, uint32_t stride) -> std::vector<uint8_t>
{
    std::vector<uint8_t> rgb(static_cast<size_t>(width) * height * 3);
    std::vector<uint8_t> row(width);
    for (uint32_t y = 0; y < height; ++y)
    {
        file.Seek(offset + static_cast<int64_t>(y) * stride);
        file.ReadBuffer(row.data(), row.size());
        for (uint32_t x = 0; x < width; ++x)
            std::copy_n(palette.data() + 3 * row[x], 3, rgb.data() + (static_cast<size_t>(y) * width + x) * 3);
    }
    return EncodePng(rgb, width, height);
}

auto EncodeSilverBitmapPalette(const SilverBitmapPalette &palette) -> std::vector<uint8_t>
{
    std::vector<uint8_t> swatches(256 * 256 * 3);
    for (unsigned y = 0; y < 256; ++y)
        for (unsigned x = 0; x < 256; ++x)
            std::copy_n(palette.data() + 3 * ((y / 16) * 16 + x / 16), 3, swatches.data() + 3 * (y * 256 + x));
    return EncodePng(swatches, 256, 256);
}
} // namespace Dud
