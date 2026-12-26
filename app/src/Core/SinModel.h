// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at http://mozilla.org/MPL/2.0/.

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace Dup::Core
{
struct SinTriangle
{
    std::array<std::uint32_t, 3> Vertices;
    std::array<std::uint32_t, 3> Uvs;
};

/// Triangles with the same number in the file. A definition names a group by its number plus one.
struct SinGroup
{
    std::uint32_t Number{0};
    std::size_t FirstTriangle{0};
    std::size_t TriangleCount{0};
};

struct SinMesh
{
    std::size_t VertexCount{0};
    std::vector<std::array<float, 2>> Uvs;
    std::vector<SinTriangle> Triangles;
    std::vector<SinGroup> Groups;
};

struct SinPose
{
    float Time{0};
    std::vector<std::array<float, 3>> Positions;
};

struct SinAnimation
{
    float Duration{0};
    std::vector<SinPose> Frames;
};

/// SBM supplies topology and UVs. Use positions from a compatible SAM.
[[nodiscard]] auto ParseSinSbm(std::span<const std::byte> bytes) -> std::optional<SinMesh>;

/// SAM supplies decoded positions in SiN's coordinate system. Times are the
/// recorded values, including nonascending times in some shipped animations.
[[nodiscard]] auto ParseSinSam(std::span<const std::byte> bytes) -> std::optional<SinAnimation>;

/// JSON with what one of these files holds alone (for the parts whose companion is not in the game); empty when it is damaged.
[[nodiscard]] auto DescribeSinModelPart(std::span<const std::byte> bytes) -> std::string;
} // namespace Dup::Core
