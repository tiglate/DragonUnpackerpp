// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at http://mozilla.org/MPL/2.0/.

#include "Core/Json.h"
#include "Core/PreviewWorker.h"
#include "Core/RigModel.h"
#include "Core/RigRender.h"
#include "Dudi7/Driver.h"
#include "TestSupport.h"

#include <clocale>
#include <span>

using namespace Dup;
using namespace Dup::Core;

namespace
{
/// The glTF the driver makes of the skeletal model fixture (two limbs: limb 0 turned 90 degrees about z at (10, 0, 0),
/// limb 1 one unit along x in its frame), as text.
auto FixtureGltf(const char *file = "req_skel.mdl", const char *entry = "req_skel.gltf") -> std::string
{
    const auto driver = Dudi7::Driver::Load(Tests::PluginPath());
    const auto archive = driver->Open(Tests::Fixture(file));
    for (std::int64_t i = 0; i < archive->GetEntryCount(); ++i)
    {
        if (archive->GetEntry(i).Name == entry)
        {
            const auto bytes = archive->ExtractToMemory(i, 1U << 20);
            return std::string(reinterpret_cast<const char *>(bytes.data()), bytes.size());
        }
    }
    FAIL("the fixture has no glTF entry");
    return {};
}

void CheckFixtureScene(const RigScene &scene)
{
    REQUIRE(scene.Parent.size() == 2);
    CHECK(scene.Parent[0] == -1);
    CHECK(scene.Parent[1] == 0);
    REQUIRE(scene.Animations.size() == 1);
    CHECK(scene.Indices.size() == 6); // two triangles
    const auto pose = EvaluateRig(scene, -1, 0);
    CHECK(pose[0].O[0] == doctest::Approx(10.0));
    CHECK(pose[1].O[0] == doctest::Approx(10.0));
    CHECK(pose[1].O[1] == doctest::Approx(1.0));
    // the vertices (i, i * i, 0) of the file: vertex 3 belongs to limb 1 and ends at (1, 4, 0)
    bool found = false;
    for (std::size_t v = 0; v < scene.JointOf.size(); ++v)
    {
        if (scene.JointOf[v] != 1 || scene.Positions[v * 3] != 3.0f || scene.Positions[v * 3 + 1] != 9.0f)
        {
            continue;
        }
        const auto &j = pose[1];
        const double x = j.R[0] * 3 + j.R[1] * 9 + j.O[0];
        const double y = j.R[3] * 3 + j.R[4] * 9 + j.O[1];
        CHECK(x == doctest::Approx(1.0).epsilon(1e-5));
        CHECK(y == doctest::Approx(4.0).epsilon(1e-5));
        found = true;
    }
    CHECK(found);
}

// One right triangle with all UVs on the bottom-right texel of a 2 x 3 PNG.
// Its buffer also contains byte indices [2, 0, 1] and a spare out-of-range index.
auto StaticGltf() -> std::string
{
    return R"({
      "asset":{"version":"2.0"},"scene":1,"scenes":[{"nodes":[3]},{"nodes":[0]}],
      "nodes":[{"translation":[10,20,0],"scale":[2,3,1],"children":[1,2]},
               {"mesh":0,"matrix":[1,0,0,0,0,1,0,0,0,0,1,0,2,0,0,1]},
               {"mesh":0,"translation":[-2,0,0],"rotation":[0,0,1,0]},
               {"mesh":99}],
      "meshes":[{"primitives":[{"attributes":{"POSITION":0,"TEXCOORD_0":1},"material":0}]}],
      "materials":[{"pbrMetallicRoughness":{"baseColorTexture":{"index":0}}}],
      "textures":[{"source":0}],
      "images":[{"uri":"data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAIAAAADCAIAAAA2iEnWAAAAEUlEQVR4nGPgAAMGBPWBxwgACOcBp7psYT0AAAAASUVORK5CYII="}],
      "buffers":[{"byteLength":138,"uri":"data:application/octet-stream;base64,AAAAAAAAAAAAAAAAAAAAQAAAAAAAAAAAAAAAAAAAAEAAAAAAAABAPwAAYD8AAEA/AABgPwAAQD8AAGA/AgAB/4lQTkcNChoKAAAADUlIRFIAAAACAAAAAwgCAAAANohJ1gAAABFJREFUeJxj4AADBgT1gccIAAjnAae6bGE9AAAAAElFTkSuQmCC"}],
      "bufferViews":[{"buffer":0,"byteLength":36},{"buffer":0,"byteOffset":36,"byteLength":24},
                     {"buffer":0,"byteOffset":60,"byteLength":4},{"buffer":0,"byteOffset":64,"byteLength":74}],
      "accessors":[{"bufferView":0,"componentType":5126,"count":3,"type":"VEC3"},
                   {"bufferView":1,"componentType":5126,"count":3,"type":"VEC2"},
                   {"bufferView":2,"componentType":5121,"count":3,"type":"SCALAR"}]
    })";
}

