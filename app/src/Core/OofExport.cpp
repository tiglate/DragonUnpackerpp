// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at http://mozilla.org/MPL/2.0/.

#include "Core/OofExport.h"

#include "Core/GltfHelpers.h"
#include "Core/OofRender.h"
#include "Core/PngEncoder.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <limits>
#include <map>
#include <set>
#include <span>
#include <string_view>
#include <tuple>

namespace Dup::Core
{
namespace
{
using namespace Gltf;
constexpr std::size_t MaxCorners = 1000000;
constexpr std::size_t MaxSubobjects = 4096;
constexpr std::size_t MaxSamples = 4096;
constexpr std::uint64_t MaxAnimationWork = 32U * 1024U * 1024U;
constexpr double AnimationSeconds = 4; // same normalized duration as ModelViewer
auto Finite(double value, double fallback = 0) -> double
{
    return std::isfinite(value) ? value : fallback;
}

auto VectorText(const OofVec3 &point, bool mirror = false) -> std::string
{
    return "[" + Dud::GltfWriter::Num(Finite(point[0])) + ',' + Dud::GltfWriter::Num(Finite(point[1])) + ',' +
           Dud::GltfWriter::Num(Finite(point[2]) * (mirror ? -1 : 1)) + ']';
}

auto UnitNormal(const OofVec3 &normal, const OofVec3 &fallback) -> OofVec3
{
    const auto normalized = [](const OofVec3 &v) -> std::optional<OofVec3> {
        const double length = std::hypot(static_cast<double>(v[0]), static_cast<double>(v[1]), static_cast<double>(v[2]));
        if (!std::isfinite(length) || length <= 1e-12)
            return std::nullopt;
        return OofVec3{static_cast<float>(v[0] / length), static_cast<float>(v[1] / length), static_cast<float>(-v[2] / length)};
    };
    if (const auto value = normalized(normal))
        return *value;
    return normalized(fallback).value_or(OofVec3{0, 1, 0});
}

auto Alpha(const OofSubobject &subobject, std::size_t vertex) -> float
{
    return vertex < subobject.Alpha.size() ? static_cast<float>(std::clamp(Finite(subobject.Alpha[vertex], 1), 0.0, 1.0)) : 1.0f;
}

struct Primitive
{
    std::vector<float> Positions, Normals, Uvs, Colors;
    std::vector<std::uint32_t> Indices;
};

void AddFace(Primitive &primitive, const OofSubobject &subobject, const OofFace &face)
{
    const auto base = static_cast<std::uint32_t>(primitive.Positions.size() / 3);
    for (const auto &corner : face.Corners)
    {
        Require(corner.Vertex >= 0 && static_cast<std::size_t>(corner.Vertex) < subobject.Positions.size());
        const auto vertex = static_cast<std::size_t>(corner.Vertex);
        const auto &point = subobject.Positions[vertex];
        Require(std::ranges::all_of(point, [](float f) { return std::isfinite(f); }));
        const auto normal = UnitNormal(vertex < subobject.Normals.size() ? subobject.Normals[vertex] : face.Normal, face.Normal);
        primitive.Positions.insert(primitive.Positions.end(), {point[0], point[1], -point[2]});
        primitive.Normals.insert(primitive.Normals.end(), normal.begin(), normal.end());
        // Both OOF and glTF use a top-left texture origin.
        primitive.Uvs.insert(primitive.Uvs.end(), {static_cast<float>(Finite(corner.U)), static_cast<float>(Finite(corner.V))});
        primitive.Colors.insert(primitive.Colors.end(), {1, 1, 1, Alpha(subobject, vertex)});
    }
    // Negating Z reflects the coordinate system; reverse the winding to match.
    for (std::uint32_t i = 1; i + 1 < face.Corners.size(); ++i)
        primitive.Indices.insert(primitive.Indices.end(), {base, base + i + 1, base + i});
}

auto WritePrimitive(Dud::GltfWriter &writer, const Primitive &primitive, std::size_t material) -> std::string
{
    std::array<double, 3> lower{}, upper{};
    for (std::size_t axis = 0; axis < 3; ++axis)
        lower[axis] = upper[axis] = primitive.Positions[axis];
    for (std::size_t i = 3; i < primitive.Positions.size(); ++i)
    {
        const auto axis = i % 3;
        lower[axis] = std::min(lower[axis], static_cast<double>(primitive.Positions[i]));
        upper[axis] = std::max(upper[axis], static_cast<double>(primitive.Positions[i]));
    }
    const auto positions = Accessor(writer, std::span(primitive.Positions), FloatComponent, "VEC3", 3, VertexBuffer, lower.data(), upper.data());
    const auto normals = Accessor(writer, std::span(primitive.Normals), FloatComponent, "VEC3", 3, VertexBuffer);
    const auto uv = Accessor(writer, std::span(primitive.Uvs), FloatComponent, "VEC2", 2, VertexBuffer);
    const auto colors = Accessor(writer, std::span(primitive.Colors), FloatComponent, "VEC4", 4, VertexBuffer);
    const auto indices = Accessor(writer, std::span(primitive.Indices), UIntComponent, "SCALAR", 1, IndexBuffer);
    return "{\"attributes\":{\"POSITION\":" + std::to_string(positions) + ",\"NORMAL\":" + std::to_string(normals) +
           ",\"TEXCOORD_0\":" + std::to_string(uv) + ",\"COLOR_0\":" + std::to_string(colors) +
           "},\"indices\":" + std::to_string(indices) + ",\"material\":" + std::to_string(material) + '}';
}

struct TextureInfo
{
    int Index{-1};
    bool Alpha{false};
    bool Examined{false};
};

class MaterialTable
{
  public:
    MaterialTable(Dud::GltfWriter &writer, const OofScene &scene)
        : Writer(writer), Scene(scene), TextureInfoByName(scene.Model->Textures.size())
    {
    }

