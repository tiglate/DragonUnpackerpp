// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at http://mozilla.org/MPL/2.0/.

#include "PathUtil.h"
#include "Registry.h"
#include "codecs/GltfWriter.h"
#include "codecs/PngWriter.h"
#include "codecs/SilverPalette.h"

#include <array>
#include <cmath>
#include <iomanip>
#include <locale>
#include <numeric>
#include <sstream>

namespace Dud
{
namespace
{
using Vec3 = std::array<float, 3>;
using Vec2 = std::array<float, 2>;

struct Chunk
{
    int64_t Start;
    int64_t End;

    auto Size() const -> int64_t { return End - Start; }
};

void Require(bool valid)
{
    if (!valid)
        throw Error(DUDI7_ERR_NOTFORMAT, "Invalid Silver mesh or chunk data");
}

// The original chunk walker (0x4d5d40) skips payload size + 8 bytes.
auto ReadChunk(Reader &file, int64_t limit, uint32_t type) -> Chunk
{
    Require(limit - file.Pos() >= 8 && file.U32() == type);
    const int64_t bytes = file.U32();
    Require(bytes <= limit - file.Pos());
    return {file.Pos(), file.Pos() + bytes};
}

enum class Coordinates
{
    Float,
    Fixed,
    NodeTranslation,
};

auto ReadVec3(Reader &file, Coordinates encoding) -> Vec3
{
    const std::array words{file.U32(), file.U32(), file.U32()};
    const Vec3 floats = std::bit_cast<Vec3>(words);
    // Some 32-bit hierarchy records already contain 16.16 translations.
    // Their integer bit patterns are NaNs or near-zero floats at the game's scale.
    const bool fixed = encoding == Coordinates::Fixed ||
                       (encoding == Coordinates::NodeTranslation && std::ranges::any_of(floats, [](float v) {
                           return !std::isfinite(v) || (v != 0 && std::fabs(v) < 1e-30f);
                       }));
    if (fixed)
    {
        Vec3 result;
        for (size_t i = 0; i < result.size(); ++i)
            result[i] = std::bit_cast<int32_t>(words[i]) / 65536.0f;
        return result;
    }
    Require(std::ranges::all_of(floats, [](float v) { return std::isfinite(v); }));
    return floats;
}

struct Texture
{
    uint32_t Width = 0;
    uint32_t Height = 0;
    std::vector<uint8_t> Indices;