auto Replace(std::string text, std::string_view from, std::string_view to) -> std::string
{
    const auto start = text.find(from);
    REQUIRE(start != std::string::npos);
    return text.replace(start, from.size(), to);
}
} // namespace

TEST_CASE("JSON: values, escapes, numbers, errors")
{
    const auto value = ParseJson(R"({"a":[1,-2.5e1,true,null,"xé\n"],"b":{"c":0.125}})");
    REQUIRE(value.has_value());
    const auto *a = value->Find("a");
    REQUIRE(a != nullptr);
    REQUIRE(a->Items.size() == 5);
    CHECK(a->Items[0].Number == 1.0);
    CHECK(a->Items[1].Number == -25.0);
    CHECK(a->Items[2].Boolean);
    CHECK(a->Items[4].Text == "x\xc3\xa9\n");
    CHECK(value->Find("b")->Find("c")->Number == 0.125);
    CHECK_FALSE(ParseJson("{\"a\":}").has_value());
    CHECK_FALSE(ParseJson("[1,2").has_value());
    CHECK_FALSE(ParseJson("[1] x").has_value());
    CHECK_FALSE(ParseJson(std::string(200, '[')).has_value()); // nested too deep
}

TEST_CASE("JSON: numbers do not depend on the locale of the program")
{
    const char *previous = std::setlocale(LC_NUMERIC, nullptr);
    const std::string saved = previous != nullptr ? previous : "C";
    bool changed = false;
    for (const char *name : {"pt_BR.UTF-8", "de_DE.UTF-8", "fr_FR.UTF-8", "pt_BR", "de_DE"})
    {
        if (std::setlocale(LC_NUMERIC, name) != nullptr)
        {
            changed = true;
            break;
        }
    }
    const auto value = ParseJson("[0.5, 3.88104153, -1.25e-2]");
    REQUIRE(value.has_value());
    CHECK(value->Items[0].Number == 0.5);
    CHECK(value->Items[1].Number == doctest::Approx(3.88104153));
    CHECK(value->Items[2].Number == doctest::Approx(-0.0125));
    if (changed)
    {
        // the driver is loaded into programs like this one: what it writes must not follow the locale either
        const auto scene = ParseRigGltf(FixtureGltf());
        CHECK(scene.has_value());
    }
    std::setlocale(LC_NUMERIC, saved.c_str());
}

TEST_CASE("Rig: the glTF of the skeletal model fixture is read and posed")
{
    const auto scene = ParseRigGltf(FixtureGltf());
    REQUIRE(scene.has_value());
    CheckFixtureScene(*scene);
}

TEST_CASE("Rig: the animation is sampled at its keys, constant tracks stay")
{
    const auto scene = ParseRigGltf(FixtureGltf());
    REQUIRE(scene.has_value());
    const auto at0 = EvaluateRig(*scene, 0, 0.0);
    const auto later = EvaluateRig(*scene, 0, 100.0); // clamped to the last key
    CHECK(at0[1].O[0] == doctest::Approx(10.0));
    CHECK(later[1].O[1] == doctest::Approx(1.0));
}

TEST_CASE("Rig: vertex frames interpolate and render without joints")
{
    RigScene scene;
    scene.Positions = {-0.9f, -0.2f, 0, -0.4f, -0.2f, 0, -0.65f, 0.2f, 0};
    scene.Uvs = {0, 0, 1, 0, 0, 1};
    scene.Indices = {0, 1, 2};
    const std::vector<float> later{0.4f, -0.2f, 0, 0.9f, -0.2f, 0, 0.65f, 0.2f, 0};
    scene.VertexFrames = {{0, scene.Positions}, {0.5f, later}};
    scene.VertexDuration = 1;

    CHECK(EvaluateRigVertices(scene, -1) == scene.Positions);
    CHECK(EvaluateRigVertices(scene, 1) == later);
    const auto middle = EvaluateRigVertices(scene, 0.25);
    REQUIRE(middle.size() == scene.Positions.size());
    CHECK(middle[0] == doctest::Approx(-0.25));
    CHECK(middle[1] == doctest::Approx(-0.2));
    CHECK(middle[6] == doctest::Approx(0));

    RigCamera camera;
    camera.Pitch = 0;
    const auto left = RenderRig(scene, {}, camera, 100, 100, {0, 0, 0}, nullptr, 0);
    const auto right = RenderRig(scene, {}, camera, 100, 100, {0, 0, 0}, nullptr, 0.75);
    CHECK(left.Rgba[(50 * 100 + 20) * 4] > 0);
    CHECK(right.Rgba[(50 * 100 + 20) * 4] == 0);
    CHECK(left.Rgba[(50 * 100 + 80) * 4] == 0);
    CHECK(right.Rgba[(50 * 100 + 80) * 4] > 0);
}

