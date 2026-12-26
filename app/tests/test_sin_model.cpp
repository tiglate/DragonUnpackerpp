// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at http://mozilla.org/MPL/2.0/.

#include "Core/SinModel.h"
#include "Core/SinArchiveModels.h"
#include "TestSupport.h"

#include <bit>
#include <cmath>
#include <cstring>
#include <limits>

using namespace Dup::Core;

namespace
{
void U32(std::vector<std::byte> &bytes, std::size_t offset, std::uint32_t value)
{
    for (std::size_t i = 0; i < 4; ++i)
        bytes[offset + i] = static_cast<std::byte>((value >> (8 * i)) & 0xff);
}

void F32(std::vector<std::byte> &bytes, std::size_t offset, float value)
{
    U32(bytes, offset, std::bit_cast<std::uint32_t>(value));
}

auto TriangleSbm() -> std::vector<std::byte>
{
    std::vector<std::byte> bytes(92);
    std::memcpy(bytes.data(), "SBM ", 4);
    U32(bytes, 4, 1);
    U32(bytes, 8, 3);
    U32(bytes, 12, 3);
    U32(bytes, 16, 1);
    U32(bytes, 20, 52);
    U32(bytes, 24, 92);
    U32(bytes, 28 + 4, 1);
    U32(bytes, 28 + 12, 48);
    U32(bytes, 28 + 16, 48);
    U32(bytes, 28 + 20, 64);
    F32(bytes, 60, 1.25F);
    F32(bytes, 64, -0.25F);
    bytes[76 + 2] = std::byte{1};
    bytes[76 + 4] = std::byte{2};
    bytes[76 + 6] = std::byte{2};
    bytes[76 + 8] = std::byte{1};
    return bytes;
}

class SinFixture : public Dup::Dudi7::IArchive
{
  public:
    std::vector<std::pair<std::string, std::vector<std::byte>>> Entries;
    auto GetEntryCount() const -> std::int64_t override { return static_cast<std::int64_t>(Entries.size()); }
    auto GetFormatId() const -> const std::string & override
    {
        static const std::string format = "SIN";
        return format;
    }
    auto GetDirSeparator() const -> const std::string & override
    {
        static const std::string separator = "/";
        return separator;
    }
    auto GetEntry(std::int64_t index) const -> Dup::Dudi7::EntryInfo override
    {
        const auto &[name, bytes] = Entries.at(static_cast<std::size_t>(index));
        return {name, 0, static_cast<std::int64_t>(bytes.size())};
    }
    auto Extract(std::int64_t index, const std::function<bool(std::span<const std::byte>)> &sink) const -> int override
    {
        return sink(Entries.at(static_cast<std::size_t>(index)).second) ? DUDI7_OK : DUDI7_ERR_CANCELLED;
    }
};
} // namespace

TEST_CASE("SiN SBM uses group-relative offsets and separate UV indices")
{
    auto bytes = TriangleSbm();
    const auto mesh = ParseSinSbm(bytes);
    REQUIRE(mesh);
    CHECK(mesh->VertexCount == 3);
    REQUIRE(mesh->Uvs.size() == 3);
    CHECK(mesh->Uvs[1][0] == 1.25F);
    CHECK(mesh->Uvs[1][1] == -0.25F);
    REQUIRE(mesh->Triangles.size() == 1);
    CHECK(mesh->Triangles[0].Vertices == std::array<std::uint32_t, 3>{0, 1, 2});
    CHECK(mesh->Triangles[0].Uvs == std::array<std::uint32_t, 3>{2, 1, 0});

    bytes[76 + 8] = std::byte{3};
    CHECK_FALSE(ParseSinSbm(bytes));
    bytes[76 + 8] = std::byte{1};
    U32(bytes, 28 + 20, 65);
    CHECK_FALSE(ParseSinSbm(bytes));
}

TEST_CASE("SiN archive preview pairs entries through the SDEF paths and skin")
{
    SinFixture archive;
    const std::string text = "SDEF\r\npath Models/Example\r\nmesh.sbm\r\nnormal skin.tga\r\n"
                             "fire1 special.sam\r\n!init:\r\n";
    const auto *first = reinterpret_cast<const std::byte *>(text.data());
    archive.Entries.emplace_back("models/unrelated-name.def", std::vector<std::byte>(first, first + text.size()));
    archive.Entries.emplace_back("models/example/MESH.SBM", TriangleSbm());

    std::vector<std::byte> motion(184);
    std::memcpy(motion.data(), "SAM ", 4);
    U32(motion, 4, 1);
    F32(motion, 108, 0.05F);
    U32(motion, 112, 3);
    U32(motion, 116, 1);
    U32(motion, 120, 128);
    U32(motion, 124, 184);
    U32(motion, 128 + 40, 44);
    F32(motion, 128 + 16, 1);
    F32(motion, 128 + 20, 1);
    F32(motion, 128 + 24, 1);
    motion[176] = std::byte{2};
    motion[182] = std::byte{3};
    archive.Entries.emplace_back("models/example/special.sam", std::move(motion));

    std::vector<std::byte> skin(21);
    skin[2] = std::byte{2};
    skin[12] = skin[14] = std::byte{1};
    skin[16] = std::byte{24};
    skin[20] = std::byte{255};
    archive.Entries.emplace_back("models/example/skin.tga", std::move(skin));

    const SinArchiveModels models(archive);
    for (const int selected : {1, 2})
    {
        const auto scene = models.Load(selected, 1024);
        REQUIRE(scene);
        CHECK(scene->Positions == std::vector<float>{0, 0, 0, 2, 0, 0, 0, 3, 0});
        CHECK(scene->VertexAnimationName == "fire1");
        REQUIRE(scene->Parts[0].Texture);
        CHECK(scene->Parts[0].Texture->Rgba[0] == 255);
    }
}

