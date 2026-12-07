// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at http://mozilla.org/MPL/2.0/.

#pragma once

#include <array>
#include <cstdint>
#include <string>

namespace Dud
{
struct SilverPalette
{
    std::array<uint8_t, 768> Colors;
    bool FromGame;
};

auto LoadSilverPalette(const std::string &path) -> SilverPalette;
} // namespace Dud
