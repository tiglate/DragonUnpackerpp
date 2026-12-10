// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at http://mozilla.org/MPL/2.0/.

#include "Core/Json.h"
#include "Core/RigModel.h"
#include "Core/SinExport.h"
#include "TestSupport.h"

using namespace Dup::Core;

namespace
{
auto AnimationScene() -> RigScene
{
    RigScene scene;
    scene.Positions = {0, 0, 0, 1, 0, 0, 0, 1, 0};
    scene.Uvs = {0, 0.25f, 1, 0, 0, 1};
    scene.Indices = {0, 1, 2};
    scene.Parts.resize(1);
    scene.Parts.front().IndexCount = 3;
    scene.Parts.front().Texture = std::make_shared<const DecodedImage>(DecodedImage{1, 1, {32, 64, 96, 128}});
    scene.VertexFrames = {{0, scene.Positions}, {0.25f, scene.Positions}, {0.5f, scene.Positions}};
    scene.VertexFrames[1].Positions[0] = 1;
    scene.VertexFrames[2].Positions[2] = 2;
    scene.VertexDuration = 0.75;
    return scene;
}
} // namespace

TEST_CASE("SiN OBJ exports an interpolated pose and bottom-origin UVs")
{
    const auto scene = AnimationScene();
    const auto obj = ExportSinObj(scene, 0.125);
    CHECK(obj.find("v 0.5 0 0\n") != std::string::npos);
    CHECK(obj.find("vt 0 0.75\n") != std::string::npos);
    CHECK(obj.find("f 1/1 2/2 3/3\n") != std::string::npos);
}

TEST_CASE("SiN glTF embeds the skin and uses sparse weight animation")
{
    const auto scene = AnimationScene();
    const auto text = ExportSinGltf(scene);
    const auto parsed = ParseJson(text);
    REQUIRE(parsed.has_value());
    REQUIRE(parsed->Find("meshes") != nullptr);
    const auto &primitive = parsed->Find("meshes")->Items.at(0).Find("primitives")->Items.at(0);
    REQUIRE(primitive.Find("targets") != nullptr);
    CHECK(primitive.Find("targets")->Items.size() == 2);
    REQUIRE(parsed->Find("animations") != nullptr);
    const auto &animation = parsed->Find("animations")->Items.at(0);
    const auto &sampler = animation.Find("samplers")->Items.at(0);
    const auto &accessors = parsed->Find("accessors")->Items;
    const auto &times = accessors.at(static_cast<std::size_t>(sampler.Find("input")->Number));
    const auto &weights = accessors.at(static_cast<std::size_t>(sampler.Find("output")->Number));
    CHECK(times.Find("count")->Number == 4);
    CHECK(times.Find("max")->Items.at(0).Number == 0.75);
    CHECK(weights.Find("count")->Number == 8);
    CHECK(weights.Find("bufferView") == nullptr);
    REQUIRE(weights.Find("sparse") != nullptr);
    CHECK(weights.Find("sparse")->Find("count")->Number == 3);
    CHECK(parsed->Find("materials")->Items.at(0).Find("alphaMode")->Text == "BLEND");
    const auto roundTrip = ParseRigGltf(text);
    REQUIRE(roundTrip.has_value());
    REQUIRE(roundTrip->Parts.at(0).Texture != nullptr);
    CHECK(roundTrip->Parts.at(0).Texture->Rgba == scene.Parts.at(0).Texture->Rgba);
}

TEST_CASE("SiN exports reject invalid mesh indices and mismatched animation frames")
{
    auto scene = AnimationScene();
    scene.Indices[1] = 3;
    CHECK(ExportSinObj(scene, 0).empty());
    CHECK(ExportSinGltf(scene).empty());
    scene = AnimationScene();
    scene.VertexFrames.back().Positions.pop_back();
    CHECK(ExportSinObj(scene, 0).empty());
    CHECK(ExportSinGltf(scene).empty());
}
