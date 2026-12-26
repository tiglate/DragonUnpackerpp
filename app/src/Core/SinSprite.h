// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at http://mozilla.org/MPL/2.0/.

#pragma once

#include "Core/TgaDecoder.h"

#include <functional>
#include <memory>
#include <string>
#include <string_view>

namespace Dup::Core
{
/// Resolves a normalized, relative archive path to decoded RGBA pixels.
using SinSpriteResolver = std::function<std::shared_ptr<const DecodedImage>(const std::string &)>;

struct SinSpritePreview
{
    std::string Report;
    DecodedImage Image; // transparent frame sheet; empty when no picture is available
    std::vector<std::string> MissingImages;
};

[[nodiscard]] auto IsSinSprite(std::span<const std::byte> bytes) -> bool;

/// SiN's text sprite definition (SPRT). The filename supplies the default image directory
/// for descriptors without a path directive. A missing image never prevents decoding the definition.
[[nodiscard]] auto DecodeSinSprite(std::span<const std::byte> bytes, const SinSpriteResolver &resolver = {},
                                   std::string_view fileName = {}) -> std::optional<SinSpritePreview>;
} // namespace Dup::Core
