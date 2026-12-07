// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at http://mozilla.org/MPL/2.0/.

#pragma once

#include <cstdint>
#include <vector>

namespace Dud
{
// The RGB data is width * height * 3 bytes in top-down row order.
auto EncodePng(const std::vector<uint8_t> &rgb, uint32_t width, uint32_t height) -> std::vector<uint8_t>;
// The RGBA data is width * height * 4 bytes in top-down row order.
auto EncodeRgbaPng(const std::vector<uint8_t> &rgba, uint32_t width, uint32_t height) -> std::vector<uint8_t>;
} // namespace Dud
