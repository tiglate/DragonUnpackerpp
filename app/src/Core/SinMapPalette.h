// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at http://mozilla.org/MPL/2.0/.

#pragma once

#include "Core/TgaDecoder.h"

#include <string>

namespace Dup::Core
{
inline constexpr std::size_t SinMapPaletteSize = 0x24300;

struct SinMapPalette
{
    DecodedImage Swatches;
    std::string Report;
};

/// SiN PAL files have no magic number. Check the fixed size and the contents of the lighting table.
[[nodiscard]] auto IsSinMapPalette(std::span<const std::byte> bytes, std::int64_t fileSize) -> bool;
[[nodiscard]] auto DecodeSinMapPalette(std::span<const std::byte> bytes) -> std::optional<SinMapPalette>;
} // namespace Dup::Core
