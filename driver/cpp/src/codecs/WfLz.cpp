// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at http://mozilla.org/MPL/2.0/.

#include "codecs/WfLz.h"

#include <cstring>

namespace Dud
{
namespace
{
auto ReadLe32(const uint8_t *bytes) -> uint32_t
{
    return uint32_t{bytes[0]} | uint32_t{bytes[1]} << 8 | uint32_t{bytes[2]} << 16 | uint32_t{bytes[3]} << 24;
}
} // namespace

auto ReadWfLzHeader(std::span<const uint8_t> source) -> std::optional<WfLzHeader>
{
    if (source.size() < WfLzHeaderSize || std::memcmp(source.data(), "WFLZ", 4) != 0 ||
        source[12] != 0 || source[13] != 0 || source[14] != 0)
        return std::nullopt;
    const auto packed = ReadLe32(source.data() + 4);
    if (packed < 4)
        return std::nullopt;
    return WfLzHeader{packed, ReadLe32(source.data() + 8)};
}

auto DecodeWfLz(std::span<const uint8_t> source, std::span<uint8_t> destination) -> bool
{
    const auto header = ReadWfLzHeader(source);
    if (!header || header->PackedSize != source.size() - WfLzHeaderSize ||
        header->UnpackedSize != destination.size())
        return false;

    // The header supplies the first literal count. Each later block optionally
    // copies a back-reference, then supplies the literal count for the next run.
    auto input = WfLzHeaderSize;
    std::size_t output = 0;
    std::size_t literals = source[15];
    for (;;)
    {
        if (literals > source.size() - input || source.size() - input - literals < 4 ||
            literals > destination.size() - output)
            return false;
        if (literals != 0)
            std::memcpy(destination.data() + output, source.data() + input, literals);
        input += literals;
        output += literals;

        const auto distance = std::size_t{source[input]} | std::size_t{source[input + 1]} << 8;
        const auto lengthCode = source[input + 2];
        literals = source[input + 3];
        input += 4;
        if (distance == 0 && lengthCode == 0 && literals == 0)
            return input == source.size() && output == destination.size();
        if (lengthCode == 0)
            continue;

        const auto length = std::size_t{lengthCode} + 4;
        if (distance == 0 || distance > output || length > destination.size() - output)
            return false;
        for (std::size_t i = 0; i < length; ++i, ++output)
            destination[output] = destination[output - distance];
    }
}
} // namespace Dud
