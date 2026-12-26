// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at http://mozilla.org/MPL/2.0/.

#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace Dud
{
constexpr std::size_t Dm2ProbeBytes = 8 * 1024;
constexpr std::size_t Dm2ReportBytes = 64 * 1024 * 1024;

/// Inspect the first packet's server data. The complete recording is not required.
auto ProbeDm2(std::span<const std::byte> head, std::uint64_t fileSize) -> std::optional<int>;
/// Describe packet boundaries, startup config strings, and frame headers. A valid
/// state: a JSON object that is added as "state". A valid
/// prefix may produce a partial report if the rest is damaged or unavailable.
auto DescribeDm2(std::span<const std::byte> bytes, std::uint64_t fileSize, std::string_view state = {}) -> std::optional<std::string>;
/// A JSON string from a text of one byte per character
void AppendJsonLatin1(std::string &out, std::string_view text);
} // namespace Dud
