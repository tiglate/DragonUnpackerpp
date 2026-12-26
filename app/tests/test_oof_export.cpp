// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at http://mozilla.org/MPL/2.0/.

#include "Core/Json.h"
#include "Core/OofExport.h"
#include "Core/OofRender.h"
#include "Core/RigModel.h"
#include "TestSupport.h"

using namespace Dup::Core;

namespace
{
auto Example() -> OofScene
{
    auto model = std::make_shared<OofModel>();
    model->RawVersion = 2300;
    model->Textures = {"skin"};
    model->Subobjects.resize(2);
    model->Subobjects[0].Name = "parent";
    model->Subobjects[0].Offset = {10, 0, 2};
    auto &child = model->Subobjects[1];
    child.Parent = 0;
    child.Name = "body";
    child.Offset = {0, 2, 3};
    child.Positions = {{0, 0, 1}, {1, 0, 1}, {0, 1, 1}};
    child.Normals = {{0, 0, 2}, {0, 0, 2}, {0, 0, 2}};
    child.Alpha = {1, 0.5f, 1};
    OofFace face;
    face.Texture = 0;
    face.Corners = {{0, 0, 0.25f}, {1, 1, 0.5f}, {2, 0, 1}};
    child.Faces = {face};
    OofScene scene;
    scene.Model = std::move(model);
    scene.Materials.push_back({"skin", std::make_shared<const DecodedImage>(DecodedImage{1, 1, {16, 32, 64, 255}})});
    return scene;
}
} // namespace

TEST_CASE("OOF glTF preserves node hierarchy, UVs, mirrored geometry and embedded textures")
{
    const auto scene = Example();
    const auto text = ExportOofGltf(scene);
    const auto document = ParseJson(text);
    REQUIRE(document);
    const auto &nodes = document->Find("nodes")->Items;
    REQUIRE(nodes.size() == 2);
    CHECK(nodes[0].Find("children")->Items.at(0).Number == 1);
    CHECK(nodes[1].Find("translation")->Items.at(2).Number == -3);
    const auto &primitive = document->Find("meshes")->Items.at(0).Find("primitives")->Items.at(0);
    const auto *attributes = primitive.Find("attributes");
    REQUIRE(attributes != nullptr);
    CHECK(attributes->Find("NORMAL") != nullptr);
    CHECK(attributes->Find("COLOR_0") != nullptr);
    CHECK(document->Find("materials")->Items.at(0).Find("alphaMode")->Text == "BLEND");

    const auto roundTrip = ParseRigGltf(text);
    REQUIRE(roundTrip);
    CHECK(roundTrip->Positions == std::vector<float>{10, 2, -6, 11, 2, -6, 10, 3, -6});
    CHECK(roundTrip->Uvs == std::vector<float>{0, 0.25f, 1, 0.5f, 0, 1});
    CHECK(roundTrip->Indices == std::vector<std::uint32_t>{0, 2, 1});
    REQUIRE(roundTrip->Parts.at(0).Texture);
    CHECK(roundTrip->Parts.at(0).Texture->Rgba == scene.Materials.at(0).Image->Rgba);
}

TEST_CASE("OOF glTF exports sampled rigid animation and preserves source keys")
{
    auto scene = Example();
    auto model = std::make_shared<OofModel>(*scene.Model);
    model->Rotation.resize(2);
    model->Rotation[1].Keys = {{0, {0, 1, 0}, 0}, {0, {0, 1, 0}, 16384}};
    model->Position.resize(2);
    model->Position[1].Keys = {{0, {0, 0, 0}}, {0, {0, 0, 4}}};
    scene.Model = std::move(model);
    const auto document = ParseJson(ExportOofGltf(scene));
    REQUIRE(document);
    const auto &extra = *document->Find("nodes")->Items.at(1).Find("extras");
    CHECK(extra.Find("sourceRotation")->Find("keys")->Items.at(1).Find("angle")->Number == 16384);
    const auto &animation = document->Find("animations")->Items.at(0);
    const auto &channels = animation.Find("channels")->Items;
    REQUIRE(channels.size() == 2);
    CHECK(channels[0].Find("target")->Find("node")->Number == 1);
    CHECK(channels[0].Find("target")->Find("path")->Text == "rotation");
    CHECK(channels[1].Find("target")->Find("path")->Text == "translation");
    const auto &samplers = animation.Find("samplers")->Items;
    const auto &accessors = document->Find("accessors")->Items;
    const auto &time = accessors.at(static_cast<std::size_t>(samplers[0].Find("input")->Number));
    CHECK(time.Find("max")->Items.at(0).Number == 4);
    CHECK(time.Find("count")->Number >= 121);
    const auto &rotation = accessors.at(static_cast<std::size_t>(samplers[0].Find("output")->Number));
    CHECK(rotation.Find("type")->Text == "VEC4");
    CHECK(rotation.Find("count")->Number == time.Find("count")->Number);
}

TEST_CASE("OOF glTF rejects malformed hierarchy and vertex indices")
{
    auto scene = Example();
    auto model = std::make_shared<OofModel>(*scene.Model);
    model->Subobjects[0].Parent = 1;
    scene.Model = model;
    CHECK(ExportOofGltf(scene).empty());
    model->Subobjects[0].Parent = -1;
    model->Subobjects[1].Faces[0].Corners[2].Vertex = 3;
    CHECK(ExportOofGltf(scene).empty());
}