TEST_CASE("Rig: a texture is drawn over the model, a missing one gives gray, a wireframe is lines")
{
    const auto scene = ParseRigGltf(FixtureGltf());
    REQUIRE(scene.has_value());
    const auto pose = EvaluateRig(*scene, 0, 0.0);
    DecodedImage red;
    red.Width = 1;
    red.Height = 1;
    red.Rgba = {255, 0, 0, 255};
    RigCamera camera;
    const auto count = [](const DecodedImage &image, int r, int g, int b) {
        std::size_t n = 0;
        for (std::size_t i = 0; i + 3 < image.Rgba.size(); i += 4)
        {
            n += (image.Rgba[i] > r && image.Rgba[i + 1] < g && image.Rgba[i + 2] < b) ? 1 : 0;
        }
        return n;
    };
    const auto textured = RenderRig(*scene, pose, camera, 200, 200, {0, 0, 0}, &red);
    const auto gray = RenderRig(*scene, pose, camera, 200, 200, {0, 0, 0}, nullptr);
    CHECK(count(textured, 60, 20, 20) > 100); // red
    CHECK(count(gray, 60, 20, 20) == 0);
    camera.Wireframe = true;
    const auto lines = RenderRig(*scene, pose, camera, 200, 200, {0, 0, 0}, nullptr);
    std::size_t lit = 0;
    for (std::size_t i = 0; i < lines.Rgba.size(); i += 4)
    {
        lit += lines.Rgba[i] > 0 ? 1 : 0;
    }
    CHECK(lit > 20);
}

TEST_CASE("Rig: a level has one part per texture, each drawn with its own picture")
{
    // the level of the .jam fixture: two pieces with art slot 7, a triangle with slot 9
    const auto scene = ParseRigGltf(FixtureGltf("req_v2.jam", "level.gltf"));
    REQUIRE(scene.has_value());
    REQUIRE(scene->Parts.size() == 2);
    CHECK(scene->Parts[0].ArtSlot == 7);
    CHECK(scene->Parts[1].ArtSlot == 9);
    CHECK(scene->Parts[0].UvSize == doctest::Approx(128.0));
    CHECK(scene->Parts[0].IndexCount == 6);
    CHECK(scene->Parts[1].FirstIndex == 6);
    CHECK(scene->Parts[1].IndexCount == 3);
    const auto pose = EvaluateRig(*scene, -1, 0.0);
    DecodedImage red;
    red.Width = red.Height = 1;
    red.Rgba = {255, 0, 0, 255};
    DecodedImage blue;
    blue.Width = blue.Height = 1;
    blue.Rgba = {0, 0, 255, 255};
    RigCamera camera;
    camera.Pitch = 0.6;
    const auto image = RenderRig(*scene, pose, camera, 200, 200, {0, 0, 0}, std::vector<const DecodedImage *>{&red, &blue});
    std::size_t reds = 0;
    std::size_t blues = 0;
    for (std::size_t i = 0; i + 3 < image.Rgba.size(); i += 4)
    {
        reds += image.Rgba[i] > 60 && image.Rgba[i + 2] < 20 ? 1 : 0;
        blues += image.Rgba[i + 2] > 60 && image.Rgba[i] < 20 ? 1 : 0;
    }
    CHECK(reds > 100);
    CHECK(blues > 100);
}