    auto Uv(uint32_t offset, bool indexed, uint16_t color, uint16_t u, uint16_t v) const -> Vec2
    {
        if (Indices.empty() || offset >= Indices.size())
            return {};
        uint32_t x = offset % Width;
        uint32_t y = offset / Width;
        if (indexed)
        {
            // The first column of this material is its palette lookup ramp.
            uint32_t row = y;
            while (row < Height && Indices[row * Width + x] != color)
                ++row;
            if (row < Height)
                y = row;
        }
        else
        {
            x = std::min(x + u, Width - 1);
            y = std::min(y + v, Height - 1);
        }
        return {(x + 0.5f) / Width, (y + 0.5f) / Height};
    }
};

auto ReadTexture(Reader &file, Chunk chunk) -> Texture
{
    Require(chunk.Size() >= 28);
    file.Seek(chunk.Start + 4);
    Texture texture;
    texture.Width = file.U32();
    texture.Height = file.U32();
    file.Skip(4);
    const int64_t pixels = file.U32();
    file.Skip(4);
    const int64_t offset = file.U32(); // Relocated by the game's loader at 0x4d5c90.
    Require(texture.Width == 256 && pixels == static_cast<int64_t>(texture.Width) * texture.Height &&
            pixels <= 16 * 1024 * 1024 && offset == 48 + 4LL * texture.Height &&
            offset + pixels == chunk.Size() + 8);
    texture.Indices.resize(static_cast<size_t>(pixels));
    if (pixels != 0)
    {
        // Eight bytes at the end of the declared image lie outside this chunk.
        file.Seek(chunk.Start + offset);
        file.ReadBuffer(texture.Indices.data(), texture.Indices.size() - 8);
    }
    return texture;
}

struct Mesh
{
    std::vector<Vec3> Positions;
    std::vector<Vec2> UVs;
};

using Triangle = std::array<unsigned, 3>;

auto Triangulate(const std::array<Vec3, 255> &points, unsigned count) -> std::vector<Triangle>
{
    std::vector<Triangle> fan;
    for (unsigned corner = 2; corner < count; ++corner)
        fan.push_back({0, corner, corner - 1});
    if (count == 3)
        return fan;

    // Project onto the face's largest plane before checking for concave corners.
    std::array<double, 3> area{};
    for (size_t axis = 0; axis < area.size(); ++axis)
    {
        const size_t x = (axis + 1) % 3, y = (axis + 2) % 3;
        for (unsigned i = 0; i < count; ++i)
        {
            const auto &a = points[i];
            const auto &b = points[(i + 1) % count];
            area[axis] += static_cast<double>(a[x]) * b[y] - static_cast<double>(a[y]) * b[x];
        }
    }
    const size_t axis = static_cast<size_t>(std::ranges::max_element(area, {}, [](double v) { return std::fabs(v); }) -
                                            area.begin());
    const size_t x = (axis + 1) % 3, y = (axis + 2) % 3;
    const double sign = area[axis] < 0 ? -1 : 1;
    const auto turn = [&](unsigned i, unsigned j, unsigned k) {
        const auto &a = points[i], &b = points[j], &c = points[k];
        const double bx = static_cast<double>(b[x]) - a[x], by = static_cast<double>(b[y]) - a[y];
        const double cx = static_cast<double>(c[x]) - a[x], cy = static_cast<double>(c[y]) - a[y];
        return sign * (bx * cy - by * cx);
    };
    if (std::ranges::all_of(fan, [&](const Triangle &t) { return turn(t[0], t[2], t[1]) >= 0; }))
        return fan;

    std::vector<unsigned> boundary(count);
    std::iota(boundary.begin(), boundary.end(), 0);
    std::vector<Triangle> triangles;
    while (boundary.size() > 3)
    {
        size_t i = 0;
        for (; i < boundary.size(); ++i)
        {
            const auto a = boundary[(i + boundary.size() - 1) % boundary.size()];
            const auto b = boundary[i];
            const auto c = boundary[(i + 1) % boundary.size()];
            if (turn(a, b, c) <= 0)
                continue;
            if (std::ranges::any_of(boundary, [&](unsigned p) {
                    return p != a && p != b && p != c &&
                           turn(a, b, p) >= 0 && turn(b, c, p) >= 0 && turn(c, a, p) >= 0;
                }))
                continue;
            triangles.push_back({a, c, b});
            break;
        }
        if (i == boundary.size())
            return fan; // Some source faces collapse in the projection.
        boundary.erase(boundary.begin() + i);
    }
    triangles.push_back({boundary[0], boundary[2], boundary[1]});
    return triangles;
}

auto ReadMesh(Reader &file, Chunk chunk, const std::vector<uint32_t> &materials, const Texture &texture,
              bool compactHierarchy) -> Mesh
{
    // 0x4d5fe0 fixes pointers to the 108-byte mesh header, then walks the
    // vertex and normal arrays and each polygon (8-byte header, 16-byte corners).
    Require(chunk.Size() >= 108);
    const uint32_t type = file.U32();
    file.Skip(8);
    const int64_t vertices = file.U32();
    const int64_t normals = file.U32();
    const int64_t faces = file.U32();
    Require((vertices + normals) * 12 + faces * 8 <= chunk.Size() - 108);

    file.Seek(chunk.Start + 108);
    std::vector<Vec3> points(static_cast<size_t>(vertices));
    // The compact hierarchy file uses float positions even in its deformable meshes.
    const auto encoding = type == 3 && !compactHierarchy ? Coordinates::Fixed : Coordinates::Float;
    for (auto &point : points)
        point = ReadVec3(file, encoding);
    file.Skip(normals * 12);

    Mesh mesh;
    for (int64_t i = 0; i < faces; ++i)
    {
        Require(chunk.End - file.Pos() >= 8);
        const bool indexed = (file.U8() & 8) != 0;
        file.Skip(1);
        const unsigned count = file.U8();
        const unsigned material = file.U8();
        file.Skip(4);
        Require(count >= 3 && chunk.End - file.Pos() >= count * 16);
        const uint32_t offset = material < materials.size() ? materials[material] : 0;

        std::array<Vec3, 255> positions;
        std::array<Vec2, 255> uvs;
        for (unsigned corner = 0; corner < count; ++corner)
        {
            const uint32_t vertex = file.U32();
            Require(vertex < points.size());
            positions[corner] = points[vertex];
            file.Skip(4);
            const uint16_t color = file.U16();
            const uint16_t u = file.U16();
            file.Skip(2);
            const uint16_t v = file.U16();
            uvs[corner] = texture.Uv(offset, indexed, color, u, v);
        }
        for (const auto &triangle : Triangulate(positions, count))
        {
            for (unsigned corner : triangle)
            {
                mesh.Positions.push_back(positions[corner]);
                mesh.UVs.push_back(uvs[corner]);
            }
        }
    }
    return mesh;
}

struct Node
{
    int32_t Parent;
    Vec3 Position;
    std::vector<size_t> Meshes;
};

auto ReadNodes(Reader &file, Chunk nodes, Chunk groups, size_t meshCount, uint32_t firstMesh,
               bool compact) -> std::vector<Node>
{
    Require(nodes.Size() >= (compact ? 2 : 8));
    file.Seek(nodes.Start + (compact ? 0 : 4));
    const uint32_t count = compact ? file.U16() : file.U32();
    Require(count * (compact ? 14LL : 16LL) == nodes.End - file.Pos() && count <= 4096);
    std::vector<Node> result;
    for (uint32_t index = 0; index < count; ++index)
    {
        const int32_t parent = compact ? std::bit_cast<int16_t>(file.U16()) : file.I32();
        Require(parent >= -1 && parent < static_cast<int64_t>(count));
        const auto encoding = compact ? Coordinates::Fixed : Coordinates::NodeTranslation;
        result.push_back({parent == static_cast<int32_t>(index) ? -1 : parent, ReadVec3(file, encoding), {}});
    }

    file.Seek(groups.Start);
    for (auto &node : result)
    {
        Require(groups.End - file.Pos() >= 4);
        const uint32_t kind = file.U32();
        Require(kind <= 2);
        uint32_t size = kind;
        if (kind == 2)
        {
            Require(groups.End - file.Pos() >= 4);
            size = file.U32();
        }
        Require(size * 4LL <= groups.End - file.Pos());
        for (uint32_t index = 0; index < size; ++index)
        {
            const uint32_t mesh = file.U32();
            Require(mesh >= firstMesh && mesh - firstMesh < meshCount);
            node.Meshes.push_back(mesh - firstMesh);
        }
    }
    Require(file.Pos() == groups.End);
    return result;
}

auto JsonList(const std::vector<std::string> &items) -> std::string
{
    std::string result = "[";
    for (size_t i = 0; i < items.size(); ++i)
    {
        if (i != 0)
            result += ",";
        result += items[i];
    }
    return result + "]";
}

void AppendObj(std::string &obj, const Mesh &mesh, const Vec3 &translation, size_t &first)
{
    for (const auto &p : mesh.Positions)
        obj += "v " + GltfWriter::Num(static_cast<double>(p[0]) + translation[0]) + " " +
               GltfWriter::Num(static_cast<double>(p[1]) + translation[1]) + " " +
               GltfWriter::Num(static_cast<double>(p[2]) + translation[2]) + "\n";
    for (size_t i = 0; i < mesh.Positions.size(); i += 3)
    {
        obj += "f " + std::to_string(first) + " " + std::to_string(first + 1) + " " + std::to_string(first + 2) + "\n";
        first += 3;
    }
}

auto ExportModel(const std::vector<Mesh> &meshes, const std::vector<Node> &nodes, const std::vector<uint8_t> &png,
                 std::string &obj)
    -> std::string
{
    GltfWriter writer;
    std::vector<int> meshIndices(meshes.size(), -1);
    std::vector<std::string> gltfMeshes;
    for (size_t i = 0; i < meshes.size(); ++i)
    {
        const auto &mesh = meshes[i];
        if (mesh.Positions.empty())
            continue;
        double min[3], max[3];
        for (size_t axis = 0; axis < 3; ++axis)
        {
            min[axis] = max[axis] = mesh.Positions[0][axis];
            for (const auto &point : mesh.Positions)
            {
                min[axis] = std::min(min[axis], static_cast<double>(point[axis]));
                max[axis] = std::max(max[axis], static_cast<double>(point[axis]));
            }
        }
        const int positions = writer.Accessor(mesh.Positions.data(), mesh.Positions.size() * sizeof(Vec3),
                                             5126, mesh.Positions.size(), "VEC3", min, max, 3, 34962);
        const int uvs = writer.Accessor(mesh.UVs.data(), mesh.UVs.size() * sizeof(Vec2),
                                       5126, mesh.UVs.size(), "VEC2", nullptr, nullptr, 0, 34962);
        meshIndices[i] = static_cast<int>(gltfMeshes.size());
        gltfMeshes.push_back("{\"primitives\":[{\"attributes\":{\"POSITION\":" + std::to_string(positions) +
                             ",\"TEXCOORD_0\":" + std::to_string(uvs) + "},\"material\":0}]}");
    }
    if (gltfMeshes.empty())
        return {};

    std::vector<std::vector<std::string>> children(nodes.size());
    std::vector<std::string> gltfNodes(nodes.size()), roots;
    std::vector<bool> attached(meshes.size());
    size_t firstVertex = 1;
    for (size_t i = 0; i < nodes.size(); ++i)
    {
        const auto &node = nodes[i];
        Vec3 translation = node.Position;
        int32_t ancestor = node.Parent;
        size_t depth = 0;
        while (ancestor != -1 && depth < nodes.size())
        {
            for (size_t axis = 0; axis < translation.size(); ++axis)
                translation[axis] += nodes[ancestor].Position[axis];
            ancestor = nodes[ancestor].Parent;
            ++depth;
        }
        Require(ancestor == -1);
        Require(std::ranges::all_of(translation, [](float v) { return std::isfinite(v); }));
        if (node.Parent == -1)
            roots.push_back(std::to_string(i));
        else
            children[node.Parent].push_back(std::to_string(i));
        for (size_t mesh : node.Meshes)
        {
            if (meshIndices[mesh] < 0)
                continue;
            attached[mesh] = true;
            children[i].push_back(std::to_string(gltfNodes.size()));
            gltfNodes.push_back("{\"mesh\":" + std::to_string(meshIndices[mesh]) + "}");
            AppendObj(obj, meshes[mesh], translation, firstVertex);
        }
    }
    for (size_t i = 0; i < nodes.size(); ++i)
    {
        const auto &p = nodes[i].Position;
        gltfNodes[i] = "{\"translation\":[" + GltfWriter::Num(p[0]) + "," + GltfWriter::Num(p[1]) + "," + GltfWriter::Num(p[2]) + "]";
        if (!children[i].empty())
            gltfNodes[i] += ",\"children\":" + JsonList(children[i]);
        gltfNodes[i] += "}";
    }
    // Some installed files have meshes but no hierarchy records.
    for (size_t mesh = 0; mesh < meshes.size(); ++mesh)
    {
        if (!attached[mesh] && meshIndices[mesh] >= 0)
        {
            roots.push_back(std::to_string(gltfNodes.size()));
            gltfNodes.push_back("{\"mesh\":" + std::to_string(meshIndices[mesh]) + "}");
            AppendObj(obj, meshes[mesh], {}, firstVertex);
        }
    }

    std::string material = "{\"doubleSided\":true,\"pbrMetallicRoughness\":{\"metallicFactor\":0";
    std::string texture;
    if (!png.empty())
    {
        material += ",\"baseColorTexture\":{\"index\":0}";
        texture = ",\"images\":[{\"uri\":\"data:image/png;base64," + Base64(png) +
                  "\"}],\"samplers\":[{\"magFilter\":9728,\"minFilter\":9728}],"
                  "\"textures\":[{\"source\":0,\"sampler\":0}]";
    }
    return "{\"asset\":{\"version\":\"2.0\"},\"scene\":0,\"scenes\":[{\"nodes\":" + JsonList(roots) +
           "}],\"nodes\":" + JsonList(gltfNodes) + ",\"meshes\":" + JsonList(gltfMeshes) +
           ",\"materials\":[" + material + "}}]" + texture + ",\"accessors\":" + JsonList(writer._accessors) +
           ",\"bufferViews\":" + JsonList(writer._views) + ",\"buffers\":[{\"byteLength\":" +
           std::to_string(writer._buffer.size()) + ",\"uri\":\"data:application/octet-stream;base64," +
           Base64(writer._buffer) + "\"}]}";
}

class SilverChrArchive : public Archive
{
  public:
    static auto Check(Reader &file) -> bool
    {
        if (file.Size() < 16)
            return false;
        file.Seek(0);
        return file.U32() == 0x8000 && file.U32() == file.Size() - 8 &&
               file.U32() == 0x8001 && file.U32() == file.Size() - 16;
    }

