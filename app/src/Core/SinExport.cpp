// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at http://mozilla.org/MPL/2.0/.

#include "Core/SinExport.h"

#include "Core/GltfHelpers.h"
#include "Core/ObjParser.h"
#include "Core/PngEncoder.h"
#include "Core/RigModel.h"

#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <iterator>
#include <limits>
#include <map>
#include <span>
#include <string_view>
#include <tuple>

namespace Dup::Core
{
namespace
{
constexpr std::size_t MaxGeometryBytes = 64U * 1024U * 1024U;
constexpr std::size_t MaxTextureBytes = 64U * 1024U * 1024U;
constexpr std::size_t MaxFrames = 2048;
constexpr int FloatComponent = 5126;
constexpr int UnsignedIntComponent = 5125;
constexpr int VertexBuffer = 34962;
constexpr int IndexBuffer = 34963;
static_assert(sizeof(float) == sizeof(std::uint32_t) && std::numeric_limits<float>::is_iec559);

auto Number(float value) -> std::string
{
    char text[40];
    const auto result = std::to_chars(std::begin(text), std::end(text), value);
    return std::string(text, result.ptr);
}

auto Array(std::span<const std::string> items) -> std::string
{
    std::string text{"["};
    for (const auto &item : items)
    {
        if (text.size() > 1)
            text += ',';
        text += item;
    }
    return text + ']';
}

auto Base64(std::span<const std::uint8_t> bytes) -> std::string
{
    constexpr std::string_view alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string encoded;
    encoded.reserve((bytes.size() + 2) / 3 * 4);
    for (std::size_t i = 0; i < bytes.size(); i += 3)
    {
        const auto length = bytes.size() - i;
        const std::uint32_t a = bytes[i];
        const std::uint32_t b = length > 1 ? bytes[i + 1] : 0;
        const std::uint32_t c = length > 2 ? bytes[i + 2] : 0;
        encoded += alphabet[a >> 2];
        encoded += alphabet[((a & 3) << 4) | (b >> 4)];
        encoded += length > 1 ? alphabet[((b & 15) << 2) | (c >> 6)] : '=';
        encoded += length > 2 ? alphabet[c & 63] : '=';
    }
    return encoded;
}

auto IsFinite(std::span<const float> values) -> bool
{
    return std::ranges::all_of(values, [](float value) { return std::isfinite(value); });
}

auto ValidGeometry(const RigScene &scene) -> bool
{
    const auto vertices = scene.Positions.size() / 3;
    return vertices >= 3 && scene.Positions.size() % 3 == 0 &&
           scene.Positions.size() <= MaxGeometryBytes / sizeof(float) &&
           !scene.Indices.empty() && scene.Indices.size() % 3 == 0 &&
           scene.Indices.size() <= MaxGeometryBytes / sizeof(std::uint32_t) &&
           (scene.Uvs.empty() || scene.Uvs.size() == vertices * 2) &&
           IsFinite(scene.Positions) && IsFinite(scene.Uvs) &&
           std::ranges::all_of(scene.Indices, [vertices](auto index) { return index < vertices; });
}

auto ValidFrames(const RigScene &scene) -> bool
{
    if (scene.VertexFrames.size() > MaxFrames || !std::isfinite(scene.VertexDuration) ||
        scene.VertexDuration < 0 || scene.VertexDuration > std::numeric_limits<float>::max() ||
        (scene.VertexFrames.size() > 1 &&
         scene.Positions.size() > MaxGeometryBytes / sizeof(float) / scene.VertexFrames.size()))
        return false;
    float previous = -1;
    for (const auto &frame : scene.VertexFrames)
    {
        if (!std::isfinite(frame.Time) || frame.Time <= previous || frame.Time < 0 ||
            frame.Positions.size() != scene.Positions.size() || !IsFinite(frame.Positions))
            return false;
        previous = frame.Time;
    }
    for (const auto &attachment : scene.Attachments)
    {
        if (attachment.Translations.empty() || attachment.Translations.size() != scene.VertexFrames.size() ||
            attachment.Rotations.size() != scene.VertexFrames.size() ||
            !std::ranges::all_of(attachment.Translations, [](const auto &v) { return IsFinite(v); }) ||
            !std::ranges::all_of(attachment.Rotations, [](const auto &v) { return IsFinite(v); }))
            return false;
    }
    return true;
}

class GltfBuffer
{
  public:
    template <typename Word>
    auto Words(std::span<const Word> values, int target = 0) -> std::size_t
    {
        Align();
        const auto offset = _binary.size();
        for (const auto value : values)
        {
            const auto bits = std::bit_cast<std::uint32_t>(value);
            _binary.push_back(static_cast<std::uint8_t>(bits));
            _binary.push_back(static_cast<std::uint8_t>(bits >> 8));
            _binary.push_back(static_cast<std::uint8_t>(bits >> 16));
            _binary.push_back(static_cast<std::uint8_t>(bits >> 24));
        }
        return View(offset, values.size_bytes(), target);
    }

