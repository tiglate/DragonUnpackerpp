// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at http://mozilla.org/MPL/2.0/.

#include "Core/PsdDecoder.h"

#include <zlib.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cstring>
#include <iomanip>
#include <limits>
#include <locale>
#include <sstream>
#include <string_view>

namespace Dup::Core
{
namespace
{
using Bytes = std::span<const std::byte>;
constexpr std::size_t MaxPixels = 16U * 1024 * 1024;
constexpr std::size_t MaxChannelBytes = 128U * 1024 * 1024;
constexpr std::uint32_t MaxDimension = 16384;
struct InvalidPsd {};

void Require(bool valid)
{
    if (!valid)
        throw InvalidPsd{};
}

struct Reader
{
    Bytes Remaining;

    auto Take(std::size_t length) -> Bytes
    {
        Require(length <= Remaining.size());
        const auto result = Remaining.first(length);
        Remaining = Remaining.subspan(length);
        return result;
    }

    auto Number(std::size_t width) -> std::uint32_t
    {
        std::uint32_t result = 0;
        for (const auto byte : Take(width))
            result = (result << 8) | std::to_integer<std::uint32_t>(byte);
        return result;
    }

    auto Text(std::size_t length) -> std::string
    {
        const auto bytes = Take(length);
        return {reinterpret_cast<const char *>(bytes.data()), bytes.size()};
    }

    auto Block() -> Reader
    {
        return {Take(Number(4))};
    }