TEST_CASE("Rig: the lightmaps of a level multiply its textures, and can be switched off")
{
    // the fixture level: the two pieces of the quad have a red and a green lightmap, the triangle none (white)
    const auto scene = ParseRigGltf(FixtureGltf("req_v2.jam", "level.gltf"));
    REQUIRE(scene.has_value());
    REQUIRE(scene->Lightmap != nullptr);
    CHECK(scene->LightUvs.size() == scene->Uvs.size());
    const auto pose = EvaluateRig(*scene, -1, 0.0);
    DecodedImage white;
    white.Width = white.Height = 1;
    white.Rgba = {255, 255, 255, 255};
    RigCamera camera;
    camera.Pitch = 1.2; // from above: the quad lies in the plane y = 0
    const std::vector<const DecodedImage *> textures{&white, &white};
    const auto count = [](const DecodedImage &image, int channel) {
        std::size_t n = 0;
        for (std::size_t i = 0; i + 3 < image.Rgba.size(); i += 4)
        {
            const int c[3] = {image.Rgba[i], image.Rgba[i + 1], image.Rgba[i + 2]};
            n += c[channel] > 150 && c[(channel + 1) % 3] < 40 && c[(channel + 2) % 3] < 40 ? 1 : 0;
        }
        return n;
    };
    const auto lit = RenderRig(*scene, pose, camera, 200, 200, {0, 0, 0}, textures);
    CHECK(count(lit, 0) > 500); // red
    CHECK(count(lit, 1) > 500); // green
    // the brightness multiplies the lightmaps: a grey texture lit by the red lightmap is brighter at 2x than at 1x
    DecodedImage grey;
    grey.Width = grey.Height = 1;
    grey.Rgba = {100, 100, 100, 255};
    const std::vector<const DecodedImage *> greys{&grey, &grey};
    const auto maxRed = [](const DecodedImage &image) {
        int best = 0;
        for (std::size_t i = 0; i + 3 < image.Rgba.size(); i += 4)
        {
            best = std::max(best, static_cast<int>(image.Rgba[i]));
        }
        return best;
    };
    camera.Brightness = 1.0;
    const int at1 = maxRed(RenderRig(*scene, pose, camera, 200, 200, {0, 0, 0}, greys));
    camera.Brightness = 2.0;
    const int at2 = maxRed(RenderRig(*scene, pose, camera, 200, 200, {0, 0, 0}, greys));
    CHECK(at1 == doctest::Approx(100).epsilon(0.05));
    CHECK(at2 == doctest::Approx(200).epsilon(0.05));
    camera.Lighting = false;
    const auto plain = RenderRig(*scene, pose, camera, 200, 200, {0, 0, 0}, textures);
    CHECK(count(plain, 0) == 0);
    CHECK(count(plain, 1) == 0);
}

TEST_CASE("Rig: the pan of the camera moves the drawing by that many pixels")
{
    const auto scene = ParseRigGltf(FixtureGltf());
    REQUIRE(scene.has_value());
    const auto pose = EvaluateRig(*scene, 0, 0.0);
    // the column of the leftmost drawn pixel
    const auto left = [](const DecodedImage &image) {
        for (std::uint32_t x = 0; x < image.Width; ++x)
        {
            for (std::uint32_t y = 0; y < image.Height; ++y)
            {
                if (image.Rgba[(static_cast<std::size_t>(y) * image.Width + x) * 4] > 0)
                {
                    return static_cast<int>(x);
                }
            }
        }
        return -1;
    };
    RigCamera camera;
    camera.Zoom = 0.5;
    const int before = left(RenderRig(*scene, pose, camera, 200, 200, {0, 0, 0}, nullptr));
    camera.PanX = 30;
    camera.PanY = -10;
    const int after = left(RenderRig(*scene, pose, camera, 200, 200, {0, 0, 0}, nullptr));
    REQUIRE(before >= 0);
    CHECK(after - before == 30);
}

TEST_CASE("Rig: invalid glTF files are refused")
{
    CHECK_FALSE(ParseRigGltf("not json").has_value());
    CHECK_FALSE(ParseRigGltf("{}").has_value());
    CHECK_FALSE(ParseRigGltf(R"({"buffers":[{"uri":"x.bin"}],"nodes":[],"skins":[],"meshes":[]})").has_value());
}

