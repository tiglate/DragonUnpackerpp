// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at http://mozilla.org/MPL/2.0/.

#include "SinWallTexture.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <iomanip>
#include <limits>
#include <locale>
#include <sstream>
#include <string_view>

namespace Dud
{
namespace
{
using Bytes = std::span<const std::byte>;
constexpr std::size_t PaletteOffset = 72;
constexpr std::size_t ChecksumOffset = 1096;
constexpr std::size_t OffsetsOffset = 1100;
constexpr std::size_t SurfaceOffset = 1180;

auto I16(Bytes bytes, std::size_t offset) -> std::int16_t
{
    const auto value = std::to_integer<std::uint16_t>(bytes[offset]) |
                       (std::to_integer<std::uint16_t>(bytes[offset + 1]) << 8);
    return std::bit_cast<std::int16_t>(static_cast<std::uint16_t>(value));
}

auto U32(Bytes bytes, std::size_t offset) -> std::uint32_t
{
    std::uint32_t value = 0;
    for (std::size_t i = 0; i < 4; ++i)
        value |= std::to_integer<std::uint32_t>(bytes[offset + i]) << (i * 8);
    return value;
}

// Older authoring tools sometimes emitted a stale palette checksum. Preserve
// both the stored and calculated values rather than rejecting otherwise valid pixels.
auto PaletteCrc(Bytes bytes) -> std::uint16_t
{
    std::uint32_t crc = 0xffff;
    for (const auto byte : bytes)
    {
        crc ^= std::to_integer<std::uint32_t>(byte) << 8;
        for (int bit = 0; bit < 8; ++bit)
            crc = ((crc << 1) ^ ((crc & 0x8000) ? 0x1021 : 0)) & 0xffff;
    }
    return static_cast<std::uint16_t>(crc);
}

auto WriteName(std::ostream &out, Bytes bytes) -> void
{
    out << '"';
    for (const auto byte : bytes)
    {
        const auto c = std::to_integer<unsigned>(byte);
        if (c == 0)
            break;
        if (c == '"' || c == '\\')
            out << '\\' << static_cast<char>(c);
        else if (c < 32 || c >= 127)
            out << "\\u00" << std::hex << std::setfill('0') << std::setw(2) << c << std::dec;
        else
            out << static_cast<char>(c);
    }
    out << '"';
}

auto WriteFloat(std::ostream &out, Bytes bytes, std::size_t offset) -> void
{
    const auto value = std::bit_cast<float>(U32(bytes, offset));
    if (std::isfinite(value))
        out << value;
    else
        out << "null";
}

auto MakeReport(Bytes header, const SinWallTexture &texture, std::size_t padding) -> std::string
{
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << std::setprecision(std::numeric_limits<float>::max_digits10);
    out << "{\n  \"format\": \"SiN SWL\",\n  \"name\": ";
    WriteName(out, header.first(64));
    out << ",\n  \"nextFrame\": ";
    WriteName(out, header.subspan(1116, 64));
    out << ",\n  \"mipmaps\": [";
    for (std::size_t i = 0; i < texture.Mips.size(); ++i)
    {
        const auto &mip = texture.Mips[i];
        if (i)
            out << ',';
        out << "\n    {\"width\": " << mip.Width << ", \"height\": " << mip.Height << ", \"offset\": " << mip.Offset << '}';
    }
    const auto palette = header.subspan(PaletteOffset, texture.Palette.size());
    constexpr std::array surfaceTypes{
        "none", "wood", "metal", "stone", "concrete", "dirt", "flesh", "grill", "glass",
        "fabric", "monitor", "gravel", "vegetation", "paper", "duct", "water"};
    const auto surfaceType = (U32(header, SurfaceOffset) >> 27) & 15;
    out << "\n  ],\n  \"endPaddingBytes\": " << padding
        << ",\n  \"paletteChecksum\": " << U32(header, ChecksumOffset)
        << ",\n  \"calculatedPaletteChecksum\": " << PaletteCrc(palette)
        << ",\n  \"surfaceFlags\": " << U32(header, SurfaceOffset)
        << ",\n  \"surfaceType\": " << surfaceType
        << ",\n  \"surfaceTypeName\": \"" << surfaceTypes[surfaceType] << '"'
        << ",\n  \"contents\": " << U32(header, 1184)
        << ",\n  \"lightValue\": " << I16(header, 1188)
        << ",\n  \"direct\": " << I16(header, 1190)
        << ",\n  \"animationTime\": ";
    WriteFloat(out, header, 1192);
    out << ",\n  \"nonlit\": ";
    WriteFloat(out, header, 1196);
    out << ",\n  \"directAngle\": " << I16(header, 1200)
        << ",\n  \"translationAngle\": " << I16(header, 1202)
        << ",\n  \"directStyle\": " << U32(header, 1204)
        << ",\n  \"translucence\": ";
    WriteFloat(out, header, 1208);
    out << ",\n  \"friction\": ";
    WriteFloat(out, header, 1212);
    out << ",\n  \"restitution\": ";
    WriteFloat(out, header, 1216);
    out << ",\n  \"translationMagnitude\": ";
    WriteFloat(out, header, 1220);
    out << ",\n  \"color\": [";
    for (std::size_t i = 0; i < 3; ++i)
    {
        if (i)
            out << ", ";
        WriteFloat(out, header, 1224 + i * 4);
    }
    // Keep the exact surface parameter words, including raw floating-point bits,
    // alongside the interpreted values.
    out << "],\n  \"surfaceHeaderWords\": [";
    for (std::size_t offset = SurfaceOffset; offset < SinWallHeaderSize; offset += 4)
    {
        if (offset != SurfaceOffset)
            out << ',';
        out << "\n    {\"offset\": " << offset << ", \"value\": " << U32(header, offset) << '}';
    }
    out << "\n  ],\n  \"palette\": [";
    for (std::size_t i = 0; i < texture.Palette.size(); i += 4)
    {
        if (i)
            out << ',';
        out << "\n    {\"rgb\": [" << unsigned(texture.Palette[i]) << ", " << unsigned(texture.Palette[i + 1]) << ", "
            << unsigned(texture.Palette[i + 2]) << "], \"storedFourthByte\": " << std::to_integer<unsigned>(palette[i + 3])
            << ", \"alpha\": " << unsigned(texture.Palette[i + 3]) << '}';
    }
    out << "\n  ]\n}\n";
    return std::move(out).str();
}
} // namespace

auto ReadSinWallTexture(Bytes head, std::uint64_t fileSize) -> std::optional<SinWallTexture>
{
    if (head.size() < SinWallHeaderSize || fileSize < SinWallHeaderSize ||
        std::ranges::find(head.first(64), std::byte{}) == head.first(64).end() ||
        std::ranges::find(head.subspan(1116, 64), std::byte{}) == head.subspan(1116, 64).end())
        return std::nullopt;

    const auto width = U32(head, 64), height = U32(head, 68);
    if (width == 0 || height == 0 || width > 4096 || height > 4096)
        return std::nullopt;

    SinWallTexture texture{};
    std::size_t end = SinWallHeaderSize;
    for (std::size_t i = 0; i < texture.Mips.size(); ++i)
    {
        const auto factor = 1U << i;
        const auto w = (width + factor - 1) / factor;
        const auto h = (height + factor - 1) / factor;
        const auto offset = U32(head, OffsetsOffset + i * 4);
        if (offset != end || offset > fileSize || std::size_t(w) * h > fileSize - offset)
            return std::nullopt;
        texture.Mips[i] = {w, h, offset};
        end = offset + std::size_t(w) * h;
    }
    if (fileSize < end || fileSize - end > 3)
        return std::nullopt;

    // The original GL_LoadSWL examines each RGB triplet and overwrites the
    // fourth palette byte with opacity, making exact magenta transparent.
    for (std::size_t i = 0; i < texture.Palette.size(); i += 4)
    {
        auto *color = texture.Palette.data() + i;
        for (std::size_t component = 0; component < 3; ++component)
            color[component] = std::to_integer<std::uint8_t>(head[PaletteOffset + i + component]);
        color[3] = color[0] == 255 && color[1] == 0 && color[2] == 255 ? 0 : 255;
    }
    texture.Report = MakeReport(head, texture, static_cast<std::size_t>(fileSize - end));
    return texture;
}

auto DecodeSinWallMip(Bytes bytes, const SinWallTexture &texture, std::size_t mipIndex) -> std::vector<std::uint8_t>
{
    if (mipIndex >= texture.Mips.size())
        return {};
    const auto &mip = texture.Mips[mipIndex];
    if (mip.Width == 0 || mip.Height == 0 || mip.Width > 4096 || mip.Height > 4096)
        return {};
    const auto count = std::size_t(mip.Width) * mip.Height;
    if (mip.Offset > bytes.size() || count > bytes.size() - mip.Offset)
        return {};

    std::vector<std::uint8_t> rgba(count * 4);
    for (std::size_t i = 0; i < count; ++i)
    {
        const auto index = std::to_integer<unsigned>(bytes[mip.Offset + i]);
        std::copy_n(texture.Palette.data() + index * 4, 4, rgba.data() + i * 4);
    }
    return rgba;
}
} // namespace Dud
