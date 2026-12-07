// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at http://mozilla.org/MPL/2.0/.

#pragma once

#include <array>
#include <cstdint>
#include <vector>

namespace Dud
{
class Reader;

using SilverBitmapPalette = std::array<uint8_t, 768>;

// The reader has already been checked to contain height rows of stride bytes at offset.
auto EncodeSilverBitmap(Reader &file, int64_t offset, const SilverBitmapPalette &palette,
                        uint32_t width, uint32_t height, uint32_t stride) -> std::vector<uint8_t>;
auto EncodeSilverBitmapPalette(const SilverBitmapPalette &palette) -> std::vector<uint8_t>;
} // namespace Dud
