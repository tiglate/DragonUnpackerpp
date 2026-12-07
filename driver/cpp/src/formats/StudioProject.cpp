// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at http://mozilla.org/MPL/2.0/.

#include "PathUtil.h"
#include "Registry.h"
#include "codecs/GltfWriter.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace Dud
{
namespace
{
constexpr int64_t ChunkHeader = 6;
constexpr uint16_t ProjectTag = 0xc23d;

void Require(bool valid)
{
    if (!valid)
        throw Error(DUDI7_ERR_NOTFORMAT, "Invalid 3D Studio project data");
}

struct Chunk
{
    uint16_t Tag;
    int64_t Start;
    int64_t End;

    auto Payload() const -> int64_t { return Start + ChunkHeader; }
    auto Size() const -> int64_t { return End - Start; }
};

auto ReadChunk(Reader &file, int64_t end) -> Chunk
{
    const auto start = file.Pos();
    Require(end - start >= ChunkHeader);
    const auto tag = file.U16();
    const auto size = file.U32();
    Require(size >= ChunkHeader && size <= end - start);
    return {tag, start, start + size};
}

auto ReadChunks(Reader &file, int64_t end) -> std::vector<Chunk>
{
    std::vector<Chunk> chunks;
    while (file.Pos() < end)
    {
        chunks.push_back(ReadChunk(file, end));
        file.Seek(chunks.back().End);
    }
    return chunks;
}

auto TagName(uint16_t tag) -> std::string
{
    std::string result(4, '0');
    for (auto it = result.rbegin(); it != result.rend(); ++it, tag >>= 4)
        *it = "0123456789abcdef"[tag & 15];
    return result;
}

auto ReadName(Reader &file, int64_t end) -> std::string
{
    std::string name;
    while (file.Pos() < end)
    {
        const auto byte = file.U8();
        if (byte == 0)
            return name;
        name += byte >= 32 && byte < 127 ? static_cast<char>(byte) : '?';
    }
    throw Error(DUDI7_ERR_NOTFORMAT, "Unterminated 3D Studio project name");
}

auto ReadFloat(Reader &file) -> std::string
{
    const auto value = std::bit_cast<float>(file.U32());
    Require(std::isfinite(value));
    return GltfWriter::Num(value);
}

auto ReadMesh(Reader &file, Chunk mesh, const std::string &name, size_t &vertexBase, std::string &obj) -> std::array<uint16_t, 2>
{
    uint16_t vertices = 0;
    uint16_t faces = 0;
    bool foundVertices = false;
    int64_t faceOffset = 0;
    std::string geometry = "o " + name + '\n';
    for (const auto &part : ReadChunks(file, mesh.End))
    {
        file.Seek(part.Payload());
        if (part.Tag == 0x4110)
        {
            Require(!foundVertices && part.End - file.Pos() >= 2);
            foundVertices = true;
            vertices = file.U16();
            Require(part.End - file.Pos() == 12LL * vertices);
            for (uint16_t i = 0; i < vertices; ++i)
            {
                geometry += 'v';
                for (int axis = 0; axis < 3; ++axis)
                    geometry += ' ' + ReadFloat(file);
                geometry += '\n';
            }
        }
        else if (part.Tag == 0x4120)
        {
            Require(faceOffset == 0 && part.End - file.Pos() >= 2);
            faces = file.U16();
            faceOffset = file.Pos();
            Require(part.End - faceOffset >= 8LL * faces);
        }
    }
    if (faces != 0)
    {
        file.Seek(faceOffset);
        for (uint16_t i = 0; i < faces; ++i)
        {
            geometry += 'f';
            for (int corner = 0; corner < 3; ++corner)
            {
                const auto vertex = file.U16();
                Require(vertex < vertices);
                geometry += ' ' + std::to_string(vertexBase + vertex + 1);
            }
            file.Skip(2); // face flags
            geometry += '\n';
        }
        obj += geometry;
        vertexBase += vertices;
    }
    return {vertices, faces};
}

void ReadScene(Reader &file, int64_t end, std::string &report, size_t &vertexBase, std::string &obj)
{
    report += "\nScene objects\nName\tKind\tVertices\tFaces\n";
    for (const auto &chunk : ReadChunks(file, end))
    {
        if (chunk.Tag != 0x4000)
            continue;
        file.Seek(chunk.Payload());
        const auto name = ReadName(file, chunk.End);
        for (const auto &part : ReadChunks(file, chunk.End))
        {
            if (part.Tag == 0x4100)
            {
                file.Seek(part.Payload());
                const auto [vertices, faces] = ReadMesh(file, part, name, vertexBase, obj);
                report += name + "\tMesh\t" + std::to_string(vertices) + '\t' + std::to_string(faces) + '\n';
            }
            else if (part.Tag == 0x4600 || part.Tag == 0x4700)
                report += name + (part.Tag == 0x4600 ? "\tLight\n" : "\tCamera\n");
        }
    }
}

void ReadTrack(Reader &file, const Chunk &track, size_t node, int values, std::string &csv)
{
    Require(track.End - file.Pos() >= 14);
    file.Skip(10);
    const auto count = file.U32();
    const auto prefix = std::to_string(node) + ',' + TagName(track.Tag) + ',';
    for (uint32_t i = 0; i < count; ++i)
    {
        Require(track.End - file.Pos() >= 6);
        const auto frame = file.U32();
        const auto flags = file.U16();
        Require((flags & ~31) == 0 && track.End - file.Pos() >= 4LL * (std::popcount(static_cast<unsigned>(flags)) + values));
        csv += prefix + std::to_string(frame) + ',' + std::to_string(flags);
        for (unsigned bit = 0; bit < 5; ++bit)
        {
            csv += ',';
            if ((flags & (1U << bit)) != 0)
                csv += ReadFloat(file);
        }
        for (int value = 0; value < 4; ++value)
        {
            csv += ',';
            if (value < values)
                csv += ReadFloat(file);
        }
        csv += '\n';
    }
    Require(file.Pos() == track.End);
}

void ReadAnimation(Reader &file, int64_t end, std::string &report, std::string &csv)
{
    report += "\nAnimation\n";
    std::string nodes = "Node index\tName\tID\tParent\n";
    size_t node = 0;
    for (const auto &chunk : ReadChunks(file, end))
    {
        file.Seek(chunk.Payload());
        if (chunk.Tag == 0xb008 || chunk.Tag == 0xb009)
        {
            const bool range = chunk.Tag == 0xb008;
            Require(chunk.End - file.Pos() == (range ? 8 : 4));
            report += std::string(range ? "First frame\t" : "Current frame\t") + std::to_string(file.U32()) + '\n';
            if (range)
                report += "Last frame\t" + std::to_string(file.U32()) + '\n';
        }
        if (chunk.Tag < 0xb001 || chunk.Tag > 0xb007)
            continue;

        std::string name;
        int id = -1;
        int parent = -1;
        for (const auto &part : ReadChunks(file, chunk.End))
        {
            file.Seek(part.Payload());
            if (part.Tag == 0xb010)
            {
                name = ReadName(file, part.End);
                Require(part.End - file.Pos() == 6);
                file.Skip(4);
                parent = std::bit_cast<int16_t>(file.U16());
            }
            else if (part.Tag == 0xb030)
            {
                Require(part.End - file.Pos() == 2);
                id = std::bit_cast<int16_t>(file.U16());
            }
            else if (part.Tag >= 0xb020 && part.Tag <= 0xb028)
            {
                // The shipped tracks use a 14-byte header followed by frame,
                // optional spline parameters, and tag-dependent float values.
                constexpr std::array widths{3, 4, 3, 1, 1, 3, 0, 1, 1};
                const int values = widths[part.Tag - 0xb020];
                if (values != 0)
                    ReadTrack(file, part, node, values, csv);
            }
        }
        nodes += std::to_string(node++) + '\t' + name + '\t' + std::to_string(id) + '\t' + std::to_string(parent) + '\n';
    }
    report += '\n' + nodes;
}

class StudioProjectArchive : public Archive
{
  public:
    static auto RequiresExtension() -> bool { return true; }

    static auto Check(Reader &file) -> bool
    {
        if (file.Size() < ChunkHeader || file.Size() > 16 * 1024 * 1024)
            return false;
        file.Seek(0);
        return file.U16() == ProjectTag && file.U32() == file.Size();
    }

    void Parse() override
    {
        Require(Check(*_stream));
        const auto chunks = ReadChunks(*_stream, _stream->Size());
        _formatId = "STUDIOPRJ";
        _dirSeparator = "/";
        _extractInternal = true;
        std::string report = "3D Studio project\n\nTag\tFile offset\tSize in bytes\tText value\n";
        std::string sections;
        std::string obj;
        size_t vertexBase = 0;
        std::string keys = "node_index,track_tag,frame,spline_flags,spline_bit0,spline_bit1,spline_bit2,spline_bit3,spline_bit4,v1,v2,v3,v4\n";
        const auto keyHeaderSize = keys.size();
        for (const auto &chunk : chunks)
        {
            report += TagName(chunk.Tag) + '\t' + std::to_string(chunk.Start) + '\t' + std::to_string(chunk.Size());
            _stream->Seek(chunk.Payload());
            if (chunk.Tag == 0x3d3d)
                ReadScene(*_stream, chunk.End, sections, vertexBase, obj);
            else if (chunk.Tag == 0xb000)
                ReadAnimation(*_stream, chunk.End, sections, keys);
            else if (chunk.Size() > ChunkHeader && chunk.Size() <= ChunkHeader + 260)
            {
                // These short settings can be DOS paths or names terminated by a zero byte.
                std::string data(static_cast<size_t>(chunk.Size() - ChunkHeader), '\0');
                _stream->ReadBuffer(data.data(), data.size());
                if (data.back() == '\0' && std::all_of(data.begin(), data.end() - 1, [](unsigned char c) { return c >= 32 && c < 127; }))
                    report += '\t' + data.substr(0, data.size() - 1);
            }
            report += '\n';
        }
        AddText("project.txt", report + sections);
        if (keys.size() > keyHeaderSize)
            AddText("keyframes.csv", std::move(keys));
        if (!obj.empty())
            AddText(ChangeFileExt(FileNameOf(_stream->Path()), ".obj"), std::move(obj));
        Add("header.bin", 0, ChunkHeader);
        for (size_t i = 0; i < chunks.size(); ++i)
        {
            const auto &chunk = chunks[i];
            Add("chunks/" + std::to_string(i) + "-" + TagName(chunk.Tag) + ".bin", chunk.Start, chunk.Size());
        }
    }

    auto Extract(int64_t index, const Sink &sink) -> int32_t override
    {
        if (static_cast<size_t>(index) < _text.size())
        {
            const auto &text = _text[static_cast<size_t>(index)];
            return ExtractBytes(text.data(), text.size(), sink);
        }
        return Archive::Extract(index, sink);
    }

  private:
    void AddText(const std::string &name, std::string text)
    {
        Add(name, 0, text.size());
        _text.push_back(std::move(text));
    }

    std::vector<std::string> _text;
};
} // namespace

void RegisterStudioProject()
{
    Register<StudioProjectArchive>("*.PRJ", "3D Studio project (*.PRJ)");
}
} // namespace Dud
