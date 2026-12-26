// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at http://mozilla.org/MPL/2.0/.

#pragma once

#include "Core/TgaDecoder.h"

#include <optional>
#include <span>
#include <string>
#include <vector>

namespace Dup::Core
{
struct PsdLayer
{
    std::string Name;
    std::int32_t Left{0}, Top{0};
    DecodedImage Image; // original raster pixels, before layer opacity and blending
};

struct PsdImage
{
    DecodedImage Composite;
    std::vector<PsdLayer> Layers;
    std::vector<DecodedImage> ExtraChannels; // stored channels beyond RGB and the first alpha
    std::string Report;
};

/// PSD version 1 with 8-bit RGB channels (raw, PackBits, ZIP or predicted ZIP).
/// The stored composite and individual RGB/alpha layers are decoded independently.
/// Layer blend modes, masks and other authoring metadata are described in the report.
[[nodiscard]] auto DecodePsd(std::span<const std::byte> bytes) -> std::optional<PsdImage>;
} // namespace Dup::Core
