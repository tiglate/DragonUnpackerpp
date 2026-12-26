// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at http://mozilla.org/MPL/2.0/.

#include "Core/SinBspScene.h"

#include "Core/GltfHelpers.h"
#include "Core/PngEncoder.h"
#include "Core/SinBsp.h"

#include <algorithm>
#include <bit>
#include <charconv>
#include <cmath>
#include <limits>
#include <map>
#include <numeric>
#include <tuple>

namespace Dup::Core
{
namespace
{
using Bytes = std::span<const std::byte>;
using Vec3 = std::array<float, 3>;

// Lumps used here, with the size of their records. The layouts were checked on the 115 maps of SiN Gold: the light samples
// computed from the texture axes of every lit face fill the lighting lump exactly.
constexpr std::size_t EntityLump = 0, PlaneLump = 1, VertexLump = 2, TextureLump = 5, FaceLump = 6, LightLump = 7, EdgeLump = 11,
                      SurfaceEdgeLump = 12, ModelLump = 13;
constexpr std::size_t PlaneSize = 20, VertexSize = 12, TextureSize = 180, FaceSize = 36, EdgeSize = 4, ModelSize = 48;
constexpr std::size_t LightStyles = 16;
constexpr std::uint32_t InvisibleSurface = 0x4 | 0x80; // sky and nodraw
constexpr std::size_t MaxCorners = 1000000;
constexpr std::size_t MaxEntities = 65536;
constexpr double MaxCoordinate = 1.0e6;
constexpr std::uint32_t MaxAtlasSide = 8192;
struct Damaged
{
};

void Check(bool valid)
{
    if (!valid)
        throw Damaged{};
}

auto U16(Bytes bytes, std::size_t offset) -> std::uint32_t
{
    Check(offset + 2 <= bytes.size());
    return std::to_integer<std::uint32_t>(bytes[offset]) | std::to_integer<std::uint32_t>(bytes[offset + 1]) << 8;
}

auto U32(Bytes bytes, std::size_t offset) -> std::uint32_t
{
    return U16(bytes, offset) | U16(bytes, offset + 2) << 16;
}

auto F32(Bytes bytes, std::size_t offset) -> float
{
    const auto value = std::bit_cast<float>(U32(bytes, offset));
    Check(std::isfinite(value) && std::abs(value) <= MaxCoordinate);
    return value;
}

/// SiN is Z-up; the viewer and glTF are Y-up.
auto YUp(const Vec3 &p) -> Vec3
{
    return {p[0], p[2], p[1] == 0 ? 0.0f : -p[1]};
}

auto ReadVec3(Bytes bytes, std::size_t offset) -> Vec3
{
    return {F32(bytes, offset), F32(bytes, offset + 4), F32(bytes, offset + 8)};
}

struct LightBlock
{
    std::uint32_t Width, Height;
    std::size_t Offset; // in the lighting lump
    std::uint32_t X{0}, Y{0}; // in the atlas
};

struct Face
{
    std::size_t Material, FirstCorner, CornerCount;
    std::size_t Light; // block of the atlas (0 is the white one, of the faces without light)
    Vec3 Normal;
};

struct Corner
{
    Vec3 Position;
    std::array<float, 2> Uv;
    std::array<float, 2> Luxel; // inside the block
};

/// Rows of blocks of decreasing height. The coordinates of the corners stay between the centres of the first and the last samples
/// of their block, so the filtering never reads the neighbours and no border is needed.
auto MakeAtlas(std::vector<LightBlock> &blocks, Bytes lighting) -> std::shared_ptr<const DecodedImage>
{
    std::vector<std::size_t> order(blocks.size());
    std::iota(order.begin(), order.end(), std::size_t{0});
    std::ranges::stable_sort(order, std::greater{}, [&](std::size_t i) { return std::pair{blocks[i].Height, blocks[i].Width}; });
    std::uint32_t side = 64;
    for (const auto &block : blocks)
        while (side < block.Width)
            side *= 2;
    std::uint32_t height = 0;
    for (;; side *= 2)
    {
        Check(side <= MaxAtlasSide);
        std::uint32_t x = 0, y = 0, row = 0;
        for (const auto i : order)
        {
            auto &block = blocks[i];
            if (x + block.Width > side)
            {
                y += row;
                x = row = 0;
            }
            block.X = x;
            block.Y = y;
            x += block.Width;
            row = std::max(row, block.Height);
            if (y + row > side)
                break;
        }
        height = y + row;
        if (height <= side)
            break;
    }
    auto atlas = std::make_shared<DecodedImage>(DecodedImage{side, height, std::vector<std::uint8_t>(std::size_t(side) * height * 4, 255)});
    for (std::size_t i = 1; i < blocks.size(); ++i) // the block 0 stays white
    {
        const auto &block = blocks[i];
        for (std::uint32_t y = 0; y < block.Height; ++y)
            for (std::uint32_t x = 0; x < block.Width; ++x)
                for (std::size_t c = 0; c < 3; ++c)
                    atlas->Rgba[(std::size_t(block.Y + y) * side + block.X + x) * 4 + c] =
                        std::to_integer<std::uint8_t>(lighting[block.Offset + (std::size_t(y) * block.Width + x) * 3 + c]);
    }
    return atlas;
}

/// The textures of the editor for what is not seen in the game (checked on the maps: the triggers have only these).
auto IsVolumeTexture(std::string name) -> bool
{
    for (auto &c : name)
        c = c == '\\' ? '/' : c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c;
    return name == "generic/misc/white" || name == "generic/misc/trigger";
}

auto Find(const SinEntity &entity, std::string_view key) -> const std::string *
{
    for (const auto &[name, value] : entity)
        if (name == key)
            return &value;
    return nullptr;
}

auto OriginOf(const SinEntity &entity) -> std::optional<Vec3>
{
    const auto *text = Find(entity, "origin");
    if (text == nullptr)
        return std::nullopt;
    Vec3 origin{};
    const char *at = text->data(), *end = at + text->size();
    for (auto &value : origin)
    {
        while (at != end && (*at == ' ' || *at == '\t' || *at == '+'))
            ++at;
        const auto result = std::from_chars(at, end, value);
        if (result.ec != std::errc{} || !std::isfinite(value) || std::abs(value) > MaxCoordinate)
            return std::nullopt;
        at = result.ptr;
    }
    return YUp(origin);
}

class Decoder
{
  public:
    Decoder(Bytes bytes, const OofTextureResolver &resolver) : _resolver(resolver)
    {
        for (std::size_t i = 0; i < _lumps.size(); ++i)
        {
            const std::size_t offset = U32(bytes, 8 + i * 8), length = U32(bytes, 12 + i * 8);
            Check(offset <= bytes.size() && length <= bytes.size() - offset);
            _lumps[i] = bytes.subspan(offset, length);
        }
    }

