// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at http://mozilla.org/MPL/2.0/.

#pragma once

#include "Core/ObjParser.h"

#include <cstddef>
#include <span>
#include <string>

namespace Dup::Core
{
struct SinBsp
{
    Mesh Geometry;        // static world surfaces, in the viewer's Y-up coordinate system
    std::string Entities; // text of the BSP's entity lump, without its terminating NUL
    std::string Report;   // JSON summary of the directory and decoded geometry
};

[[nodiscard]] auto IsSinBsp(std::span<const std::byte> bytes) -> bool;
[[nodiscard]] auto DecodeSinBsp(std::span<const std::byte> bytes) -> std::optional<SinBsp>;
} // namespace Dup::Core
