// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at http://mozilla.org/MPL/2.0/.

#pragma once

#include "Core/TgaDecoder.h"

#include <string>

namespace Dup::Core
{
struct SinPathPreview
{
    std::string Report;
    DecodedImage Image; // empty when the map contains no nodes
};

[[nodiscard]] auto IsSinPath(std::span<const std::byte> head, std::uint64_t size) -> bool;
[[nodiscard]] auto DecodeSinPath(std::span<const std::byte> data) -> std::optional<SinPathPreview>;
} // namespace Dup::Core