    auto ForFace(const OofFace &face, bool alpha) -> std::size_t
    {
        Require(face.Texture >= -1 && (face.Texture < 0 || static_cast<std::size_t>(face.Texture) < TextureInfoByName.size()));
        const auto *texture = face.Texture >= 0 ? &Texture(static_cast<std::size_t>(face.Texture)) : nullptr;
        alpha |= texture && texture->Alpha;
        const auto key = std::tuple{face.Texture, face.Texture >= 0 ? std::array<std::uint8_t, 3>{} : face.Color, alpha};
        if (const auto found = Lookup.find(key); found != Lookup.end())
            return found->second;
        const auto index = Materials.size();
        std::string material;
        if (face.Texture >= 0)
        {
            const auto &name = Scene.Model->Textures[static_cast<std::size_t>(face.Texture)];
            material = "{\"name\":" + Quote(name) + ",\"extras\":{\"oofTextureResolved\":" +
                       (texture->Index >= 0 ? "true" : "false") + "},\"pbrMetallicRoughness\":{";
            if (texture->Index >= 0)
                material += "\"baseColorTexture\":{\"index\":" + std::to_string(texture->Index) + "},";
        }
        else
        {
            std::string name{"rgb"};
            std::string color{"["};
            for (const auto byte : face.Color)
            {
                name += '_' + std::to_string(byte);
                const double s = byte / 255.0;
                const double linear = s <= 0.04045 ? s / 12.92 : std::pow((s + 0.055) / 1.055, 2.4);
                color += Dud::GltfWriter::Num(linear) + ',';
            }
            material = "{\"name\":" + Quote(name) + ",\"pbrMetallicRoughness\":{\"baseColorFactor\":" + color + "1],";
        }
        material += "\"metallicFactor\":0,\"roughnessFactor\":1}";
        if (alpha)
            material += ",\"alphaMode\":\"BLEND\"";
        Materials.push_back(material + '}');
        Lookup.emplace(key, index);
        return index;
    }

    std::vector<std::string> Materials, Images, Textures;

  private:
    auto Texture(std::size_t index) -> const TextureInfo &
    {
        auto &result = TextureInfoByName[index];
        if (result.Examined)
            return result;
        result.Examined = true;
        if (index >= Scene.Materials.size() || !Scene.Materials[index].Image)
            return result;
        const auto &image = *Scene.Materials[index].Image;
        Require(image.Rgba.size() <= MaxBinaryBytes && static_cast<std::uint64_t>(image.Width) * image.Height <= MaxBinaryBytes / 4);
        const auto png = EncodePng(image);
        Require(png.has_value());
        const auto view = Blob(Writer, *png);
        const auto name = Quote(Scene.Model->Textures[index]);
        Images.push_back("{\"name\":" + name + ",\"bufferView\":" + std::to_string(view) + ",\"mimeType\":\"image/png\"}");
        result.Index = static_cast<int>(Textures.size());
        Textures.push_back("{\"name\":" + name + ",\"source\":" + std::to_string(Images.size() - 1) + '}');
        for (std::size_t i = 3; i < image.Rgba.size(); i += 4)
            result.Alpha |= image.Rgba[i] != 255;
        return result;
    }

