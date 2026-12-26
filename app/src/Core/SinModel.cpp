// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at http://mozilla.org/MPL/2.0/.

#include "Core/SinModel.h"

#include <bit>
#include <cmath>
#include <cstring>
#include <iomanip>
#include <limits>
#include <locale>
#include <sstream>
#include <utility>

namespace Dup::Core
{
namespace
{
constexpr std::size_t SbmHeader = 28;
constexpr std::size_t SbmGroupSize = 24;
constexpr std::size_t SbmUvSize = 8;
constexpr std::size_t SbmTriangleSize = 16;
constexpr std::size_t SamHeader = 128;
constexpr std::size_t SamFrameSize = 44;
constexpr std::size_t SamVertexSize = 4;

auto Byte(std::span<const std::byte> bytes, std::size_t offset) -> std::uint32_t
{
    return std::to_integer<std::uint32_t>(bytes[offset]);
}

auto U16(std::span<const std::byte> bytes, std::size_t offset) -> std::uint32_t
{
    return Byte(bytes, offset) | (Byte(bytes, offset + 1) << 8);
}

auto U32(std::span<const std::byte> bytes, std::size_t offset) -> std::uint32_t
{
    return U16(bytes, offset) | (U16(bytes, offset + 2) << 16);
}

auto F32(std::span<const std::byte> bytes, std::size_t offset) -> float
{
    return std::bit_cast<float>(U32(bytes, offset));
}
} // namespace

auto ParseSinSbm(std::span<const std::byte> bytes) -> std::optional<SinMesh>
{
    if (bytes.size() < SbmHeader || std::memcmp(bytes.data(), "SBM ", 4) != 0 || U32(bytes, 4) != 1)
        return std::nullopt;

    SinMesh mesh;
    mesh.VertexCount = U32(bytes, 8);
    const std::size_t uvCount = U32(bytes, 12);
    const std::size_t groupCount = U32(bytes, 16);
    const std::size_t uvOffset = U32(bytes, 20);
    if (U32(bytes, 24) != bytes.size() || mesh.VertexCount == 0 || uvCount == 0 || groupCount == 0 ||
        uvOffset < SbmHeader || uvOffset > bytes.size() || groupCount > (uvOffset - SbmHeader) / SbmGroupSize ||
        uvCount > (bytes.size() - uvOffset) / SbmUvSize)
        return std::nullopt;

    mesh.Uvs.reserve(uvCount);
    for (std::size_t i = 0; i < uvCount; ++i)
    {
        const auto offset = uvOffset + i * SbmUvSize;
        const float u = F32(bytes, offset);
        const float v = F32(bytes, offset + 4);
        if (!std::isfinite(u) || !std::isfinite(v))
            return std::nullopt;
        mesh.Uvs.push_back({u, v});
    }

    auto previousEnd = uvOffset + uvCount * SbmUvSize;
    for (std::size_t group = 0; group < groupCount; ++group)
    {
        // The three offsets in a group are relative to its header, not the file.
        const auto header = SbmHeader + group * SbmGroupSize;
        const std::size_t triangleCount = U32(bytes, header + 4);
        const std::size_t commandWords = U32(bytes, header + 8);
        const std::size_t commands = U32(bytes, header + 12);
        const std::size_t triangles = U32(bytes, header + 16);
        const std::size_t end = U32(bytes, header + 20);
        if (commands > triangles || triangles > end || end > bytes.size() - header ||
            commands + header < previousEnd || (triangles - commands) % 4 != 0 ||
            commandWords != (triangles - commands) / 4 || (end - triangles) % SbmTriangleSize != 0 ||
            triangleCount != (end - triangles) / SbmTriangleSize)
            return std::nullopt;

        mesh.Groups.push_back({U32(bytes, header), mesh.Triangles.size(), triangleCount});
        auto offset = header + triangles;
        for (std::size_t i = 0; i < triangleCount; ++i, offset += SbmTriangleSize)
        {
            SinTriangle triangle;
            for (std::size_t corner = 0; corner < triangle.Vertices.size(); ++corner)
            {
                triangle.Vertices[corner] = U16(bytes, offset + corner * 2);
                triangle.Uvs[corner] = U16(bytes, offset + 6 + corner * 2);
                if (triangle.Vertices[corner] >= mesh.VertexCount || triangle.Uvs[corner] >= uvCount)
                    return std::nullopt;
            }
            mesh.Triangles.push_back(triangle);
        }
        previousEnd = header + end;
    }
    if (mesh.Triangles.empty())
        return std::nullopt;
    return mesh;
}

auto ParseSinSam(std::span<const std::byte> bytes) -> std::optional<SinAnimation>
{
    if (bytes.size() < SamHeader || std::memcmp(bytes.data(), "SAM ", 4) != 0 || U32(bytes, 4) != 1)
        return std::nullopt;

    SinAnimation animation;
    animation.Duration = F32(bytes, 108);
    const std::size_t vertexCount = U32(bytes, 112);
    const std::size_t frameCount = U32(bytes, 116);
    const std::size_t frames = U32(bytes, 120);
    if (U32(bytes, 124) != bytes.size() || !std::isfinite(animation.Duration) || animation.Duration < 0 ||
        vertexCount == 0 || frameCount == 0 || frames < SamHeader || frames > bytes.size() ||
        frameCount > (bytes.size() - frames) / SamFrameSize)
        return std::nullopt;
    const auto tableEnd = frames + frameCount * SamFrameSize;
    const auto availableVertices = (bytes.size() - tableEnd) / SamVertexSize;
    if (vertexCount > availableVertices / frameCount)
        return std::nullopt;
    const auto frameBytes = vertexCount * SamVertexSize;

    auto previousEnd = tableEnd;
    animation.Frames.reserve(frameCount);
    for (std::size_t index = 0; index < frameCount; ++index)
    {
        const auto header = frames + index * SamFrameSize;
        const std::size_t offset = U32(bytes, header + 40);
        if (offset > bytes.size() - header || header + offset < previousEnd || frameBytes > bytes.size() - header - offset)
            return std::nullopt;

        SinPose pose;
        pose.Time = F32(bytes, header + 12);
        if (!std::isfinite(pose.Time) || pose.Time < 0)
            return std::nullopt;
        std::array<float, 3> scale, translation;
        for (std::size_t axis = 0; axis < scale.size(); ++axis)
        {
            scale[axis] = F32(bytes, header + 16 + axis * 4);
            translation[axis] = F32(bytes, header + 28 + axis * 4);
        }
        const auto begin = header + offset;
        pose.Positions.reserve(vertexCount);
        for (std::size_t vertex = 0; vertex < vertexCount; ++vertex)
        {
            const auto packed = begin + vertex * SamVertexSize;
            std::array<float, 3> position;
            for (std::size_t axis = 0; axis < position.size(); ++axis)
            {
                position[axis] = static_cast<float>(Byte(bytes, packed + axis)) * scale[axis] + translation[axis];
                if (!std::isfinite(position[axis]))
                    return std::nullopt;
            }
            // The fourth byte indexes the game renderer's lighting normals.
            pose.Positions.push_back(position);
        }
        animation.Frames.push_back(std::move(pose));
        previousEnd = begin + frameBytes;
    }
    return animation;
}

auto DescribeSinModelPart(std::span<const std::byte> bytes) -> std::string
{
    std::ostringstream report;
    report.imbue(std::locale::classic());
    report << std::setprecision(std::numeric_limits<float>::max_digits10);
    if (const auto mesh = ParseSinSbm(bytes))
    {
        report << "{\n  \"format\": \"SiN SBM\",\n  \"content\": \"triangles and texture coordinates; the positions are in a SAM file\",\n  \"vertexCount\": "
               << mesh->VertexCount << ",\n  \"textureCoordinateCount\": " << mesh->Uvs.size() << ",\n  \"triangles\": [";
        for (std::size_t i = 0; i < mesh->Triangles.size(); ++i)
        {
            const auto &t = mesh->Triangles[i];
            report << (i ? "," : "") << "\n    {\"vertices\": [" << t.Vertices[0] << ", " << t.Vertices[1] << ", " << t.Vertices[2] << "], \"uv\": [";
            for (std::size_t c = 0; c < 3; ++c)
                report << (c ? ", " : "") << '[' << mesh->Uvs[t.Uvs[c]][0] << ", " << mesh->Uvs[t.Uvs[c]][1] << ']';
            report << "]}";
        }
    }
    else if (const auto animation = ParseSinSam(bytes))
    {
        report << "{\n  \"format\": \"SiN SAM\",\n  \"content\": \"positions of the vertices in each frame; the triangles are in an SBM file\",\n  \"duration\": "
               << animation->Duration << ",\n  \"vertexCount\": " << animation->Frames.front().Positions.size() << ",\n  \"frames\": [";
        for (std::size_t i = 0; i < animation->Frames.size(); ++i)
        {
            const auto &frame = animation->Frames[i];
            report << (i ? "," : "") << "\n    {\"time\": " << frame.Time << ", \"positions\": [";
            for (std::size_t p = 0; p < frame.Positions.size(); ++p)
                report << (p ? ", " : "") << '[' << frame.Positions[p][0] << ", " << frame.Positions[p][1] << ", " << frame.Positions[p][2] << ']';
            report << "]}";
        }
    }
    else
        return {};
    report << "\n  ]\n}\n";
    return std::move(report).str();
}
} // namespace Dup::Core