    void Parse() override
    {
        _formatId = "SILVERCHR";
        _dirSeparator = "/";
        _extractInternal = true;
        _stream->Seek(16);
        constexpr std::array<uint32_t, 5> types{0x7f01, 0x7f03, 0x7f04, 0x7f05, 0x7f06};
        std::array<Chunk, 5> chunks;
        for (size_t i = 0; i < chunks.size(); ++i)
        {
            chunks[i] = ReadChunk(*_stream, _stream->Size(), types[i]);
            _stream->Seek(chunks[i].End);
        }
        Require(_stream->Pos() == _stream->Size());

        const auto [materials, meshes, image, nodes, groups] = chunks;
        _stream->Seek(nodes.Start);
        Require(nodes.Size() >= 2);
        const bool compactHierarchy = 2 + _stream->U16() * 14LL == nodes.Size();
        Require(materials.Size() >= 4 && meshes.Size() >= 8);
        _stream->Seek(materials.Start);
        const uint32_t materialCount = _stream->U32();
        Require(materialCount * 4LL == materials.Size() - 4);
        std::vector<uint32_t> offsets(materialCount);
        for (auto &offset : offsets)
            offset = _stream->U32();

        const auto texture = ReadTexture(*_stream, image);
        _stream->Seek(meshes.Start);
        const uint32_t meshCount = _stream->U32();
        const uint32_t firstMesh = _stream->U32();
        Require(meshCount <= (meshes.Size() - 8) / 116);
        std::vector<Mesh> decoded;
        for (uint32_t i = 0; i < meshCount; ++i)
        {
            const auto mesh = ReadChunk(*_stream, meshes.End, 0x7f02);
            decoded.push_back(ReadMesh(*_stream, mesh, offsets, texture, compactHierarchy));
            _stream->Seek(mesh.End); // Type 3 meshes also have a deformation block.
        }
        Require(_stream->Pos() == meshes.End);
        const auto hierarchy = ReadNodes(*_stream, nodes, groups, decoded.size(), firstMesh, compactHierarchy);

        if (!texture.Indices.empty())
        {
            const auto palette = LoadSilverPalette(_stream->Path()).Colors;
            std::vector<uint8_t> rgb;
            rgb.reserve(texture.Indices.size() * 3);
            for (uint8_t index : texture.Indices)
            {
                const auto color = palette.begin() + index * 3;
                rgb.insert(rgb.end(), color, color + 3);
            }
            _png = EncodePng(rgb, texture.Width, texture.Height);
        }
        _gltf = ExportModel(decoded, hierarchy, _png, _obj);
        const auto name = ChangeFileExt(FileNameOf(_stream->Path()), "");
        if (!_gltf.empty())
            Add(name + ".gltf", 0, _gltf.size(), 1);
        if (!_png.empty())
            Add(name + ".png", 0, _png.size(), 2);
        if (!_obj.empty())
            Add(name + ".obj", 0, _obj.size(), 3);

        constexpr std::array names{"materials", "meshes", "texture", "nodes", "mesh-groups"};
        for (size_t i = 0; i < chunks.size(); ++i)
            Add(std::string("chunks/") + names[i] + ".bin", chunks[i].Start, chunks[i].Size());
    }