    Dud::GltfWriter &Writer;
    const OofScene &Scene;
    std::vector<TextureInfo> TextureInfoByName;
    std::map<std::tuple<std::int32_t, std::array<std::uint8_t, 3>, bool>, std::size_t> Lookup;
};

using Quaternion = std::array<float, 4>;

auto RotationQuaternion(OofMatrix matrix) -> Quaternion
{
    // A reflection S = diag(1,1,-1) converts a local rotation to S R S.
    for (std::size_t i = 0; i < 2; ++i)
    {
        matrix[i][2] = -matrix[i][2];
        matrix[2][i] = -matrix[2][i];
    }
    const auto component = [&](std::size_t r, std::size_t c) { return matrix[r][c]; };
    Quaternion q{};
    const double trace = matrix[0][0] + matrix[1][1] + matrix[2][2];
    if (trace > 0)
    {
        const auto scale = 2 * std::sqrt(1 + trace);
        q = {static_cast<float>((component(2, 1) - component(1, 2)) / scale),
             static_cast<float>((component(0, 2) - component(2, 0)) / scale),
             static_cast<float>((component(1, 0) - component(0, 1)) / scale), static_cast<float>(scale / 4)};
    }
    else
    {
        std::size_t i = matrix[1][1] > matrix[0][0] ? 1 : 0;
        if (matrix[2][2] > matrix[i][i])
            i = 2;
        const auto j = (i + 1) % 3, k = (i + 2) % 3;
        const auto scale = 2 * std::sqrt(std::max(0.0, 1 + component(i, i) - component(j, j) - component(k, k)));
        Require(scale > 1e-12);
        q[i] = static_cast<float>(scale / 4);
        q[j] = static_cast<float>((component(j, i) + component(i, j)) / scale);
        q[k] = static_cast<float>((component(k, i) + component(i, k)) / scale);
        q[3] = static_cast<float>((component(k, j) - component(j, k)) / scale);
    }
    double length = 0;
    for (const double value : q)
        length += value * value;
    Require(std::isfinite(length) && length > 1e-12);
    for (auto &value : q)
        value = static_cast<float>(value / std::sqrt(length));
    return q;
}

template <typename Key>
void AddTrackTimes(const std::vector<OofTrack<Key>> &tracks, std::set<float> &times, std::uint64_t &work)
{
    for (const auto &track : tracks)
    {
        work += track.Keys.size();
        if (track.Keys.size() < 2)
            continue;
        const auto duration = static_cast<double>(track.MaxTick) - track.MinTick;
        for (std::size_t i = 0; i < track.Keys.size() && times.size() <= MaxSamples; ++i)
        {
            const auto u = track.Timed && duration > 0 ? (static_cast<double>(track.Keys[i].Tick) - track.MinTick) / duration
                                                       : static_cast<double>(i) / static_cast<double>(track.Keys.size() - 1);
            if (u >= 0 && u <= 1)
                times.insert(static_cast<float>(AnimationSeconds * u));
        }
    }
}

auto SampleTimes(const OofModel &model, std::set<std::string> &notes) -> std::vector<float>
{
    std::set<float> times;
    std::uint64_t work = model.Subobjects.size();
    AddTrackTimes(model.Rotation, times, work);
    AddTrackTimes(model.Position, times, work);
    std::size_t steps = 120;
    for (const auto &subobject : model.Subobjects)
    {
        if (const auto period = ParseOofProperties(subobject.Properties).RotateSeconds)
        {
            const auto needed = 16 * AnimationSeconds / *period;
            if (needed > MaxSamples - 1)
                notes.insert("A procedural rotation exceeds the animation sampling limit.");
            steps = std::max(steps, static_cast<std::size_t>(std::min(needed, static_cast<double>(MaxSamples - 1))) + 1);
        }
    }
    const auto allowed = static_cast<std::size_t>(std::min<std::uint64_t>(MaxSamples, MaxAnimationWork / std::max<std::uint64_t>(1, work)));
    Require(allowed >= 2);
    if (times.size() + steps + 1 > allowed)
    {
        notes.insert("Animation sampling was reduced to fit the export limit; original keys are included in node extras.");
        times.clear();
        steps = std::min(steps, allowed - 1);
    }
    for (std::size_t i = 0; i <= steps; ++i)
        times.insert(static_cast<float>(AnimationSeconds * static_cast<double>(i) / static_cast<double>(steps)));
    return {times.begin(), times.end()};
}

auto Animation(Dud::GltfWriter &writer, const OofModel &model, std::set<std::string> &notes) -> std::string
{
    struct Motion
    {
        bool Rotating{false}, Translating{false};
        std::vector<float> Rotation, Translation;
    };
    std::vector<Motion> motion(model.Subobjects.size());
    bool anyMotion = false;
    for (std::size_t i = 0; i < motion.size(); ++i)
    {
        motion[i].Rotating = i < model.Rotation.size() && !model.Rotation[i].Keys.empty();
        motion[i].Translating = i < model.Position.size() && !model.Position[i].Keys.empty();
        anyMotion |= motion[i].Rotating || motion[i].Translating;
    }
    if (!anyMotion)
        return {};
    const auto times = SampleTimes(model, notes);
    for (const auto time : times)
    {
        const auto pose = EvaluateOofPose(model, {false, time / AnimationSeconds, time});
        notes.insert(pose.Notes.begin(), pose.Notes.end());
        for (std::size_t i = 0; i < motion.size(); ++i)
        {
            auto &track = motion[i];
            if (track.Rotating)
            {
                auto q = RotationQuaternion(pose.Local[i].R);
                if (!track.Rotation.empty())
                {
                    float dot = 0;
                    for (std::size_t axis = 0; axis < 4; ++axis)
                        dot += q[axis] * track.Rotation[track.Rotation.size() - 4 + axis];
                    if (dot < 0)
                        for (auto &value : q)
                            value = -value;
                }
                track.Rotation.insert(track.Rotation.end(), q.begin(), q.end());
            }
            if (track.Translating)
            {
                const auto &t = pose.Local[i].T;
                for (const double value : t)
                    Require(std::isfinite(value) && std::abs(value) <= std::numeric_limits<float>::max());
                track.Translation.insert(track.Translation.end(), {static_cast<float>(t[0]), static_cast<float>(t[1]), static_cast<float>(-t[2])});
            }
        }
    }
    const double lower = times.front(), upper = times.back();
    const auto input = Accessor(writer, std::span(times), FloatComponent, "SCALAR", 1, 0, &lower, &upper);
    std::vector<std::string> samplers, channels;
    const auto channel = [&](std::size_t node, int output, std::string_view path) {
        channels.push_back("{\"sampler\":" + std::to_string(samplers.size()) + ",\"target\":{\"node\":" +
                           std::to_string(node) + ",\"path\":\"" + std::string(path) + "\"}}");
        samplers.push_back("{\"input\":" + std::to_string(input) + ",\"output\":" + std::to_string(output) + ",\"interpolation\":\"LINEAR\"}");
    };
    for (std::size_t i = 0; i < motion.size(); ++i)
    {
        const auto &track = motion[i];
        if (track.Rotating)
            channel(i, Accessor(writer, std::span(track.Rotation), FloatComponent, "VEC4", 4), "rotation");
        if (track.Translating)
            channel(i, Accessor(writer, std::span(track.Translation), FloatComponent, "VEC3", 3), "translation");
    }
    return ",\"animations\":[{\"name\":\"OOF viewer animation\",\"extras\":{\"durationBasis\":\"Viewer 4-second normalized timeline\","
           "\"sampledInterpolation\":true},\"samplers\":" + Array(samplers) + ",\"channels\":" + Array(channels) + "}]";
}

template <typename Key>
auto TrackExtras(const OofTrack<Key> &track) -> std::string
{
    std::string result = "{\"timed\":";
    result += track.Timed ? "true" : "false";
    result += ",\"minTick\":" + std::to_string(track.MinTick) + ",\"maxTick\":" + std::to_string(track.MaxTick) + ",\"keys\":[";
    for (std::size_t i = 0; i < track.Keys.size(); ++i)
    {
        const auto &key = track.Keys[i];
        if (i)
            result += ',';
        result += "{\"tick\":" + std::to_string(key.Tick);
        if constexpr (std::is_same_v<Key, OofRotationKey>)
            result += ",\"axis\":" + VectorText(key.Axis) + ",\"angle\":" + std::to_string(key.Angle);
        else
            result += ",\"position\":" + VectorText(key.Position);
        result += '}';
    }
    return result + "]}";
}

auto NodeExtras(const OofModel &model, std::size_t i) -> std::string
{
    const auto &subobject = model.Subobjects[i];
    std::string text = "{\"oofProperties\":" + Quote(subobject.Properties) + ",\"movementType\":" +
                       std::to_string(subobject.MovementType) + ",\"movementAxis\":" + std::to_string(subobject.MovementAxis);
    if (i < model.Rotation.size() && !model.Rotation[i].Keys.empty())
        text += ",\"sourceRotation\":" + TrackExtras(model.Rotation[i]);
    if (i < model.Position.size() && !model.Position[i].Keys.empty())
        text += ",\"sourcePosition\":" + TrackExtras(model.Position[i]);
    return text + '}';
}

void ValidateHierarchy(const OofModel &model)
{
    const auto count = model.Subobjects.size();
    Require(count > 0 && count <= MaxSubobjects);
    for (const auto &subobject : model.Subobjects)
        Require(subobject.Parent >= -1 && (subobject.Parent == -1 || static_cast<std::size_t>(subobject.Parent) < count));
    for (const auto &subobject : model.Subobjects)
    {
        std::size_t depth = 0;
        for (auto parent = subobject.Parent; parent != -1; parent = model.Subobjects[static_cast<std::size_t>(parent)].Parent)
            Require(++depth <= count);
    }
}

auto Export(const OofScene &scene) -> std::string
{
    Require(scene.Model != nullptr);
    const auto &model = *scene.Model;
    ValidateHierarchy(model);
    Dud::GltfWriter writer;
    MaterialTable materials(writer, scene);
    std::vector<std::string> meshes, nodes, roots;
    std::vector<std::vector<std::string>> children(model.Subobjects.size());
    for (std::size_t i = 0; i < model.Subobjects.size(); ++i)
    {
        const auto parent = model.Subobjects[i].Parent;
        if (parent < 0)
            roots.push_back(std::to_string(i));
        else
            children[static_cast<std::size_t>(parent)].push_back(std::to_string(i));
    }
    std::size_t corners = 0;
    for (std::size_t i = 0; i < model.Subobjects.size(); ++i)
    {
        const auto &subobject = model.Subobjects[i];
        const auto name = Quote(subobject.Name.empty() ? "subobject" + std::to_string(i) : subobject.Name);
        std::string node = "{\"name\":" + name + ",\"translation\":" + VectorText(subobject.Offset, true) +
                           ",\"extras\":" + NodeExtras(model, i);
        if (!children[i].empty())
            node += ",\"children\":" + Array(children[i]);
        std::map<std::size_t, Primitive> primitives;
        for (const auto &face : subobject.Faces)
        {
            if (face.Corners.size() < 3)
                continue;
            Require(face.Corners.size() <= MaxCorners - corners);
            corners += face.Corners.size();
            const auto alpha = std::ranges::any_of(face.Corners, [&](const auto &corner) {
                Require(corner.Vertex >= 0 && static_cast<std::size_t>(corner.Vertex) < subobject.Positions.size());
                return Alpha(subobject, static_cast<std::size_t>(corner.Vertex)) < 1;
            });
            AddFace(primitives[materials.ForFace(face, alpha)], subobject, face);
        }
        if (!primitives.empty())
        {
            std::vector<std::string> mesh;
            for (const auto &[material, primitive] : primitives)
                mesh.push_back(WritePrimitive(writer, primitive, material));
            node += ",\"mesh\":" + std::to_string(meshes.size());
            meshes.push_back("{\"name\":" + name + ",\"primitives\":" + Array(mesh) + '}');
        }
        nodes.push_back(node + '}');
    }
    Require(!meshes.empty());
    std::set<std::string> notes(model.Notes.begin(), model.Notes.end());
    const auto animation = Animation(writer, model, notes);
    std::vector<std::string> noteTexts;
    for (const auto &note : notes)
        noteTexts.push_back(Quote(note));
    std::string text = "{\"asset\":{\"version\":\"2.0\",\"generator\":\"Dragon UnPACKer++\"},\"scene\":0,"
                       "\"scenes\":[{\"nodes\":" + Array(roots) + "}],\"nodes\":" + Array(nodes) + ",\"meshes\":" +
                       Array(meshes) + ",\"materials\":" + Array(materials.Materials);
    if (!materials.Images.empty())
        text += ",\"images\":" + Array(materials.Images) + ",\"textures\":" + Array(materials.Textures);
    text += animation + ",\"extras\":{\"oofVersion\":" + std::to_string(model.RawVersion) + ",\"notes\":" + Array(noteTexts) + "},"
            "\"accessors\":" + Array(writer._accessors) + ",\"bufferViews\":" + Array(writer._views) +
            ",\"buffers\":[{\"byteLength\":" + std::to_string(writer._buffer.size()) +
            ",\"uri\":\"data:application/octet-stream;base64," + Dud::Base64(writer._buffer) + "\"}]}";
    return text;
}
} // namespace

auto ExportOofGltf(const OofScene &scene) -> std::string
{
    try
    {
        return Export(scene);
    }
    catch (const ExportFailure &)
    {
        return {};
    }
}
} // namespace Dup::Core