    auto Blob(std::span<const std::byte> bytes) -> std::size_t
    {
        Align();
        const auto offset = _binary.size();
        for (const auto byte : bytes)
            _binary.push_back(std::to_integer<std::uint8_t>(byte));
        return View(offset, bytes.size(), 0);
    }

    auto DenseAccessor(std::size_t view, int component, std::size_t count, std::string_view type, const std::string &bounds = {})
        -> std::size_t
    {
        _accessors.push_back("{\"bufferView\":" + std::to_string(view) + ',' + AccessorFields(component, count, type) + bounds + '}');
        return _accessors.size() - 1;
    }

    auto PositionAccessor(std::span<const float> positions) -> std::size_t
    {
        std::array<float, 3> lower{positions[0], positions[1], positions[2]};
        auto upper = lower;
        for (std::size_t i = 3; i < positions.size(); ++i)
        {
            const auto axis = i % 3;
            lower[axis] = std::min(lower[axis], positions[i]);
            upper[axis] = std::max(upper[axis], positions[i]);
        }
        return DenseAccessor(Words(positions, VertexBuffer), FloatComponent, positions.size() / 3, "VEC3",
                             ",\"min\":[" + Number(lower[0]) + ',' + Number(lower[1]) + ',' + Number(lower[2]) +
                                 "],\"max\":[" + Number(upper[0]) + ',' + Number(upper[1]) + ',' + Number(upper[2]) + ']');
    }

    auto WeightAccessor(std::size_t count, std::span<const std::uint32_t> indices) -> std::size_t
    {
        // A sparse accessor with no base buffer view starts at zero. Each
        // non-base key activates only one target, regardless of clip length.
        const auto indexView = Words(indices);
        const std::vector<float> values(indices.size(), 1.0f);
        const auto valueView = Words(std::span(values));
        _accessors.push_back('{' + AccessorFields(FloatComponent, count, "SCALAR") +
                             ",\"sparse\":{\"count\":" + std::to_string(indices.size()) +
                             ",\"indices\":{\"bufferView\":" + std::to_string(indexView) +
                             ",\"componentType\":" + std::to_string(UnsignedIntComponent) +
                             "},\"values\":{\"bufferView\":" + std::to_string(valueView) + "}}}");
        return _accessors.size() - 1;
    }

    auto Finish() const -> std::string
    {
        return ",\"accessors\":" + Array(_accessors) + ",\"bufferViews\":" + Array(_views) +
               ",\"buffers\":[{\"byteLength\":" + std::to_string(_binary.size()) +
               ",\"uri\":\"data:application/octet-stream;base64," + Base64(_binary) + "\"}]}";
    }

  private:
    void Align()
    {
        _binary.resize((_binary.size() + 3) & ~std::size_t{3}, 0);
    }

    auto View(std::size_t offset, std::size_t length, int target) -> std::size_t
    {
        std::string view = "{\"buffer\":0,\"byteOffset\":" + std::to_string(offset) +
                           ",\"byteLength\":" + std::to_string(length);
        if (target != 0)
            view += ",\"target\":" + std::to_string(target);
        _views.push_back(view + '}');
        return _views.size() - 1;
    }

    static auto AccessorFields(int component, std::size_t count, std::string_view type) -> std::string
    {
        return "\"componentType\":" + std::to_string(component) + ",\"count\":" + std::to_string(count) +
               ",\"type\":\"" + std::string(type) + '"';
    }