    auto Extract(int64_t index, const Sink &sink) -> int32_t override
    {
        switch (_entries[index].DataX)
        {
        case 1:
            return ExtractBytes(_gltf.data(), _gltf.size(), sink);
        case 2:
            return ExtractBytes(_png.data(), _png.size(), sink);
        case 3:
            return ExtractBytes(_obj.data(), _obj.size(), sink);
        default:
            return Archive::Extract(index, sink);
        }
    }

  private:
    std::string _gltf;
    std::string _obj;
    std::vector<uint8_t> _png;
};

void DescribeDeformationBlock(std::ostringstream &report, Reader &file, int64_t size)
{
    report << "File offset\t" << file.Pos() << "\nByte size\t" << size << '\n';
    if (size >= 4)
        report << "File offset\tRaw word\tSigned value\n";
    for (; size >= 4; size -= 4)
    {
        const auto offset = file.Pos();
        const auto word = file.I32();
        report << offset << "\t0x" << std::hex << std::setfill('0') << std::setw(8)
               << static_cast<uint32_t>(word) << std::dec << '\t' << word << '\n';
    }
    if (size > 0)
    {
        report << "Trailing bytes at " << file.Pos() << " (hex)" << std::hex;
        for (; size > 0; --size)
            report << ' ' << std::setw(2) << std::setfill('0') << static_cast<unsigned>(file.U8());
        report << std::dec << '\n';
    }
}

class SilverS3dArchive : public Archive
{
  public:
    static auto RequiresExtension() -> bool { return true; }

