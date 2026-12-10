// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at http://mozilla.org/MPL/2.0/.

#include "Core/SinBsp.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <limits>
#include <locale>
#include <sstream>
#include <utility>

namespace Dup::Core
{
namespace
{
// Record layouts cross-checked against the Retail SiN map directory and the
// SiN declarations in Quake III Arena's code/bspc/sinfiles.h.
enum LumpIndex
{
    Entities,
    Vertices = 2,
    TextureInfo = 5,
    Faces = 6,
    Edges = 11,
    SurfaceEdges,
    Models
};
struct LumpType
{
    std::string_view Name;
    std::size_t Stride;
};
constexpr auto LumpTypes = std::to_array<LumpType>({
    {"entities", 0},      {"planes", 20}, {"vertices", 12},    {"visibility", 0},  {"nodes", 28},
    {"textureInfo", 180}, {"faces", 36},  {"lighting", 0},     {"leaves", 28},     {"leafFaces", 2},
    {"leafBrushes", 2},   {"edges", 4},   {"surfaceEdges", 4}, {"models", 48},     {"brushes", 12},
    {"brushSides", 8},    {"pop", 0},     {"areas", 8},        {"areaPortals", 8}, {"lightInfo", 60},
});
constexpr std::size_t HeaderSize = 8 + 8 * LumpTypes.size();
constexpr std::size_t MaxVertices = 65536; // edge endpoints are unsigned 16-bit indices
constexpr std::size_t MaxFaceEdges = 1000000;
constexpr std::uint32_t InvisibleSurface = 0x4 | 0x80; // sky and nodraw
constexpr auto Unmapped = std::numeric_limits<std::uint32_t>::max();
using Bytes = std::span<const std::byte>;

auto U16(Bytes bytes, std::size_t offset) -> std::uint32_t
{
    return std::to_integer<std::uint32_t>(bytes[offset]) | std::to_integer<std::uint32_t>(bytes[offset + 1]) << 8;
}

auto U32(Bytes bytes, std::size_t offset) -> std::uint32_t
{
    return U16(bytes, offset) | U16(bytes, offset + 2) << 16;
}

struct Lump
{
    std::size_t Offset;
    Bytes Data;
};
using Directory = std::array<Lump, LumpTypes.size()>;

auto ReadDirectory(Bytes bytes) -> std::optional<Directory>
{
    if (bytes.size() < HeaderSize || !IsSinBsp(bytes))
        return std::nullopt;

    Directory directory;
    std::vector<std::pair<std::size_t, std::size_t>> ranges;
    for (std::size_t i = 0; i < LumpTypes.size(); ++i)
    {
        const std::size_t offset = U32(bytes, 8 + i * 8);
        const std::size_t length = U32(bytes, 12 + i * 8);
        const auto stride = LumpTypes[i].Stride;
        if (offset > bytes.size() || length > bytes.size() - offset || (stride != 0 && length % stride != 0) ||
            (length != 0 && offset < HeaderSize))
            return std::nullopt;
        directory[i] = {offset, bytes.subspan(offset, length)};
        if (length != 0)
            ranges.emplace_back(offset, offset + length);
    }
    std::ranges::sort(ranges);
    for (std::size_t i = 1; i < ranges.size(); ++i)
        if (ranges[i - 1].second > ranges[i].first)
            return std::nullopt;
    return directory;
}

auto ReadWorld(const Directory &directory, std::size_t &worldFaceCount,
               std::size_t &visibleFaceCount) -> std::optional<Mesh>
{
    const auto vertices = directory[Vertices].Data;
    const auto edges = directory[Edges].Data;
    const auto surfaceEdges = directory[SurfaceEdges].Data;
    const auto faces = directory[Faces].Data;
    const auto textures = directory[TextureInfo].Data;
    const auto models = directory[Models].Data;
    if (models.empty() || vertices.size() / 12 > MaxVertices)
        return std::nullopt;

    const std::size_t firstFace = U32(models, 40);
    worldFaceCount = U32(models, 44);
    const auto faceCount = faces.size() / 36;
    if (firstFace > faceCount || worldFaceCount > faceCount - firstFace || worldFaceCount > MaxFaceEdges / 3)
        return std::nullopt;

    Mesh mesh;
    std::vector<std::uint32_t> remap(vertices.size() / 12, Unmapped);
    std::vector<std::uint32_t> polygon;
    std::size_t visitedEdges = 0;
    for (std::size_t i = firstFace; i < firstFace + worldFaceCount; ++i)
    {
        const std::size_t face = i * 36;
        const std::size_t first = U32(faces, face + 4);
        const std::size_t count = U16(faces, face + 8);
        const std::size_t texture = U16(faces, face + 10);
        const auto surfaceEdgeCount = surfaceEdges.size() / 4;
        if (first > surfaceEdgeCount || count < 3 || count > surfaceEdgeCount - first ||
            texture >= textures.size() / 180 || count > MaxFaceEdges - visitedEdges)
            return std::nullopt;
        visitedEdges += count;
        if ((U32(textures, texture * 180 + 32) & InvisibleSurface) != 0)
            continue;

        polygon.clear();
        std::uint32_t firstVertex = 0, expectedVertex = 0;
        for (std::size_t j = first; j < first + count; ++j)
        {
            const auto signedEdge = std::bit_cast<std::int32_t>(U32(surfaceEdges, j * 4));
            const bool reverse = signedEdge < 0;
            const auto edge = static_cast<std::size_t>(reverse ? -std::int64_t{signedEdge} : signedEdge);
            if (edge >= edges.size() / 4)
                return std::nullopt;
            const auto source = U16(edges, edge * 4 + (reverse ? 2 : 0));
            const auto target = U16(edges, edge * 4 + (reverse ? 0 : 2));
            if (source >= remap.size() || (j != first && source != expectedVertex))
                return std::nullopt;
            if (j == first)
                firstVertex = source;
            expectedVertex = target;

            auto &vertex = remap[source];
            if (vertex == Unmapped)
            {
                const std::size_t position = source * 12;
                const std::array point{
                    std::bit_cast<float>(U32(vertices, position)),
                    std::bit_cast<float>(U32(vertices, position + 8)),
                    -std::bit_cast<float>(U32(vertices, position + 4)),
                };
                for (auto coordinate : point)
                    if (!std::isfinite(coordinate) || std::abs(coordinate) > std::numeric_limits<float>::max() / 4)
                        return std::nullopt;
                vertex = static_cast<std::uint32_t>(mesh.Positions.size() / 3);
                for (std::size_t axis = 0; axis < point.size(); ++axis)
                {
                    mesh.Min[axis] = vertex == 0 ? point[axis] : std::min(mesh.Min[axis], point[axis]);
                    mesh.Max[axis] = vertex == 0 ? point[axis] : std::max(mesh.Max[axis], point[axis]);
                }
                mesh.Positions.insert(mesh.Positions.end(), point.begin(), point.end());
            }
            polygon.push_back(vertex);
        }
        if (expectedVertex != firstVertex)
            return std::nullopt;
        for (std::size_t j = 1; j + 1 < polygon.size(); ++j)
            mesh.Triangles.insert(mesh.Triangles.end(), {polygon[0], polygon[j], polygon[j + 1]});
        ++visibleFaceCount;
    }
    return mesh;
}
} // namespace

auto IsSinBsp(Bytes bytes) -> bool
{
    return bytes.size() >= 8 && std::string_view(reinterpret_cast<const char *>(bytes.data()), 4) == "RBSP" &&
           U32(bytes, 4) == 1;
}

auto DecodeSinBsp(Bytes bytes) -> std::optional<SinBsp>
{
    const auto directory = ReadDirectory(bytes);
    if (!directory)
        return std::nullopt;
    std::size_t worldFaces = 0, visibleFaces = 0;
    auto mesh = ReadWorld(*directory, worldFaces, visibleFaces);
    if (!mesh)
        return std::nullopt;

    SinBsp result;
    result.Geometry = std::move(*mesh);
    const auto entities = (*directory)[Entities].Data;
    if (!entities.empty())
    {
        std::string_view entityText(reinterpret_cast<const char *>(entities.data()), entities.size());
        entityText = entityText.substr(0, entityText.find('\0'));
        result.Entities = entityText;
    }

    std::ostringstream report;
    report.imbue(std::locale::classic());
    report << "{\n  \"format\": \"SiN RBSP\",\n  \"version\": 1,\n  \"worldFaceCount\": " << worldFaces
           << ",\n  \"previewFaceCount\": " << visibleFaces
           << ",\n  \"previewVertexCount\": " << result.Geometry.Positions.size() / 3
           << ",\n  \"previewTriangleCount\": " << result.Geometry.Triangles.size() / 3
           << ",\n  \"brushSubmodelCount\": " << (*directory)[Models].Data.size() / 48 - 1 << ",\n  \"lumps\": [\n";
    for (std::size_t i = 0; i < directory->size(); ++i)
    {
        const auto &lump = (*directory)[i];
        const auto &type = LumpTypes[i];
        if (i != 0)
            report << ",\n";
        report << "    {\"name\": \"" << type.Name << "\", \"offset\": " << lump.Offset
               << ", \"size\": " << lump.Data.size();
        if (type.Stride != 0)
            report << ", \"records\": " << lump.Data.size() / type.Stride;
        report << '}';
    }
    report << "\n  ]\n}\n";
    result.Report = std::move(report).str();
    return result;
}
} // namespace Dup::Core
