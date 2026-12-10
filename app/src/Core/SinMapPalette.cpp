// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at http://mozilla.org/MPL/2.0/.

#include "Core/SinMapPalette.h"

#include <array>
#include <locale>
#include <sstream>
#include <string_view>
#include <utility>

namespace Dup::Core
{
namespace
{
constexpr std::size_t ColorCount = 256;
constexpr std::size_t LightingLevels = 64;
constexpr std::size_t BlendOffset = LightingLevels * ColorCount;
constexpr std::size_t Rgb565Offset = BlendOffset + ColorCount * ColorCount;
constexpr std::size_t PaletteOffset = Rgb565Offset + (1 << 16);
static_assert(PaletteOffset + ColorCount * 3 == SinMapPaletteSize);

struct Section
{
    std::string_view Name;
    std::size_t Offset;
    std::size_t Size;
};

// R_LoadPalFile in SiN's software renderer copies the colormap, blend table and
// d_16to8table at these offsets before reading the packed RGB triplets.
constexpr std::array Sections{
    Section{"lightingTable", 0, BlendOffset},
    Section{"blendTable", BlendOffset, Rgb565Offset - BlendOffset},
    Section{"rgb565ToIndexTable", Rgb565Offset, PaletteOffset - Rgb565Offset},
    Section{"palette", PaletteOffset, ColorCount * 3},
};
} // namespace

auto IsSinMapPalette(std::span<const std::byte> bytes, std::int64_t fileSize) -> bool
{
    if (fileSize != SinMapPaletteSize || bytes.size() < ColorCount)
        return false;

    // The first lighting row leaves each visible index alone. SiN's tables can
    // remap index zero, and the last index stays reserved across lighting levels.
    for (std::size_t index = 1; index < ColorCount; ++index)
        if (bytes[index] != static_cast<std::byte>(index))
            return false;
    for (std::size_t end = ColorCount; end <= BlendOffset && end <= bytes.size(); end += ColorCount)
        if (bytes[end - 1] != std::byte{255})
            return false;
    return true;
}

auto DecodeSinMapPalette(std::span<const std::byte> bytes) -> std::optional<SinMapPalette>
{
    if (bytes.size() != SinMapPaletteSize || !IsSinMapPalette(bytes, SinMapPaletteSize))
        return std::nullopt;

    const auto palette = bytes.subspan(PaletteOffset, ColorCount * 3);
    constexpr std::uint32_t Side = 256;
    constexpr std::uint32_t SwatchSide = 16;
    DecodedImage swatches{Side, Side, std::vector<std::uint8_t>(Side * Side * 4)};
    for (std::size_t y = 0; y < Side; ++y)
        for (std::size_t x = 0; x < Side; ++x)
        {
            const auto color = 3 * (y / SwatchSide * SwatchSide + x / SwatchSide);
            auto *pixel = swatches.Rgba.data() + 4 * (y * Side + x);
            pixel[0] = std::to_integer<std::uint8_t>(palette[color]);
            pixel[1] = std::to_integer<std::uint8_t>(palette[color + 1]);
            pixel[2] = std::to_integer<std::uint8_t>(palette[color + 2]);
            pixel[3] = 255;
        }

    std::ostringstream report;
    report.imbue(std::locale::classic());
    report << "{\n  \"format\": \"SiN palette\",\n  \"lightingLevels\": " << LightingLevels
           << ",\n  \"sections\": {";
    for (const auto &section : Sections)
    {
        if (section.Offset != 0)
            report << ',';
        report << "\n    \"" << section.Name << "\": {\"offset\": " << section.Offset << ", \"size\": " << section.Size << '}';
    }
    report << "\n  },\n  \"colors\": [";
    for (std::size_t index = 0; index < ColorCount; ++index)
    {
        if (index != 0)
            report << ',';
        const auto base = 3 * index;
        report << "\n    {\"index\": " << index
               << ", \"r\": " << std::to_integer<unsigned int>(palette[base])
               << ", \"g\": " << std::to_integer<unsigned int>(palette[base + 1])
               << ", \"b\": " << std::to_integer<unsigned int>(palette[base + 2]) << '}';
    }
    report << "\n  ]\n}\n";
    return SinMapPalette{std::move(swatches), std::move(report).str()};
}
} // namespace Dup::Core
