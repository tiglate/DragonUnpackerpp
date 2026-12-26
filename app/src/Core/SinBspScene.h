// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at http://mozilla.org/MPL/2.0/.

#pragma once

#include "Core/OofRender.h"
#include "Core/RigModel.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace Dup::Core
{
/// One material of a map: the surfaces that share a texture, its flags and its translucence.
struct SinBspMaterial
{
    std::string Texture; // as stored in the map (without "textures/" and the extension)
    std::uint32_t Flags{0};
    float Translucence{0}; // 0 is opaque, 1 is clear
    std::shared_ptr<const DecodedImage> Image; // nullptr: not found
};

using SinEntity = std::vector<std::pair<std::string, std::string>>; // key and value, in the order of the map

/// The world (model 0) or a brush submodel (doors, triggers...).
struct SinBspModel
{
    std::string Name;
    std::array<float, 3> Origin{0, 0, 0}; // of its entity, in the Y-up axes of the scene
    std::optional<std::size_t> Entity;    // that uses it
    std::size_t FirstPart{0}; // into Rig->Parts
    std::size_t PartCount{0}; // 0 for the volumes (triggers): invisible faces, or only the textures of the editor for them
    std::array<float, 3> Min{0, 0, 0}, Max{0, 0, 0}; // stored bounds, from Origin
};

/// A complete map: textured and lit surfaces of every model, and the entities.
struct SinBspScene
{
    std::shared_ptr<const RigScene> Rig; // drawn by the viewer; every model in its place
    std::vector<float> Normals;          // x, y, z per vertex of Rig
    std::vector<std::size_t> PartMaterials; // per part of Rig
    std::vector<SinBspMaterial> Materials;
    std::vector<SinBspModel> Models;
    std::vector<SinEntity> Entities;
    std::size_t InvisibleFaces{0}; // sky and nodraw surfaces, not in the geometry
    std::size_t VolumeFaces{0}; // of the brush models that the game does not draw, not in the geometry either
    std::size_t LitFaces{0};
    std::size_t FoundTextures{0};
    std::size_t TextureCount{0};
};

/// The textures are asked to the resolver as "textures/name.swl" in lower case (an empty resolver: none is looked for).
/// The light of the first style of each face (the constant one) goes to one atlas. nullopt for damaged maps.
[[nodiscard]] auto DecodeSinBspScene(std::span<const std::byte> bytes, const OofTextureResolver &resolver = {}) -> std::optional<SinBspScene>;

[[nodiscard]] auto ParseSinEntities(std::string_view text) -> std::vector<SinEntity>;

/// Self-contained glTF 2.0: a node per brush model at the origin of its entity and an empty node per point entity, with the
/// keys of the entities in "extras"; the textures are the base colour and the light atlas is the occlusion texture (second UV set).
/// Empty when the map exceeds the limits of the export.
[[nodiscard]] auto ExportSinBspGltf(const SinBspScene &scene) -> std::string;
} // namespace Dup::Core