    auto Run() -> SinBspScene
    {
        const auto text = _lumps[EntityLump];
        _scene.Entities = ParseSinEntities({reinterpret_cast<const char *>(text.data()), text.size()});
        std::map<std::size_t, std::size_t> entityOf;
        for (std::size_t i = 0; i < _scene.Entities.size(); ++i)
        {
            const auto *model = Find(_scene.Entities[i], "model");
            std::size_t number = 0;
            if (model == nullptr || !model->starts_with('*'))
                continue;
            const auto result = std::from_chars(model->data() + 1, model->data() + model->size(), number);
            if (result.ec == std::errc{})
                entityOf.emplace(number, i);
        }

        const auto models = _lumps[ModelLump].size() / ModelSize;
        const auto faceCount = _lumps[FaceLump].size() / FaceSize;
        Check(models > 0);
        _blocks.push_back({2, 2, 0});
        std::vector<std::vector<Face>> faces(models);
        for (std::size_t m = 0; m < models; ++m)
        {
            const std::size_t first = U32(_lumps[ModelLump], m * ModelSize + 40), count = U32(_lumps[ModelLump], m * ModelSize + 44);
            Check(first <= faceCount && count <= faceCount - first);
            for (std::size_t i = first; i < first + count; ++i)
                ReadFace(i, faces[m]);
            if (m != 0 && std::ranges::all_of(faces[m], [&](const Face &face) { return IsVolumeTexture(_scene.Materials[face.Material].Texture); }))
            {
                _scene.VolumeFaces += faces[m].size();
                faces[m].clear();
            }
        }
        Check(!_corners.empty());

        auto rig = std::make_shared<RigScene>();
        rig->Static = true;
        rig->Lightmap = MakeAtlas(_blocks, _lumps[LightLump]);
        for (std::size_t m = 0; m < models; ++m)
        {
            SinBspModel model;
            model.Name = m == 0 ? "world" : "*" + std::to_string(m);
            if (const auto entity = entityOf.find(m); entity != entityOf.end())
            {
                model.Entity = entity->second;
                model.Origin = OriginOf(_scene.Entities[entity->second]).value_or(Vec3{});
            }
            else if (m == 0 && !_scene.Entities.empty())
                model.Entity = 0; // worldspawn
            const auto low = YUp(ReadVec3(_lumps[ModelLump], m * ModelSize)), high = YUp(ReadVec3(_lumps[ModelLump], m * ModelSize + 12));
            for (std::size_t axis = 0; axis < 3; ++axis) // the change of axes swaps the ends of the depth
            {
                model.Min[axis] = std::min(low[axis], high[axis]);
                model.Max[axis] = std::max(low[axis], high[axis]);
            }
            model.FirstPart = rig->Parts.size();
            AddParts(*rig, faces[m], model.Origin);
            model.PartCount = rig->Parts.size() - model.FirstPart;
            _scene.Models.push_back(std::move(model));
        }
        Frame(*rig);
        _scene.LitFaces = _blocks.size() - 1;
        _scene.Rig = std::move(rig);
        return std::move(_scene);
    }

