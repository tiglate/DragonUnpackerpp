// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at http://mozilla.org/MPL/2.0/.

#pragma once

#include <cstdint>
#include <span>
#include <string>

namespace Dud
{
struct SilverScriptText
{
    std::string Script;
    std::string Data;
    std::string Animations;
    std::string EntryPoints;
    std::string Relocations;
};

auto DecodeSilverScript(std::span<const uint32_t> code, std::span<const uint8_t> data,
                        std::span<const uint32_t> entries, std::span<const uint32_t> relocations) -> SilverScriptText;
} // namespace Dud
