// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at http://mozilla.org/MPL/2.0/.

#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace Dud
{
class Reader;

struct SilverLevel
{
    struct Section
    {
        const char *Name;
        int64_t Offset;
        int64_t Size;
        int64_t Preview;
    };
    std::vector<std::pair<std::string, std::vector<uint8_t>>> Previews;
    std::array<Section, 7> Sections;
};

// Decode the seven sections of the unpacked level. Throws on an unrecognized layout.
auto ReadSilverLevel(Reader &file) -> SilverLevel;
} // namespace Dud
