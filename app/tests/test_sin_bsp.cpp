// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at http://mozilla.org/MPL/2.0/.

#include "Core/Json.h"
#include "Core/PreviewWorker.h"
#include "Core/PsdDecoder.h"
#include "Core/SinBspScene.h"
#include "TestSupport.h"

#include <bit>
#include <cmath>
#include <cstring>

using namespace Dup::Core;

namespace
{
class Data
{
  public:
    auto U16(std::uint32_t value) -> Data &
    {
        return Raw({static_cast<char>(value), static_cast<char>(value >> 8)});
    }
    auto U32(std::uint32_t value) -> Data &
    {
        return U16(value & 0xffff).U16(value >> 16);
    }
    auto F32(std::initializer_list<float> values) -> Data &
    {
        for (const auto value : values)
            U32(std::bit_cast<std::uint32_t>(value));
        return *this;
    }
    auto Raw(const std::string &bytes) -> Data &
    {
        Text += bytes;
        return *this;
    }
    auto Pad(const std::string &bytes, std::size_t size) -> Data &
    {
        return Raw(bytes + std::string(size - bytes.size(), '\0'));
    }
    std::string Text;
};

auto AsBytes(const std::string &text) -> std::span<const std::byte>
{
    return std::as_bytes(std::span(text.data(), text.size()));
}

/// A lit floor of 32 x 16 units (3 x 2 light samples), and a brush model with the same shape, translucent and without light.
auto MakeMap(std::uint32_t lightOffset = 0, const std::string &brush = "glass") -> std::string
{
    std::array<Data, 20> lumps;
    lumps[0].Raw("{\n\"classname\" \"worldspawn\"\n\"message\" \"A map\"\n}\n{\n\"classname\" \"func_door\"\n\"model\" \"*1\"\n\"origin\" \"100 20 -5\"\n}\n"
                 "{\n\"origin\" \"1 2 3\"\n\"classname\" \"light\"\n}\n").Raw(std::string(1, '\0'));
    lumps[1].F32({0, 0, 1, 0}).U32(2);
    lumps[2].F32({0, 0, 0, 0, 16, 0, 32, 16, 0, 32, 0, 0});
    for (const auto &[name, flags, translucence] : {std::tuple{"A\\Floor", 0u, 0.0f}, std::tuple{brush.c_str(), 0u, 0.25f}, std::tuple{"sky", 4u, 0.0f}})
        lumps[5].F32({1, 0, 0, 0, 0, -1, 0, 0}).U32(flags).Pad(name, 64).U32(0xffffffff).F32({0, 0, 0, 0, 0, translucence, 1, 0, 1, 1, 1}).Pad("", 32);
    for (const std::uint32_t texture : {0u, 2u, 1u})
        lumps[6].U16(0).U16(0).U32(0).U16(4).U16(texture).Raw(texture == 0 ? std::string(1, '\0') + std::string(15, '\xff') : std::string(16, '\xff'))
            .U32(texture == 0 ? lightOffset : 0xffffffff).U32(0);
    for (int i = 0; i < 18; ++i)
        lumps[7].Raw(std::string(1, static_cast<char>(10 * i)));
    lumps[11].U32(0).U16(0).U16(1).U16(2).U16(1).U16(2).U16(3).U16(3).U16(0);
    lumps[12].U32(1).U32(static_cast<std::uint32_t>(-2)).U32(3).U32(4);
    lumps[13].F32({0, 0, 0, 32, 16, 0, 0, 0, 0}).U32(0).U32(0).U32(2);
    lumps[13].F32({0, 0, 0, 32, 16, 0, 0, 0, 0}).U32(0).U32(2).U32(1);
    Data map;
    map.Raw("RBSP").U32(1);
    std::uint32_t offset = 8 + 8 * 20;
    for (const auto &lump : lumps)
    {
        map.U32(offset).U32(static_cast<std::uint32_t>(lump.Text.size()));
        offset += static_cast<std::uint32_t>(lump.Text.size());
    }
    for (const auto &lump : lumps)
        map.Raw(lump.Text);
    return map.Text;
}

auto Resolver(std::vector<std::string> &asked) -> OofTextureResolver
{
    return [&asked](const std::string &name) -> std::shared_ptr<const DecodedImage> {
        asked.push_back(name);
        if (name == "textures/glass.swl")
            return {};
        return std::make_shared<const DecodedImage>(DecodedImage{64, 32, std::vector<std::uint8_t>(64 * 32 * 4, 200)});
    };
}
} // namespace

