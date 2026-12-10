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
constexpr std::size_t MilesPluginMaxBytes = 8U * 1024 * 1024;

enum class MilesPluginRole
{
    Filter,
    Codec,
    Provider3d,
    Plugin
};

/// Miles Sound System plugins (.flt filters, .asi codecs, .m3d 3D providers) are 32-bit Windows DLLs that export
/// _RIB_Main@8. That function registers RIB providers and interfaces with mss32.dll at run time: the names, entry
/// points, attributes, and preferences are built in code rather than a static table.
[[nodiscard]] auto IsMilesPluginExtension(std::string_view extension) -> bool;

/// Inspect the PE32 header and export directory to verify that the image is a 32-bit DLL exporting _RIB_Main@8.
[[nodiscard]] auto ProbeMilesPlugin(std::span<const std::byte> bytes,
                                    std::string_view fileName = {}) -> std::optional<MilesPluginRole>;

/// Run _RIB_Main (plus provider/sample attribute queries) in a bounded, sandboxed x86 interpreter and return a JSON
/// report describing the PE module, version resources, and registered RIB providers, interfaces, and defaults.
[[nodiscard]] auto DescribeMilesPlugin(std::span<const std::byte> bytes) -> std::optional<std::string>;
} // namespace Dud