    auto Pascal(std::size_t alignment) -> std::string
    {
        const auto length = Number(1);
        auto result = Text(length);
        Take((alignment - (length + 1) % alignment) % alignment);
        return result;
    }
};

void Quote(std::ostream &out, std::string_view value)
{
    out << '"';
    for (const unsigned char c : value)
    {
        if (c == '"' || c == '\\')
            out << '\\' << c;
        else if (c < 32 || c >= 127)
            out << "\\u00" << std::hex << std::setfill('0') << std::setw(2) << unsigned(c) << std::dec;
        else
            out << c;
    }
    out << '"';
}

void PackBits(Bytes packed, std::span<std::uint8_t> line)
{
    Reader row{packed};
    std::size_t position = 0;
    while (position < line.size())
    {
        const auto code = row.Number(1);
        if (code < 128)
        {
            const std::size_t count = code + 1;
            Require(count <= line.size() - position);
            const auto data = row.Take(count);
            std::memcpy(line.data() + position, data.data(), count);
            position += count;
        }
        else if (code > 128)
        {
            const std::size_t count = 257 - code;
            Require(count <= line.size() - position);
            std::fill_n(line.data() + position, count, static_cast<std::uint8_t>(row.Number(1)));
            position += count;
        }
        // Code 128 is a no-op. Reader::Number always consumes a byte.
    }
    // A trailing no-op or one zero pad may appear after a complete row.
    const auto rest = row.Remaining;
    Require(std::ranges::all_of(rest, [](std::byte b) { return b == std::byte{128}; }) ||
            (rest.size() == 1 && rest.front() == std::byte{}));
}

auto PlanePixels(std::uint32_t width, std::uint32_t height) -> std::size_t
{
    Require(width <= MaxDimension && height <= MaxDimension && std::size_t(width) * height <= MaxPixels);
    return std::size_t(width) * height;
}

auto DecodePlanes(Reader &reader, std::uint32_t width, std::uint32_t height,
                  std::uint32_t channels, std::uint32_t compression) -> std::vector<std::uint8_t>
{
    const auto pixels = PlanePixels(width, height);
    Require(channels > 0 && channels <= 56 && pixels <= MaxChannelBytes / channels);
    std::vector<std::uint8_t> output(pixels * channels);
    if (output.empty())
        return output;
    switch (compression)
    {
    case 0:
    {
        const auto bytes = reader.Take(output.size());
        std::memcpy(output.data(), bytes.data(), output.size());
        break;
    }
    case 1:
    {
        Reader lengths{reader.Take(std::size_t(height) * channels * 2)};
        for (std::size_t row = 0; row < std::size_t(height) * channels; ++row)
            PackBits(reader.Take(lengths.Number(2)), std::span(output).subspan(row * width, width));
        break;
    }
    case 2:
    case 3:
    {
        Require(reader.Remaining.size() <= std::numeric_limits<uLong>::max());
        auto length = static_cast<uLongf>(output.size());
        auto packedLength = static_cast<uLong>(reader.Remaining.size());
        Require(uncompress2(output.data(), &length, reinterpret_cast<const Bytef *>(reader.Remaining.data()), &packedLength) == Z_OK &&
                length == output.size());
        reader.Take(packedLength);
        if (compression == 3)
        {
            for (std::size_t row = 0; row < std::size_t(height) * channels; ++row)
                for (std::size_t x = 1; x < width; ++x)
                    output[row * width + x] = static_cast<std::uint8_t>(output[row * width + x] + output[row * width + x - 1]);
        }
        break;
    }
    default:
        throw InvalidPsd{};
    }
    return output;
}

struct Channel
{
    std::int16_t Id;
    std::uint32_t Length;
    std::optional<std::uint32_t> Compression;
    bool Decoded{false};
};

struct LayerRecord
{
    PsdLayer Layer;
    std::uint32_t Width, Height;
    std::string Blend;
    std::uint32_t Opacity, Clipping, Flags;
    std::size_t MaskBytes, BlendRangeBytes;
    std::vector<std::pair<std::string, std::size_t>> AdditionalData;
    std::vector<Channel> Channels;
};

auto ReadLayer(Reader &reader) -> LayerRecord
{
    LayerRecord result{};
    const auto top = std::bit_cast<std::int32_t>(reader.Number(4));
    const auto left = std::bit_cast<std::int32_t>(reader.Number(4));
    const auto bottom = std::bit_cast<std::int32_t>(reader.Number(4));
    const auto right = std::bit_cast<std::int32_t>(reader.Number(4));
    const auto width = std::int64_t(right) - left, height = std::int64_t(bottom) - top;
    Require(width >= 0 && height >= 0 && width <= MaxDimension && height <= MaxDimension);
    result.Layer.Left = left;
    result.Layer.Top = top;
    result.Width = static_cast<std::uint32_t>(width);
    result.Height = static_cast<std::uint32_t>(height);
    const auto count = reader.Number(2);
    Require(count <= 56);
    for (std::uint32_t c = 0; c < count; ++c)
    {
        const auto id = std::bit_cast<std::int16_t>(static_cast<std::uint16_t>(reader.Number(2)));
        const auto length = reader.Number(4);
        result.Channels.push_back({id, length, std::nullopt, false});
    }
    Require(reader.Text(4) == "8BIM");
    result.Blend = reader.Text(4);
    result.Opacity = reader.Number(1);
    result.Clipping = reader.Number(1);
    result.Flags = reader.Number(1);
    reader.Take(1);
    auto extra = reader.Block();
    result.MaskBytes = extra.Block().Remaining.size();
    result.BlendRangeBytes = extra.Block().Remaining.size();
    result.Layer.Name = extra.Pascal(4);
    while (!extra.Remaining.empty())
    {
        const auto signature = extra.Text(4);
        Require(signature == "8BIM" || signature == "8B64");
        auto key = extra.Text(4);
        const auto length = extra.Number(4);
        extra.Take(length);
        extra.Take(length & 1);
        result.AdditionalData.emplace_back(std::move(key), length);
    }
    return result;
}

void ReadLayerPixels(Reader &reader, LayerRecord &layer, std::size_t &remainingPixels)
{
    const auto pixels = PlanePixels(layer.Width, layer.Height);
    Require(pixels <= remainingPixels);
    remainingPixels -= pixels;
    DecodedImage image{layer.Width, layer.Height, std::vector<std::uint8_t>(pixels * 4, 255)};
    std::array<bool, 4> present{};
    for (auto &channel : layer.Channels)
    {
        Reader data{reader.Take(channel.Length)};
        if (data.Remaining.empty())
            continue;
        channel.Compression = data.Number(2);
        const auto component = channel.Id == -1 ? 3 : channel.Id;
        if (component < 0 || component > 3 || channel.Id == 3)
            continue; // layer mask channels use different rectangles
        Require(!present[component]);
        auto plane = DecodePlanes(data, layer.Width, layer.Height, 1, *channel.Compression);
        Require(data.Remaining.size() <= 1);
        for (std::size_t i = 0; i < pixels; ++i)
            image.Rgba[i * 4 + component] = plane[i];
        channel.Decoded = true;
        present[component] = true;
    }
    // Adjustment layers and group markers need not contain raster color channels.
    if (pixels && present[0] && present[1] && present[2])
        layer.Layer.Image = std::move(image);
}

void WriteResources(std::ostream &out, Reader resources)
{
    out << "\n  \"resources\": [";
    bool comma = false;
    while (!resources.Remaining.empty())
    {
        Require(resources.Text(4) == "8BIM");
        const auto id = resources.Number(2);
        const auto name = resources.Pascal(2);
        const auto length = resources.Number(4);
        resources.Take(length);
        resources.Take(length & 1);
        if (comma)
            out << ',';
        comma = true;
        out << "\n    {\"id\": " << id << ", \"name\": ";
        Quote(out, name);
        out << ", \"size\": " << length << '}';
    }
    out << "\n  ],";
}

void WriteLayer(std::ostream &out, const LayerRecord &layer)
{
    out << "\n    {\"name\": ";
    Quote(out, layer.Layer.Name);
    out << ", \"left\": " << layer.Layer.Left << ", \"top\": " << layer.Layer.Top
        << ", \"width\": " << layer.Width << ", \"height\": " << layer.Height << ", \"blendMode\": ";
    Quote(out, layer.Blend);
    out << ", \"opacity\": " << layer.Opacity << ", \"clipping\": " << layer.Clipping
        << ", \"flags\": " << layer.Flags << ", \"visible\": " << ((layer.Flags & 2) ? "false" : "true")
        << ", \"maskBytes\": " << layer.MaskBytes << ", \"blendRangeBytes\": " << layer.BlendRangeBytes
        << ", \"rasterDecoded\": " << (!layer.Layer.Image.Rgba.empty() ? "true" : "false")
        << ", \"channels\": [";
    bool comma = false;
    for (const auto &channel : layer.Channels)
    {
        if (comma)
            out << ", ";
        comma = true;
        out << "{\"id\": " << channel.Id << ", \"length\": " << channel.Length << ", \"compression\": ";
        if (channel.Compression)
            out << *channel.Compression;
        else
            out << "null";
        out << ", \"decoded\": " << (channel.Decoded ? "true" : "false") << '}';
    }
    out << "], \"additionalData\": [";
    comma = false;
    for (const auto &[key, size] : layer.AdditionalData)
    {
        if (comma)
            out << ", ";
        comma = true;
        out << "{\"key\": ";
        Quote(out, key);
        out << ", \"size\": " << size << '}';
    }
    out << "]}";
}
} // namespace

auto DecodePsd(std::span<const std::byte> bytes) -> std::optional<PsdImage>
{
    try
    {
        Reader file{bytes};
        Require(file.Text(4) == "8BPS" && file.Number(2) == 1 && file.Number(4) == 0 && file.Number(2) == 0);
        const auto channels = file.Number(2);
        const auto height = file.Number(4), width = file.Number(4);
        Require(file.Number(2) == 8 && file.Number(2) == 3 && channels >= 3 && channels <= 56 && width && height);
        const auto pixels = PlanePixels(width, height);

        PsdImage result;
        std::ostringstream report;
        report.imbue(std::locale::classic());
        report << "{\n  \"format\": \"PSD\",\n  \"version\": 1,\n  \"width\": " << width
               << ",\n  \"height\": " << height << ",\n  \"depth\": 8,\n  \"colorMode\": \"RGB\",\n  \"channelCount\": " << channels << ',';
        file.Block(); // color mode data
        WriteResources(report, file.Block());
        auto layerMask = file.Block();
        bool mergedTransparency = false;
        std::vector<LayerRecord> layers;
        std::size_t remainingPixels = MaxPixels - pixels;
        if (!layerMask.Remaining.empty())
        {
            auto layerInfo = layerMask.Block();
            if (!layerInfo.Remaining.empty())
            {
                const auto count = std::bit_cast<std::int16_t>(static_cast<std::uint16_t>(layerInfo.Number(2)));
                const auto layerCount = count < 0 ? -std::int32_t(count) : std::int32_t(count);
                mergedTransparency = count < 0;
                Require(layerCount <= 4096);
                for (std::int32_t i = 0; i < layerCount; ++i)
                    layers.push_back(ReadLayer(layerInfo));
                for (auto &layer : layers)
                    ReadLayerPixels(layerInfo, layer, remainingPixels);
                Require(layerInfo.Remaining.size() <= 1);
            }
        }
        report << "\n  \"mergedTransparency\": " << (mergedTransparency ? "true" : "false")
               << ",\n  \"firstExtraChannelUsedAsAlpha\": " << (channels > 3 ? "true" : "false")
               << ",\n  \"globalMaskAndAdditionalLayerBytes\": " << layerMask.Remaining.size()
               << ",\n  \"layers\": [";
        bool comma = false;
        for (auto &layer : layers)
        {
            if (comma)
                report << ',';
            comma = true;
            WriteLayer(report, layer);
            result.Layers.push_back(std::move(layer.Layer));
        }
        const auto compression = file.Number(2);
        report << "\n  ],\n  \"compositeCompression\": " << compression << "\n}\n";
        auto planar = DecodePlanes(file, width, height, channels, compression);
        Require(file.Remaining.empty());
        result.Composite = {width, height, std::vector<std::uint8_t>(pixels * 4, 255)};
        const auto rgbaChannels = std::min(channels, 4U);
        for (std::size_t i = 0; i < pixels; ++i)
            for (std::uint32_t c = 0; c < rgbaChannels; ++c)
                result.Composite.Rgba[i * 4 + c] = planar[c * pixels + i];
        Require(channels <= 4 || pixels <= remainingPixels / (channels - 4));
        for (std::uint32_t c = 4; c < channels; ++c)
        {
            DecodedImage image{width, height, std::vector<std::uint8_t>(pixels * 4, 255)};
            for (std::size_t i = 0; i < pixels; ++i)
                std::fill_n(image.Rgba.data() + i * 4, 3, planar[c * pixels + i]);
            result.ExtraChannels.push_back(std::move(image));
        }
        result.Report = std::move(report).str();
        return result;
    }
    catch (const InvalidPsd &)
    {
        return std::nullopt;
    }
}
} // namespace Dup::Core