TEST_CASE("SiN definitions give the size of a model and the places of other models")
{
    SinFixture archive;
    const auto add = [&](const char *name, const std::string &text) {
        const auto *first = reinterpret_cast<const std::byte *>(text.data());
        archive.Entries.emplace_back(name, std::vector<std::byte>(first, first + text.size()));
    };
    // the triangle of the fixture is group 0; there is no group 8
    add("models/a.def", "SDEF\npath models/a\nscale 2\norigin 1 0 0\nmesh.sbm\nidle a.sam\nid 1 group arm bone Gun 0 0 90 flesh\nid 9 group x bone hat\n!init:\n");
    archive.Entries.emplace_back("models/a/mesh.sbm", TriangleSbm());
    std::vector<std::byte> motion(184);
    std::memcpy(motion.data(), "SAM ", 4);
    U32(motion, 4, 1);
    U32(motion, 112, 3);
    U32(motion, 116, 1);
    U32(motion, 120, 128);
    U32(motion, 124, 184);
    U32(motion, 128 + 40, 44);
    F32(motion, 128 + 16, 1);
    F32(motion, 128 + 20, 1);
    F32(motion, 128 + 24, 1);
    motion[176] = std::byte{3}; // the second corner: (3, 0, 0)
    motion[182] = std::byte{3}; // the third: (0, 0, 3)
    archive.Entries.emplace_back("models/a/a.sam", std::move(motion));

    const auto scene = SinArchiveModels(archive).Load(1, 1024);
    REQUIRE(scene);
    CHECK(scene->Positions == std::vector<float>{2, 0, 0, 8, 0, 0, 2, 6, 0});
    REQUIRE(scene->Attachments.size() == 1);
    const auto &gun = scene->Attachments[0];
    CHECK(gun.Name == "gun");
    CHECK(gun.Translations.at(0)[0] == doctest::Approx(4));
    CHECK(gun.Translations.at(0)[1] == doctest::Approx(2));
    // The normal of the triangle is -y in SiN, +z in the scene: x of an attached model goes there and y (up) stays up.
    const auto &q = gun.Rotations.at(0);
    CHECK(q[0] == doctest::Approx(0));
    CHECK(std::abs(q[1]) == doctest::Approx(std::sqrt(0.5)));
    CHECK(q[1] * q[3] == doctest::Approx(-0.5));
    CHECK(q[2] == doctest::Approx(0));
}

TEST_CASE("SiN SAM decodes frame-relative packed positions with gaps and repeated times")
{
    std::vector<std::byte> bytes(232);
    std::memcpy(bytes.data(), "SAM ", 4);
    U32(bytes, 4, 1);
    F32(bytes, 108, 0.2F);
    U32(bytes, 112, 1);
    U32(bytes, 116, 2);
    U32(bytes, 120, 128);
    U32(bytes, 124, 232);
    U32(bytes, 128 + 40, 88);
    U32(bytes, 172 + 40, 56);
    for (const auto frame : {128, 172})
    {
        F32(bytes, frame + 16, -0.25F);
        F32(bytes, frame + 20, 2);
        F32(bytes, frame + 24, 0.5F);
        F32(bytes, frame + 28, 80);
        F32(bytes, frame + 32, -5);
        F32(bytes, frame + 36, -10);
    }
    bytes[216] = std::byte{200};
    bytes[217] = std::byte{4};
    bytes[218] = std::byte{24};
    bytes[219] = std::byte{3};
    bytes[228] = std::byte{160};

    const auto animation = ParseSinSam(bytes);
    REQUIRE(animation);
    CHECK(animation->Duration == 0.2F);
    REQUIRE(animation->Frames.size() == 2);
    CHECK(animation->Frames[0].Time == 0);
    CHECK(animation->Frames[1].Time == 0);
    REQUIRE(animation->Frames[0].Positions.size() == 1);
    REQUIRE(animation->Frames[1].Positions.size() == 1);
    CHECK(animation->Frames[0].Positions[0] == std::array<float, 3>{30, 3, 2});
    CHECK(animation->Frames[1].Positions[0] == std::array<float, 3>{40, -5, -10});

    U32(bytes, 172 + 40, 44);
    CHECK_FALSE(ParseSinSam(bytes)); // Overlaps the preceding frame's vertex data.
    U32(bytes, 172 + 40, 56);
    F32(bytes, 172 + 16, std::numeric_limits<float>::infinity());
    CHECK_FALSE(ParseSinSam(bytes));
}
