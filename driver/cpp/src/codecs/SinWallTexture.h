// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at http://mozilla.org/MPL/2.0/.

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace Dud
{
constexpr std::size_t SinWallHeaderSize = 1236;

struct SinWallMip
{
    std::uint32_t Width, Height;
    std::size_t Offset;
};

struct SinWallTexture
{
    std::array<SinWallMip, 4> Mips;
    std::array<std::uint8_t, 1024> Palette;
    std::string Report;
};

/// Validate the header and all four indexed mipmap ranges against the complete file size.
/// The header alone is sufficient. The complete file is required for pixel decoding.
auto ReadSinWallTexture(std::span<const std::byte> head, std::uint64_t fileSize) -> std::optional<SinWallTexture>;

/// Decode one mip to RGBA, with SiN's magenta transparency key.
auto DecodeSinWallMip(std::span<const std::byte> bytes, const SinWallTexture &texture, std::size_t mip) -> std::vector<std::uint8_t>;
} // namespace Dud
