// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at http://mozilla.org/MPL/2.0/.

#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

namespace Dud
{
constexpr std::size_t WfLzHeaderSize = 16;

struct WfLzHeader
{
    uint32_t PackedSize; // bytes after the 16-byte header
    uint32_t UnpackedSize;
};

/// A single little-endian WFLZ stream.
auto ReadWfLzHeader(std::span<const uint8_t> source) -> std::optional<WfLzHeader>;
/// Source and destination must have exactly the declared sizes.
auto DecodeWfLz(std::span<const uint8_t> source, std::span<uint8_t> destination) -> bool;
} // namespace Dud