TEST_CASE("Static glTF previews embedded textures and applies the active scene's node transforms")
{
    const auto text = StaticGltf();
    const auto bytes = std::as_bytes(std::span(text.data(), text.size()));
    const auto preview = PreviewWorker::Prepare("silver.gltf", "SILVERCHR", bytes, text.size());
    REQUIRE(preview.Kind == PreviewKind::RIG);
    REQUIRE(preview.Rig != nullptr);
    const auto &scene = *preview.Rig;
    CHECK(scene.Static);
    CHECK(scene.Animations.empty());
    CHECK(scene.Indices == std::vector<std::uint32_t>{0, 1, 2, 3, 4, 5});
    CHECK(scene.Positions == std::vector<float>{6, 20, 0, 2, 20, 0, 6, 14, 0, 14, 20, 0, 18, 20, 0, 14, 26, 0});
    CHECK(scene.Center == std::array<double, 3>{10, 20, 0});
    CHECK(scene.Radius == 8);
    REQUIRE(scene.Parts.size() == 2);
    REQUIRE(scene.Parts[0].Texture != nullptr);
    CHECK(scene.Parts[0].Texture == scene.Parts[1].Texture);
    CHECK(scene.Parts[0].Texture->Width == 2);
    CHECK(scene.Parts[0].Texture->Height == 3);
    RigCamera camera;
    camera.Pitch = 0;
    const auto frame = RenderRig(scene, EvaluateRig(scene, -1, 0), camera, 80, 80, {0, 0, 0}, nullptr);
    const auto color = (45 * 80 + 20) * 4;
    CHECK(frame.Rgba[color] == 240);
    CHECK(frame.Rgba[color + 1] == 12);
    CHECK(frame.Rgba[color + 2] == 50);
}

TEST_CASE("Static glTF accepts triangle indices and PNGs stored in buffer views")
{
    auto source = Replace(StaticGltf(), R"("attributes":{"POSITION":0)", R"("indices":2,"mode":4,"attributes":{"POSITION":0)");
    source = Replace(source, R"("uri":"data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAIAAAADCAIAAAA2iEnWAAAAEUlEQVR4nGPgAAMGBPWBxwgACOcBp7psYT0AAAAASUVORK5CYII=")",
                     R"("bufferView":3,"mimeType":"image/png")");
    const auto scene = ParseRigGltf(source);
    REQUIRE(scene.has_value());
    CHECK(scene->Indices == std::vector<std::uint32_t>{2, 0, 1, 5, 3, 4});
    REQUIRE(scene->Parts[0].Texture != nullptr);
    CHECK(scene->Parts[0].Texture->Rgba[20] == 240);
    CHECK_FALSE(ParseRigGltf(Replace(source, R"("bufferView":2,"componentType":5121)", R"("bufferView":2,"byteOffset":1,"componentType":5121)")).has_value());
}

TEST_CASE("Static glTF rejects malformed topology, transforms and accessors")
{
    const auto source = StaticGltf();
    for (const auto &[from, to] : {
             std::pair<std::string_view, std::string_view>{R"("scene":1)", R"("scene":7)"},
             {R"("scene":1,)", ""},
             {R"("children":[1,2])", R"("children":[0])"},
             {R"("children":[1,2])", R"("children":[1,1])"},
             {R"("children":[1,2])", R"("children":[1,2.5])"},
             {R"("scale":[2,3,1])", R"("scale":[2,3,"x"])"},
             {R"("matrix":[1,0,0,0,0,1,0,0,0,0,1,0,2,0,0,1])", R"("matrix":[1])"},
             {R"("translation":[10,20,0])", R"("translation":[1e100,20,0])"},
             {R"("nodes":[0])", R"("nodes":[])"},
             {R"("mesh":0)", R"("mesh":-99)"},
             {R"("attributes":{"POSITION":0)", R"("mode":1,"attributes":{"POSITION":0)"},
             {R"("attributes":{"POSITION":0)", R"("indices":1,"attributes":{"POSITION":0)"},
             {R"("attributes":{"POSITION":0)", R"("indices":99,"attributes":{"POSITION":0)"},
             {R"("POSITION":0)", R"("POSITION":1)"},
             {R"("byteLength":36)", R"("byteLength":35)"},
             {R"("byteLength":36)", R"("byteLength":36,"byteStride":4)"},
             {R"("byteLength":36)", R"("byteLength":36,"byteOffset":-1)"},
             {R"("bufferView":0,"componentType":5126,"count":3)", R"("bufferView":0,"componentType":5126,"count":2)"}})
    {
        CAPTURE(from);
        CAPTURE(to);
        CHECK_FALSE(ParseRigGltf(Replace(source, from, to)).has_value());
    }
}

TEST_CASE("Static glTF shows geometry when the material is missing or its image cannot decode")
{
    const auto source = StaticGltf();
    const auto scene = ParseRigGltf(Replace(source, "iVBORw0KGgo", "?"));
    REQUIRE(scene.has_value());
    CHECK(scene->Parts[0].Texture == nullptr);
    CHECK(scene->Parts[1].Texture == nullptr);
    const auto noMaterial = ParseRigGltf(Replace(source, R"("material":0)", R"("material":4)"));
    REQUIRE(noMaterial.has_value());
    CHECK(noMaterial->Parts[0].Texture == nullptr);
}