    std::vector<std::uint8_t> _binary;
    std::vector<std::string> _views;
    std::vector<std::string> _accessors;
};
} // namespace

auto ExportSinObj(const RigScene &scene, double seconds) -> std::string
{
    if (!std::isfinite(seconds) || !ValidGeometry(scene) || !ValidFrames(scene))
        return {};
    const auto positions = EvaluateRigVertices(scene, seconds);
    if (positions.size() != scene.Positions.size() || !IsFinite(positions))
        return {};

    std::string text{"# SiN model pose\no sin_model\n"};
    for (std::size_t i = 0; i < positions.size(); i += 3)
        text += "v " + Number(positions[i]) + ' ' + Number(positions[i + 1]) + ' ' + Number(positions[i + 2]) + '\n';
    for (std::size_t i = 0; i < scene.Uvs.size(); i += 2)
        text += "vt " + Number(scene.Uvs[i]) + ' ' + Number(1.0f - scene.Uvs[i + 1]) + '\n';
    for (std::size_t i = 0; i < scene.Indices.size(); i += 3)
    {
        text += 'f';
        for (std::size_t j = 0; j < 3; ++j)
        {
            const auto index = std::to_string(scene.Indices[i + j] + 1);
            text += ' ' + index;
            if (!scene.Uvs.empty())
                text += '/' + index;
        }
        text += '\n';
    }
    return text;
}

auto ExportMesh(const Mesh &mesh, bool gltf) -> std::string
{
    RigScene scene;
    if (mesh.CornerUvs.empty() || mesh.CornerUvs.size() != mesh.Triangles.size() * 2)
    {
        scene.Positions = mesh.Positions;
        scene.Indices = mesh.Triangles;
    }
    else
    {
        // a vertex for each pair of a position and a texture coordinate
        std::map<std::tuple<std::uint32_t, float, float>, std::uint32_t> known;
        for (std::size_t i = 0; i < mesh.Triangles.size(); ++i)
        {
            const auto point = mesh.Triangles[i];
            const float u = mesh.CornerUvs[i * 2], v = mesh.CornerUvs[i * 2 + 1];
            const auto [where, inserted] = known.try_emplace({point, u, v}, static_cast<std::uint32_t>(scene.Positions.size() / 3));
            if (inserted)
            {
                const auto *position = mesh.Positions.data() + std::size_t{point} * 3;
                scene.Positions.insert(scene.Positions.end(), position, position + 3);
                scene.Uvs.insert(scene.Uvs.end(), {u, 1 - v}); // v goes down in a scene
            }
            scene.Indices.push_back(where->second);
        }
    }
    return gltf ? ExportSinGltf(scene) : ExportSinObj(scene, 0);
}

auto ExportSinGltf(const RigScene &scene) -> std::string
{
    if (!ValidGeometry(scene) || !ValidFrames(scene))
        return {};
    const auto &base = scene.VertexFrames.empty() ? scene.Positions : scene.VertexFrames.front().Positions;
    const auto positionBytes = base.size() * sizeof(float) * std::max<std::size_t>(1, scene.VertexFrames.size());
    const auto uvBytes = scene.Uvs.size() * sizeof(float);
    const auto indexBytes = scene.Indices.size() * sizeof(std::uint32_t);
    if (positionBytes + uvBytes + indexBytes > MaxGeometryBytes)
        return {};

    GltfBuffer buffer;
    std::string primitive = "{\"attributes\":{\"POSITION\":" + std::to_string(buffer.PositionAccessor(base));
    if (!scene.Uvs.empty())
    {
        const auto view = buffer.Words(std::span(scene.Uvs), VertexBuffer);
        const auto uv = buffer.DenseAccessor(view, FloatComponent, scene.Uvs.size() / 2, "VEC2");
        primitive += ",\"TEXCOORD_0\":" + std::to_string(uv);
    }
    const auto view = buffer.Words(std::span(scene.Indices), IndexBuffer);
    const auto indices = buffer.DenseAccessor(view, UnsignedIntComponent, scene.Indices.size(), "SCALAR");
    primitive += "},\"indices\":" + std::to_string(indices) + ",\"material\":0";

    std::string animation;
    if (scene.VertexFrames.size() > 1)
    {
        const auto targetCount = scene.VertexFrames.size() - 1;
        std::vector<std::string> targets;
        std::vector<std::uint32_t> weightIndices;
        std::vector<float> times;
        times.push_back(scene.VertexFrames.front().Time);
        std::vector<float> difference(base.size());
        for (std::size_t index = 1; index < scene.VertexFrames.size(); ++index)
        {
            const auto &frame = scene.VertexFrames[index];
            for (std::size_t value = 0; value < base.size(); ++value)
                difference[value] = frame.Positions[value] - base[value];
            if (!IsFinite(difference))
                return {};
            targets.push_back("{\"POSITION\":" + std::to_string(buffer.PositionAccessor(difference)) + '}');
            times.push_back(frame.Time);
            weightIndices.push_back(static_cast<std::uint32_t>(index * targetCount + index - 1));
        }
        const auto duration = static_cast<float>(scene.VertexDuration);
        if (duration > times.back())
        {
            weightIndices.push_back(static_cast<std::uint32_t>(times.size() * targetCount + targetCount - 1));
            times.push_back(duration);
        }

        primitive += ",\"targets\":" + Array(targets);
        const auto timeView = buffer.Words(std::span<const float>(times));
        const auto timeAccessor = buffer.DenseAccessor(timeView, FloatComponent, times.size(), "SCALAR",
                                                       ",\"min\":[" + Number(times.front()) + "],\"max\":[" +
                                                           Number(times.back()) + ']');
        const auto weights = buffer.WeightAccessor(times.size() * targetCount, weightIndices);
        std::vector<std::string> samplers, channels;
        const auto animate = [&](std::size_t output, std::size_t node, std::string_view path) {
            channels.push_back("{\"sampler\":" + std::to_string(samplers.size()) + ",\"target\":{\"node\":" + std::to_string(node) + ",\"path\":\"" +
                               std::string(path) + "\"}}");
            samplers.push_back("{\"input\":" + std::to_string(timeAccessor) + ",\"output\":" + std::to_string(output) + ",\"interpolation\":\"LINEAR\"}");
        };
        animate(weights, 0, "weights");
        const auto keys = [&](const auto &values, std::string_view type) {
            std::vector<float> data;
            for (std::size_t i = 0; i < times.size(); ++i) // the last pose may be held for a while
            {
                const auto &value = values[std::min(i, values.size() - 1)];
                data.insert(data.end(), value.begin(), value.end());
            }
            return buffer.DenseAccessor(buffer.Words(std::span<const float>(data)), FloatComponent, times.size(), type);
        };
        for (std::size_t i = 0; i < scene.Attachments.size(); ++i)
        {
            animate(keys(scene.Attachments[i].Translations, "VEC3"), i + 1, "translation");
            animate(keys(scene.Attachments[i].Rotations, "VEC4"), i + 1, "rotation");
        }
        animation = ",\"animations\":[{\"name\":\"SiN vertex animation\",\"samplers\":" + Array(samplers) + ",\"channels\":" + Array(channels) + "}]";
    }

    std::string images;
    std::string material = "{\"doubleSided\":true,\"pbrMetallicRoughness\":{\"metallicFactor\":0,\"roughnessFactor\":1";
    bool transparent = false;
    if (!scene.Uvs.empty() && !scene.Parts.empty() && scene.Parts.front().Texture)
    {
        const auto &texture = *scene.Parts.front().Texture;
        if (std::uint64_t{texture.Width} * texture.Height > MaxTextureBytes / 4)
            return {};
        const auto png = EncodePng(texture);
        if (!png)
            return {};
        const auto pngView = buffer.Blob(*png);
        images = ",\"images\":[{\"bufferView\":" + std::to_string(pngView) +
                 ",\"mimeType\":\"image/png\"}],\"textures\":[{\"source\":0}]";
        material += ",\"baseColorTexture\":{\"index\":0}";
        for (std::size_t i = 3; i < texture.Rgba.size(); i += 4)
            if (texture.Rgba[i] != 255)
            {
                transparent = true;
                break;
            }
    }
    material += '}';
    if (transparent)
        material += ",\"alphaMode\":\"BLEND\"";
    material += '}';

    // An empty node for each place of another model: make it the parent of the weapon to put it in the hand.
    std::vector<std::string> nodes{"{\"mesh\":0}"}, roots{"0"};
    const auto numbers = [](const auto &values) {
        std::vector<std::string> items;
        for (const auto value : values)
            items.push_back(Number(value));
        return Array(items);
    };
    for (const auto &attachment : scene.Attachments)
    {
        roots.push_back(std::to_string(nodes.size()));
        nodes.push_back("{\"name\":" + Gltf::Quote(attachment.Name) + ",\"translation\":" + numbers(attachment.Translations.front()) +
                        ",\"rotation\":" + numbers(attachment.Rotations.front()) + '}');
    }

    return "{\"asset\":{\"version\":\"2.0\",\"generator\":\"Dragon UnPACKer++\"},\"scene\":0,"
           "\"scenes\":[{\"nodes\":" + Array(roots) + "}],\"nodes\":" + Array(nodes) + ",\"meshes\":[{\"primitives\":[" +
           primitive + "}]}],\"materials\":[" + material + ']' + images + animation + buffer.Finish();
}
} // namespace Dup::Core