    static auto Check(Reader &file) -> bool
    {
        if (file.Size() < 4 + 108 + 60)
            return false;
        file.Seek(0);
        return file.U32() == file.Size() && file.U32() == 3;
    }

    void Parse() override
    {
        Require(Check(*_stream));
        _stream->Seek(8);
        const auto meshId = _stream->U32();
        _stream->Skip(4);
        const auto vertices = _stream->U32();
        const auto normals = _stream->U32();
        const auto polygons = _stream->U32();

        _stream->Seek(4);
        const auto mesh = ReadMesh(*_stream, {4, _stream->Size()}, {}, {}, false);
        const int64_t tail = _stream->Pos();
        Require(_stream->Size() - tail >= 60);
        const std::array counts{_stream->U32(), _stream->U32(), _stream->U32()};
        const auto deformationVertices = _stream->U32();
        const int64_t records = _stream->U32();
        const int64_t links = _stream->U32();
        // The type-3 fixups at 0x4d5fe0 locate three word arrays and two
        // byte sections after this 60-byte header.
        const int64_t arrays = std::accumulate(counts.begin(), counts.end(), int64_t{0}) * 4;
        Require(tail + 60 + arrays + records + links == _stream->Size());

        _formatId = "SILVERS3D";
        _dirSeparator = "";
        _extractInternal = true;
        const auto name = ChangeFileExt(FileNameOf(_stream->Path()), "");
        if (!mesh.Positions.empty())
        {
            size_t first = 1;
            std::string obj;
            AppendObj(obj, mesh, {}, first);
            AddGenerated(name + ".obj", std::move(obj));
        }
        AddGenerated("shape.txt", "Silver compiled shape\n\nMesh ID\t" + std::to_string(meshId) +
                "\nVertices\t" + std::to_string(vertices) + "\nNormals\t" + std::to_string(normals) +
                "\nPolygons\t" + std::to_string(polygons) +
                "\nTriangles\t" + std::to_string(mesh.Positions.size() / 3) +
                "\n\nDeformation section\nFile offset\t" + std::to_string(tail) +
                "\nVertex count\t" + std::to_string(deformationVertices) +
                "\nWord array counts\t" + std::to_string(counts[0]) + ", " + std::to_string(counts[1]) +
                ", " + std::to_string(counts[2]) +
                "\nFirst byte section size\t" + std::to_string(records) +
                "\nSecond byte section size\t" + std::to_string(links) + "\n");

        std::ostringstream report;
        report.imbue(std::locale::classic());
        report << "Silver shape deformation\n\nFile offset\t" << tail << "\nVertex count\t" << deformationVertices
               << "\n\nCoordinate tables (signed 16.16)\n";
        _stream->Seek(tail + 60);
        for (size_t table = 0; table < counts.size(); ++table)
        {
            report << "\nTable " << table + 1 << " (" << counts[table] << " values)\n";
            for (uint32_t i = 0; i < counts[table]; ++i)
                report << i << '\t' << GltfWriter::Num(_stream->I32() / 65536.0) << '\n';
        }
        report << "\nFirst data block (file offsets, unverified fields)\n";
        DescribeDeformationBlock(report, *_stream, records);
        report << "\nSecond data block (file offsets, unverified fields)\n";
        DescribeDeformationBlock(report, *_stream, links);
        AddGenerated("deformation.txt", std::move(report).str());
        Add("mesh.bin", 0, tail, 1);
        Add("deformation.bin", tail, _stream->Size() - tail, _generated.size());
    }

    auto Extract(int64_t index, const Sink &sink) -> int32_t override
    {
        if (index >= static_cast<int64_t>(_generated.size()))
            return Archive::Extract(index, sink);
        const auto &data = _generated[index];
        return ExtractBytes(data.data(), data.size(), sink);
    }

  private:
    void AddGenerated(const std::string &name, std::string data)
    {
        Add(name, 0, data.size());
        _generated.push_back(std::move(data));
    }

    std::vector<std::string> _generated;
};
} // namespace

void RegisterSilverChr()
{
    Register<SilverChrArchive>("*.CHR", "Silver character model (*.CHR)");
}

void RegisterSilverS3d()
{
    Register<SilverS3dArchive>("*.S3D", "Silver compiled shape (*.S3D)");
}
} // namespace Dud