  private:
    auto Material(std::size_t texture) -> std::size_t
    {
        const auto record = _lumps[TextureLump].subspan(texture * TextureSize, TextureSize);
        std::string name(reinterpret_cast<const char *>(record.data()) + 36, 64);
        name = name.substr(0, name.find('\0'));
        const auto flags = U32(record, 32);
        const float translucence = std::clamp(F32(record, 124), 0.0f, 1.0f);
        const auto [at, inserted] = _materials.try_emplace({name, flags, translucence}, _scene.Materials.size());
        if (inserted)
        {
            const auto [image, asked] = _images.try_emplace(name);
            if (asked)
            {
                ++_scene.TextureCount;
                std::string path = "textures/" + name + ".swl";
                for (auto &c : path)
                    c = c == '\\' ? '/' : c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c;
                if (_resolver)
                    image->second = _resolver(path);
                if (image->second && (image->second->Width == 0 || image->second->Height == 0))
                    image->second = nullptr;
                _scene.FoundTextures += image->second != nullptr;
            }
            _scene.Materials.push_back({name, flags, translucence, image->second});
        }
        return at->second;
    }

    void ReadFace(std::size_t index, std::vector<Face> &out)
    {
        const auto record = _lumps[FaceLump].subspan(index * FaceSize, FaceSize);
        const std::size_t plane = U16(record, 0), first = U32(record, 4), count = U16(record, 8), texture = U16(record, 10);
        const auto surfaceEdges = _lumps[SurfaceEdgeLump], edges = _lumps[EdgeLump], vertices = _lumps[VertexLump];
        Check(texture < _lumps[TextureLump].size() / TextureSize && plane < _lumps[PlaneLump].size() / PlaneSize && count >= 3 &&
              first <= surfaceEdges.size() / 4 && count <= surfaceEdges.size() / 4 - first && count <= MaxCorners - _corners.size());
        const auto axes = _lumps[TextureLump].subspan(texture * TextureSize, 32);
        if ((U32(_lumps[TextureLump], texture * TextureSize + 32) & InvisibleSurface) != 0)
        {
            ++_scene.InvisibleFaces;
            return;
        }

        Face face{Material(texture), _corners.size(), count, 0, YUp(ReadVec3(_lumps[PlaneLump], plane * PlaneSize))};
        if (U16(record, 2) != 0) // the face is on the back of the plane
            for (auto &value : face.Normal)
                value = value == 0 ? 0.0f : -value;
        const auto &image = _scene.Materials[face.Material].Image;
        const std::array size{image ? static_cast<double>(image->Width) : 64.0, image ? static_cast<double>(image->Height) : 64.0};
        std::array low{std::numeric_limits<float>::max(), std::numeric_limits<float>::max()};
        std::array high{std::numeric_limits<float>::lowest(), std::numeric_limits<float>::lowest()};
        for (std::size_t i = first; i < first + count; ++i)
        {
            const auto edge = static_cast<std::int64_t>(std::bit_cast<std::int32_t>(U32(surfaceEdges, i * 4)));
            const auto number = static_cast<std::size_t>(std::abs(edge));
            Check(number < edges.size() / EdgeSize);
            const auto vertex = U16(edges, number * EdgeSize + (edge < 0 ? 2 : 0));
            Check(vertex < vertices.size() / VertexSize);
            const auto point = ReadVec3(vertices, vertex * VertexSize);
            Corner corner{YUp(point), {}, {}};
            for (std::size_t axis = 0; axis < 2; ++axis)
            {
                double value = F32(axes, axis * 16 + 12);
                for (std::size_t c = 0; c < 3; ++c)
                    value += double(point[c]) * F32(axes, axis * 16 + c * 4);
                const auto texel = static_cast<float>(value);
                low[axis] = std::min(low[axis], texel);
                high[axis] = std::max(high[axis], texel);
                corner.Uv[axis] = static_cast<float>(value / size[axis]);
                corner.Luxel[axis] = texel;
            }
            _corners.push_back(corner);
        }

        // one light sample every 16 texels, in RGB; the first style is the light that never changes. Faces that the light
        // compiler skipped have no offset, or a zero in all of their styles.
        const auto light = std::bit_cast<std::int32_t>(U32(record, 28));
        std::size_t zeros = 0;
        for (std::size_t i = 0; i < LightStyles; ++i)
            zeros += record[12 + i] == std::byte{0};
        std::array<double, 2> start{};
        if (light >= 0 && record[12] != std::byte{255} && zeros != LightStyles)
        {
            std::array<std::uint32_t, 2> samples{};
            for (std::size_t axis = 0; axis < 2; ++axis)
            {
                start[axis] = std::floor(low[axis] / 16.0);
                const auto extent = std::ceil(high[axis] / 16.0) - start[axis] + 1;
                Check(extent <= MaxAtlasSide);
                samples[axis] = static_cast<std::uint32_t>(extent);
            }
            const auto bytes = std::size_t(samples[0]) * samples[1] * 3;
            const auto offset = static_cast<std::size_t>(light);
            Check(offset <= _lumps[LightLump].size() && bytes <= _lumps[LightLump].size() - offset);
            face.Light = _blocks.size();
            _blocks.push_back({samples[0], samples[1], offset});
        }
        for (std::size_t i = face.FirstCorner; i < _corners.size(); ++i)
            for (std::size_t axis = 0; axis < 2; ++axis)
            {
                auto &value = _corners[i].Luxel[axis];
                value = face.Light != 0 ? static_cast<float>(value / 16.0 - start[axis] + 0.5) : 1.0f;
            }
        out.push_back(face);
    }