TEST_CASE("SiN maps decode to a textured and lit scene with their brush models in place")
{
    const auto map = MakeMap();
    std::vector<std::string> asked;
    const auto scene = DecodeSinBspScene(AsBytes(map), Resolver(asked));
    REQUIRE(scene);
    CHECK(asked == std::vector<std::string>{"textures/a/floor.swl", "textures/glass.swl"});
    CHECK(scene->InvisibleFaces == 1);
    CHECK(scene->LitFaces == 1);
    CHECK(scene->FoundTextures == 1);
    CHECK(scene->TextureCount == 2);
    REQUIRE(scene->Models.size() == 2);
    CHECK(scene->Models[1].Origin == std::array<float, 3>{100, -5, -20});
    const auto &rig = *scene->Rig;
    REQUIRE(rig.Parts.size() == 2);
    REQUIRE(rig.Positions.size() == 24);
    CHECK_FALSE(rig.Parts[0].FullBright);
    CHECK(rig.Parts[1].FullBright);
    CHECK(std::vector<float>(rig.Positions.begin() + 6, rig.Positions.begin() + 9) == std::vector<float>{32, 0, -16});
    CHECK(std::vector<float>(rig.Positions.begin() + 18, rig.Positions.begin() + 21) == std::vector<float>{132, -5, -36});
    CHECK(rig.Uvs[4] == 0.5f);  // 32 of 64 texels
    CHECK(rig.Uvs[5] == -0.5f); // -16 of 32 texels
    CHECK(rig.Indices == std::vector<std::uint32_t>{0, 2, 1, 0, 3, 2, 4, 6, 5, 4, 7, 6});

    // the corner at s = 32, t = -16 is the centre of the last sample of the first row
    const auto &light = *rig.Lightmap;
    const auto sample = [&](std::size_t vertex) {
        const auto x = rig.LightUvs[vertex * 2] * static_cast<float>(light.Width), y = rig.LightUvs[vertex * 2 + 1] * static_cast<float>(light.Height);
        CHECK(x - std::floor(x) == doctest::Approx(vertex < 4 ? 0.5 : 0.0));
        return static_cast<int>(light.Rgba[(static_cast<std::size_t>(y) * light.Width + static_cast<std::size_t>(x)) * 4]);
    };
    CHECK(sample(0) == 90);  // s = 0, t = 0: the second row
    CHECK(sample(2) == 60);
    CHECK(sample(4) == 255); // no light: white

    // the front (normal) and the order of the triangles agree
    CHECK(scene->Normals[1] == 1);
    const auto *p = rig.Positions.data();
    const auto *i = rig.Indices.data();
    const auto edge = [&](std::size_t to, std::size_t axis) { return p[i[to] * 3 + axis] - p[i[0] * 3 + axis]; };
    CHECK(edge(1, 2) * edge(2, 0) - edge(1, 0) * edge(2, 2) > 0);
}

TEST_CASE("SiN maps export to glTF with nodes for the brush models and the entities")
{
    const auto map = MakeMap();
    std::vector<std::string> asked;
    const auto scene = DecodeSinBspScene(AsBytes(map), Resolver(asked));
    REQUIRE(scene);
    const auto text = ExportSinBspGltf(*scene);
    const auto document = ParseJson(text);
    REQUIRE(document);
    const auto &nodes = document->Find("nodes")->Items;
    REQUIRE(nodes.size() == 3);
    CHECK(nodes[0].Find("extras")->Find("message")->Text == "A map");
    CHECK(nodes[1].Find("name")->Text == "func_door *1");
    CHECK(nodes[1].Find("translation")->Items.at(0).Number == 100);
    CHECK(nodes[2].Find("name")->Text == "light");
    CHECK(nodes[2].Find("mesh") == nullptr);
    CHECK(nodes[2].Find("translation")->Items.at(2).Number == -2);
    const auto &materials = document->Find("materials")->Items;
    REQUIRE(materials.size() == 2);
    CHECK(materials[1].Find("alphaMode")->Text == "BLEND");
    CHECK(materials[1].Find("pbrMetallicRoughness")->Find("baseColorFactor")->Items.at(3).Number == doctest::Approx(0.75));
    CHECK(materials[0].Find("occlusionTexture")->Find("texCoord")->Number == 1);

    // the reader of the viewer puts the nodes back in their place
    const auto rig = ParseRigGltf(text);
    REQUIRE(rig);
    CHECK(rig->Indices.size() == scene->Rig->Indices.size());
}

TEST_CASE("the volumes of SiN maps are nodes with bounds, not geometry")
{
    const auto map = MakeMap(0, "GENERIC/misc/trigger");
    const auto scene = DecodeSinBspScene(AsBytes(map));
    REQUIRE(scene);
    CHECK(scene->VolumeFaces == 1);
    CHECK(scene->Rig->Parts.size() == 1);
    CHECK(scene->Models.at(1).PartCount == 0);
    const auto document = ParseJson(ExportSinBspGltf(*scene));
    REQUIRE(document);
    const auto &node = document->Find("nodes")->Items.at(1);
    CHECK(node.Find("mesh") == nullptr);
    CHECK(node.Find("extras")->Find("classname")->Text == "func_door");
    CHECK(node.Find("extras")->Find("volumeMin")->Items.at(2).Number == -16);
    CHECK(node.Find("extras")->Find("volumeMax")->Items.at(0).Number == 32);
}

