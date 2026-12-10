// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at http://mozilla.org/MPL/2.0/.

#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>

namespace Dud
{
constexpr std::size_t Dm2ProbeBytes = 8 * 1024;
constexpr std::size_t Dm2ReportBytes = 64 * 1024 * 1024;

/// Inspect the first packet's server data. The complete recording is not required.
auto ProbeDm2(std::span<const std::byte> head, std::uint64_t fileSize) -> std::optional<int>;
/// Describe packet boundaries, startup config strings, and frame headers. A valid
/// prefix may produce a partial report if the rest is damaged or unavailable.
auto DescribeDm2(std::span<const std::byte> bytes, std::uint64_t fileSize) -> std::optional<std::string>;
} // namespace Dud