    void AddParts(RigScene &rig, std::vector<Face> &faces, const Vec3 &origin)
    {
        std::ranges::stable_sort(faces, {}, [](const Face &face) { return std::pair{face.Material, face.Light == 0}; });
        for (std::size_t i = 0; i < faces.size(); ++i)
        {
            const auto &face = faces[i];
            if (i == 0 || faces[i - 1].Material != face.Material || (faces[i - 1].Light == 0) != (face.Light == 0))
            {
                const auto &material = _scene.Materials[face.Material];
                RigPart part;
                part.FirstIndex = rig.Indices.size();
                part.Label = material.Texture;
                part.Texture = material.Image;
                part.FullBright = face.Light == 0;
                rig.Parts.push_back(std::move(part));
                _scene.PartMaterials.push_back(face.Material);
            }
            const auto &block = _blocks[face.Light];
            const auto base = static_cast<std::uint32_t>(rig.Positions.size() / 3);
            for (std::size_t c = face.FirstCorner; c < face.FirstCorner + face.CornerCount; ++c)
            {
                const auto &corner = _corners[c];
                for (std::size_t axis = 0; axis < 3; ++axis)
                    rig.Positions.push_back(corner.Position[axis] + origin[axis]);
                rig.Uvs.insert(rig.Uvs.end(), corner.Uv.begin(), corner.Uv.end());
                rig.LightUvs.push_back((static_cast<float>(block.X) + corner.Luxel[0]) / static_cast<float>(rig.Lightmap->Width));
                rig.LightUvs.push_back((static_cast<float>(block.Y) + corner.Luxel[1]) / static_cast<float>(rig.Lightmap->Height));
                _scene.Normals.insert(_scene.Normals.end(), face.Normal.begin(), face.Normal.end());
            }
            // the polygons are clockwise from their front; glTF wants the front counterclockwise
            for (std::uint32_t c = 1; c + 1 < face.CornerCount; ++c)
                rig.Indices.insert(rig.Indices.end(), {base, base + c + 1, base + c});
            rig.Parts.back().IndexCount = rig.Indices.size() - rig.Parts.back().FirstIndex;
        }
    }