TEST_CASE("damaged SiN maps are rejected")
{
    CHECK_FALSE(DecodeSinBspScene(AsBytes(MakeMap(1))).has_value()); // the light samples pass the end of their lump
    const auto map = MakeMap();
    for (std::size_t size = 0; size < map.size(); size += 7)
        CHECK_FALSE(DecodeSinBspScene(AsBytes(map.substr(0, size))).has_value());
    // any damaged word gives a scene or nothing, never a read outside the map
    for (std::size_t at = 8; at + 4 <= map.size(); at += 4)
        for (const char value : {'\xff', '\x7f'})
        {
            auto copy = map;
            copy.replace(at, 4, 4, value);
            if (const auto scene = DecodeSinBspScene(AsBytes(copy)))
                (void)ExportSinBspGltf(*scene);
        }
}

TEST_CASE("the preview of a SiN map keeps its scene, report and entities")
{
    const auto map = MakeMap();
    const auto result = PreviewWorker::Prepare("maps/test.bsp", "SIN", AsBytes(map), static_cast<std::int64_t>(map.size()));
    CHECK(result.Kind == PreviewKind::RIG);
    CHECK(result.Map != nullptr);
    CHECK(result.ModelName == "maps/test");
    CHECK(result.MapEntities.find("func_door") != std::string::npos);
    CHECK(result.Message == "0 of 2 textures found");
}

TEST_CASE("text files closed with the end of file of DOS are text")
{
    const std::string text = "menulevel Main\r\n\x93quoted\x94\r\n\x1a\x1a";
    const auto result = PreviewWorker::Prepare("security1.tmp", "PLAINTEXT", AsBytes(text), static_cast<std::int64_t>(text.size()));
    CHECK(result.Kind == PreviewKind::TEXT);
    CHECK(result.Text == "menulevel Main\r\n\xe2\x80\x9cquoted\xe2\x80\x9d\r\n");
    const std::string inside = "menulevel\x1aMain\r\n";
    CHECK(PreviewWorker::Prepare("security1.tmp", "", AsBytes(inside), static_cast<std::int64_t>(inside.size())).Kind == PreviewKind::HEX);
}

TEST_CASE("PSD pictures give their composite and layers")
{
    const auto big = [](std::uint32_t value, int width) {
        std::string text;
        for (int shift = (width - 1) * 8; shift >= 0; shift -= 8)
            text += static_cast<char>(value >> shift);
        return text;
    };
    // one 1 x 1 layer at (1, 0), PackBits composite of 2 x 1 in RGB
    std::string layer = big(1, 2) + big(0, 4) + big(1, 4) + big(1, 4) + big(2, 4) + big(3, 2);
    for (int c = 0; c < 3; ++c)
        layer += big(static_cast<std::uint32_t>(c), 2) + big(3, 4);
    const std::string extra = big(0, 4) + big(0, 4) + std::string("\3Ink", 4);
    layer += "8BIMnorm" + std::string("\xff\0\0\0", 4) + big(static_cast<std::uint32_t>(extra.size()), 4) + extra;
    for (const char value : {'\x11', '\x22', '\x33'})
        layer += big(0, 2) + value;
    layer += std::string(layer.size() % 2, '\0');
    const std::string section = big(static_cast<std::uint32_t>(layer.size()), 4) + layer;
    std::string psd = "8BPS" + big(1, 2) + std::string(6, '\0') + big(3, 2) + big(1, 4) + big(2, 4) + big(8, 2) + big(3, 2) + big(0, 4) + big(0, 4) +
                      big(static_cast<std::uint32_t>(section.size()), 4) + section + big(1, 2) + big(2, 2) + big(3, 2) + big(2, 2);
    psd += std::string("\xff\x40", 2) + std::string("\x01\x50\x60", 3) + std::string("\xff\x70", 2);
    const auto image = DecodePsd(AsBytes(psd));
    REQUIRE(image);
    CHECK(image->Composite.Rgba == std::vector<std::uint8_t>{0x40, 0x50, 0x70, 255, 0x40, 0x60, 0x70, 255});
    REQUIRE(image->Layers.size() == 1);
    CHECK(image->Layers[0].Name == "Ink");
    CHECK(image->Layers[0].Left == 1);
    CHECK(image->Layers[0].Image.Rgba == std::vector<std::uint8_t>{0x11, 0x22, 0x33, 255});
    for (std::size_t size = 0; size < psd.size(); ++size)
        CHECK_FALSE(DecodePsd(AsBytes(psd.substr(0, size))).has_value());
    CHECK(PreviewWorker::Prepare("a.psd", "SIN", AsBytes(psd), static_cast<std::int64_t>(psd.size())).Kind == PreviewKind::IMAGE);
}
