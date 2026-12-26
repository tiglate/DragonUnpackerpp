// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at http://mozilla.org/MPL/2.0/.

// Bounded glTF 2.0 building blocks shared by the scene exporters of Core. Private to the .cpp files of the exporters.
#pragma once

#include "codecs/GltfWriter.h"

#include <bit>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace Dup::Core::Gltf
{
constexpr std::size_t MaxBinaryBytes = 128U * 1024U * 1024U;
inline constexpr int FloatComponent = 5126;
inline constexpr int UIntComponent = 5125;
inline constexpr int VertexBuffer = 34962;
inline constexpr int IndexBuffer = 34963;
struct ExportFailure {};

inline void Require(bool valid)
{
    if (!valid)
        throw ExportFailure{};
}

inline auto Quote(std::string_view value) -> std::string
{
    constexpr char Hex[] = "0123456789abcdef";
    std::string text{"\""};
    for (const unsigned char c : value)
    {
        if (c == '"' || c == '\\')
        {
            text += '\\';
            text += static_cast<char>(c);
        }
        else if (c < 32 || c >= 127)
        {
            text += "\\u00";
            text += Hex[c / 16];
            text += Hex[c % 16];
        }
        else
            text += static_cast<char>(c);
    }
    return text + '"';
}

inline auto Array(const std::vector<std::string> &items) -> std::string
{
    std::string text{"["};
    for (const auto &item : items)
    {
        if (text.size() > 1)
            text += ',';
        text += item;
    }
    return text + ']';
}

inline void CheckSpace(const Dud::GltfWriter &writer, std::size_t bytes)
{
    Require(bytes <= MaxBinaryBytes && writer._buffer.size() + 3 <= MaxBinaryBytes - bytes);
}

template <typename T>
auto Accessor(Dud::GltfWriter &writer, std::span<const T> data, int component, const char *type, std::size_t width,
              int target = 0, const double *lower = nullptr, const double *upper = nullptr) -> int
{
    Require(!data.empty() && data.size() % width == 0);
    CheckSpace(writer, data.size_bytes());
    if constexpr (std::endian::native == std::endian::little)
        return writer.Accessor(data.data(), data.size_bytes(), component, data.size() / width, type, lower, upper, width, target);
    else
    {
        // glTF binary values are always little-endian.
        std::vector<std::uint8_t> littleEndian;
        littleEndian.reserve(data.size_bytes());
        for (const auto value : data)
        {
            const auto word = std::bit_cast<std::uint32_t>(value);
            for (unsigned shift = 0; shift < 32; shift += 8)
                littleEndian.push_back(static_cast<std::uint8_t>(word >> shift));
        }
        return writer.Accessor(littleEndian.data(), littleEndian.size(), component, data.size() / width, type, lower, upper, width, target);
    }
}

inline auto Blob(Dud::GltfWriter &writer, std::span<const std::byte> bytes) -> std::size_t
{
    CheckSpace(writer, bytes.size());
    while (writer._buffer.size() % 4)
        writer._buffer.push_back(0);
    const auto offset = writer._buffer.size();
    const auto *source = reinterpret_cast<const std::uint8_t *>(bytes.data());
    writer._buffer.insert(writer._buffer.end(), source, source + bytes.size());
    writer._views.push_back("{\"buffer\":0,\"byteOffset\":" + std::to_string(offset) + ",\"byteLength\":" +
                            std::to_string(bytes.size()) + '}');
    return writer._views.size() - 1;
}
} // namespace Dup::Core::Gltf