    static void Frame(RigScene &rig)
    {
        double squared = 0;
        for (std::size_t axis = 0; axis < 3; ++axis)
        {
            double low = rig.Positions[axis], high = low;
            for (std::size_t i = axis; i < rig.Positions.size(); i += 3)
            {
                low = std::min(low, double(rig.Positions[i]));
                high = std::max(high, double(rig.Positions[i]));
            }
            rig.Center[axis] = (low + high) / 2;
            squared += (high - low) * (high - low) / 4;
        }
        rig.Radius = std::max(0.001, std::sqrt(squared));
    }

    const OofTextureResolver &_resolver;
    std::array<Bytes, 20> _lumps;
    SinBspScene _scene;
    std::map<std::tuple<std::string, std::uint32_t, float>, std::size_t> _materials;
    std::map<std::string, std::shared_ptr<const DecodedImage>> _images;
    std::vector<Corner> _corners;
    std::vector<LightBlock> _blocks;
};

/// extra: more members, already as JSON.
auto EntityExtras(const SinEntity &entity, const std::string &extra = {}) -> std::string
{
    std::string text = "{" + extra;
    std::vector<std::string_view> seen; // a repeated key keeps its first value: JSON objects have one of each
    for (const auto &[key, value] : entity)
    {
        if (std::ranges::find(seen, key) != seen.end())
            continue;
        text += (text.size() == 1 ? "" : ",") + Gltf::Quote(key) + ':' + Gltf::Quote(value);
        seen.push_back(key);
    }
    return text + '}';
}

auto EntityName(const SinEntity &entity) -> std::string
{
    const auto *type = Find(entity, "classname"), *target = Find(entity, "targetname");
    return (type != nullptr ? *type : "entity") + (target != nullptr ? " " + *target : "");
}

auto Vec3Text(const Vec3 &v) -> std::string
{
    return '[' + Dud::GltfWriter::Num(v[0]) + ',' + Dud::GltfWriter::Num(v[1]) + ',' + Dud::GltfWriter::Num(v[2]) + ']';
}

auto Export(const SinBspScene &scene) -> std::string
{
    using namespace Gltf;
    Require(scene.Rig != nullptr && scene.Rig->Lightmap != nullptr);
    const auto &rig = *scene.Rig;
    Dud::GltfWriter writer;
    std::vector<std::string> images, textures, materials, meshes, nodes, roots;
    const auto addImage = [&](const DecodedImage &image, const std::string &name) {
        Require(std::uint64_t{image.Width} * image.Height <= MaxBinaryBytes / 4);
        const auto png = EncodePng(image);
        Require(png.has_value());
        images.push_back("{\"name\":" + Quote(name) + ",\"bufferView\":" + std::to_string(Blob(writer, *png)) + ",\"mimeType\":\"image/png\"}");
        textures.push_back("{\"source\":" + std::to_string(images.size() - 1) + '}');
        return textures.size() - 1;
    };
    const auto lightmap = addImage(*rig.Lightmap, "lightmap");
    std::map<const DecodedImage *, std::size_t> textureOf;
    for (const auto &material : scene.Materials)
    {
        std::string text = "{\"name\":" + Quote(material.Texture) + ",\"pbrMetallicRoughness\":{\"metallicFactor\":0,\"roughnessFactor\":1";
        bool holes = false;
        if (material.Image)
        {
            const auto [at, inserted] = textureOf.try_emplace(material.Image.get());
            if (inserted)
                at->second = addImage(*material.Image, material.Texture);
            text += ",\"baseColorTexture\":{\"index\":" + std::to_string(at->second) + '}';
            for (std::size_t i = 3; i < material.Image->Rgba.size() && !holes; i += 4)
                holes = material.Image->Rgba[i] != 255;
        }
        if (material.Translucence > 0)
            text += ",\"baseColorFactor\":[1,1,1," + Dud::GltfWriter::Num(1.0 - material.Translucence) + ']';
        text += "},\"occlusionTexture\":{\"index\":" + std::to_string(lightmap) + ",\"texCoord\":1}";
        if (material.Translucence > 0)
            text += ",\"alphaMode\":\"BLEND\"";
        else if (holes)
            text += ",\"alphaMode\":\"MASK\"";
        materials.push_back(text + ",\"extras\":{\"surfaceFlags\":" + std::to_string(material.Flags) +
                            ",\"textureFound\":" + (material.Image ? "true" : "false") + "}}");
    }

    std::vector<bool> placed(scene.Entities.size());
    for (const auto &model : scene.Models)
    {
        std::string name = model.Name;
        std::string node = "{\"translation\":" + Vec3Text(model.Origin);
        if (model.Entity)
        {
            placed[*model.Entity] = true;
            if (model.Name != "world")
                name = EntityName(scene.Entities[*model.Entity]) + ' ' + model.Name;
            node += ",\"extras\":" + EntityExtras(scene.Entities[*model.Entity], model.PartCount != 0 ? std::string() :
                        "\"volumeMin\":" + Vec3Text(model.Min) + ",\"volumeMax\":" + Vec3Text(model.Max));
        }
        std::vector<std::string> primitives;
        for (std::size_t p = model.FirstPart; p < model.FirstPart + model.PartCount; ++p)
        {
            const auto &part = rig.Parts[p];
            // the vertices of a part are contiguous and used by it only
            const auto range = std::span(rig.Indices).subspan(part.FirstIndex, part.IndexCount);
            const auto [low, high] = std::ranges::minmax(range);
            const std::size_t count = high - low + 1;
            std::vector<std::uint32_t> indices(range.begin(), range.end());
            for (auto &index : indices)
                index -= low;
            const auto slice = [&](const std::vector<float> &values, std::size_t width) {
                return std::span(values).subspan(low * width, count * width);
            };
            const auto placedPositions = slice(rig.Positions, 3);
            std::vector<float> positions(placedPositions.begin(), placedPositions.end());
            std::array<double, 3> lower{}, upper{};
            for (std::size_t i = 0; i < positions.size(); ++i)
            {
                positions[i] -= model.Origin[i % 3];
                const double value = positions[i];
                lower[i % 3] = i < 3 ? value : std::min(lower[i % 3], value);
                upper[i % 3] = i < 3 ? value : std::max(upper[i % 3], value);
            }
            const auto accessor = [&](std::span<const float> values, const char *type, std::size_t width) {
                return std::to_string(Accessor<float>(writer, values, FloatComponent, type, width, VertexBuffer));
            };
            std::string text = "{\"attributes\":{\"POSITION\":" +
                               std::to_string(Accessor<float>(writer, positions, FloatComponent, "VEC3", 3, VertexBuffer, lower.data(), upper.data()));
            text += ",\"NORMAL\":" + accessor(slice(scene.Normals, 3), "VEC3", 3);
            text += ",\"TEXCOORD_0\":" + accessor(slice(rig.Uvs, 2), "VEC2", 2);
            text += ",\"TEXCOORD_1\":" + accessor(slice(rig.LightUvs, 2), "VEC2", 2);
            text += "},\"indices\":" + std::to_string(Accessor<std::uint32_t>(writer, indices, UIntComponent, "SCALAR", 1, IndexBuffer));
            primitives.push_back(text + ",\"material\":" + std::to_string(scene.PartMaterials[p]) + '}');
        }
        if (!primitives.empty())
        {
            node += ",\"mesh\":" + std::to_string(meshes.size());
            meshes.push_back("{\"name\":" + Quote(model.Name) + ",\"primitives\":" + Array(primitives) + '}');
        }
        nodes.push_back(node + ",\"name\":" + Quote(name) + '}');
    }
    for (std::size_t i = 0; i < scene.Entities.size(); ++i)
    {
        if (placed[i])
            continue;
        nodes.push_back("{\"name\":" + Quote(EntityName(scene.Entities[i])) + ",\"translation\":" +
                        Vec3Text(OriginOf(scene.Entities[i]).value_or(Vec3{})) + ",\"extras\":" + EntityExtras(scene.Entities[i]) + '}');
    }
    for (std::size_t i = 0; i < nodes.size(); ++i)
        roots.push_back(std::to_string(i));
    return "{\"asset\":{\"version\":\"2.0\",\"generator\":\"Dragon UnPACKer++\"},\"scene\":0,\"scenes\":[{\"nodes\":" + Array(roots) +
           "}],\"nodes\":" + Array(nodes) + ",\"meshes\":" + Array(meshes) + ",\"materials\":" + Array(materials) + ",\"images\":" + Array(images) +
           ",\"textures\":" + Array(textures) + ",\"extras\":{\"invisibleFacesOmitted\":" + std::to_string(scene.InvisibleFaces) +
           ",\"volumeFacesOmitted\":" + std::to_string(scene.VolumeFaces) + "},\"accessors\":" + Array(writer._accessors) + ",\"bufferViews\":" + Array(writer._views) + ",\"buffers\":[{\"byteLength\":" +
           std::to_string(writer._buffer.size()) + ",\"uri\":\"data:application/octet-stream;base64," + Dud::Base64(writer._buffer) + "\"}]}";
}
} // namespace

auto ParseSinEntities(std::string_view text) -> std::vector<SinEntity>
{
    text = text.substr(0, text.find('\0'));
    std::vector<SinEntity> result;
    bool inside = false;
    std::optional<std::string> key;
    while (!text.empty())
    {
        const char c = text.front();
        text.remove_prefix(1);
        if (c == '{')
        {
            if (result.size() == MaxEntities)
                break;
            result.emplace_back();
            inside = true;
            key.reset();
        }
        else if (c == '}')
            inside = false;
        else if (c == '"')
        {
            const auto end = text.find('"');
            if (end == std::string_view::npos)
                break;
            std::string token(text.substr(0, end));
            text.remove_prefix(end + 1);
            if (!inside)
                continue;
            if (key)
            {
                result.back().emplace_back(std::move(*key), std::move(token));
                key.reset();
            }
            else
                key = std::move(token);
        }
    }
    return result;
}

auto DecodeSinBspScene(Bytes bytes, const OofTextureResolver &resolver) -> std::optional<SinBspScene>
{
    if (!IsSinBsp(bytes))
        return std::nullopt;
    try
    {
        return Decoder(bytes, resolver).Run();
    }
    catch (const Damaged &)
    {
        return std::nullopt;
    }
}

auto ExportSinBspGltf(const SinBspScene &scene) -> std::string
{
    try
    {
        return Export(scene);
    }
    catch (const Gltf::ExportFailure &)
    {
        return {};
    }
}
} // namespace Dup::Core
