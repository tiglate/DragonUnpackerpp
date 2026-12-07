// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at http://mozilla.org/MPL/2.0/.

#include "PathUtil.h"
#include "Registry.h"
#include "codecs/GltfWriter.h"

#include <cmath>

namespace Dud
{
namespace
{
constexpr int64_t MaxShapeBytes = 8 * 1024 * 1024;

void Require(bool valid)
{
    if (!valid)
        throw Error(DUDI7_ERR_NOTFORMAT, "Invalid Silver ASCII shape");
}

auto Trim(std::string_view line) -> std::string_view
{
    constexpr std::string_view whitespace = " \t\r";
    const auto first = line.find_first_not_of(whitespace);
    if (first == std::string_view::npos)
        return {};
    return line.substr(first, line.find_last_not_of(whitespace) - first + 1);
}

auto Line(std::string_view &source) -> std::string_view
{
    const auto newline = source.find('\n');
    const auto line = Trim(source.substr(0, newline));
    source.remove_prefix(newline == std::string_view::npos ? source.size() : newline + 1);
    return line;
}

auto Take(std::string_view &line, std::string_view prefix) -> bool
{
    line = Trim(line);
    if (!line.starts_with(prefix))
        return false;
    line.remove_prefix(prefix.size());
    return true;
}

template <typename T> auto Number(std::string_view &line) -> T
{
    line = Trim(line);
    Require(!line.empty());
    if (line.front() == '+')
        line.remove_prefix(1);
    T value{};
    const auto [end, error] = std::from_chars(line.data(), line.data() + line.size(), value);
    Require(error == std::errc{});
    line.remove_prefix(static_cast<size_t>(end - line.data()));
    return value;
}

auto ReadFloat(std::string_view &line, std::string_view label) -> float
{
    Require(Take(line, label));
    const float value = Number<float>(line);
    Require(std::isfinite(value));
    return value;
}

auto Quoted(std::string_view name) -> std::string
{
    name = Trim(name);
    Require(name.size() >= 2 && name.front() == '"' && name.back() == '"');
    return EnsureUtf8(std::string(name.substr(1, name.size() - 2)));
}

auto ReadMesh(std::string_view source) -> std::string
{
    auto origin = Line(source);
    Require(Take(origin, "Origin "));
    const float originX = ReadFloat(origin, "");
    const float originY = ReadFloat(origin, "");
    const float originZ = ReadFloat(origin, "");
    Require(Trim(origin).empty());

    auto object = Line(source);
    Require(Take(object, "Named object:"));
    const auto name = Quoted(object);

    auto mesh = Line(source);
    Require(Take(mesh, "Tri-mesh, Vertices:"));
    const auto vertices = Number<uint32_t>(mesh);
    Require(Take(mesh, "Faces:"));
    const auto faces = Number<uint32_t>(mesh);
    Require(vertices > 0 && faces > 0 && vertices <= source.size() && faces <= source.size());

    auto heading = Line(source);
    const bool mapped = heading == "Mapped";
    if (mapped)
        heading = Line(source);
    Require(heading == "Vertex list:");

    // The AS source uses a Z-up coordinate system. Rotate to Y-up without
    // reflecting the triangles or moving the authored origin.
    std::string obj = "# Silver ASCII shape\n# Original origin (Z-up): " + GltfWriter::Num(originX) + " " +
                      GltfWriter::Num(originY) + " " + GltfWriter::Num(originZ) + "\no " + name + "\n";
    for (uint32_t i = 0; i < vertices; ++i)
    {
        auto vertex = Line(source);
        Require(Take(vertex, "Vertex ") && Number<uint32_t>(vertex) == i && Take(vertex, ":"));
        const float x = ReadFloat(vertex, "X:");
        const float y = ReadFloat(vertex, "Y:");
        const float z = ReadFloat(vertex, "Z:");
        obj += "v " + GltfWriter::Num(x) + " " + GltfWriter::Num(z) + " " + GltfWriter::Num(-y) + "\n";
        if (mapped)
        {
            const float u = ReadFloat(vertex, "U:");
            const float v = ReadFloat(vertex, "V:");
            obj += "vt " + GltfWriter::Num(u) + " " + GltfWriter::Num(v) + "\n";
        }
        Require(Trim(vertex).empty());
    }
    Require(Line(source) == "Face list:");

    auto face = Line(source);
    for (uint32_t i = 0; i < faces; ++i)
    {
        Require(Take(face, "Face ") && Number<uint32_t>(face) == i && Take(face, ":"));
        std::string indices = "f";
        for (auto label : {"A:", "B:", "C:"})
        {
            Require(Take(face, label));
            const auto index = Number<uint32_t>(face);
            Require(index < vertices);
            const auto number = std::to_string(index + 1);
            indices += " " + number;
            if (mapped)
                indices += "/" + number;
        }
        // The remaining AB/BC/CA fields are edge visibility flags.
        auto material = Line(source);
        Require(Take(material, "Material:"));
        obj += "usemtl " + Quoted(material) + "\n";
        face = Line(source);
        if (Take(face, "Smoothing:"))
        {
            const auto groups = Trim(face);
            if (groups.find(',') != std::string_view::npos)
            {
                // OBJ assigns one smoothing group to each face.
                obj += "# Source smoothing groups: " + std::string(groups) + "\ns off\n";
            }
            else
            {
                obj += "s " + std::to_string(Number<uint32_t>(face)) + "\n";
                Require(Trim(face).empty());
            }
            face = Line(source);
        }
        obj += indices + "\n";
    }
    Require(face.empty() && Trim(source).find_first_not_of("\n\r \t") == std::string_view::npos);
    return obj;
}

class SilverAsArchive : public Archive
{
  public:
    static auto RequiresExtension() -> bool { return true; }

    static auto Check(Reader &file) -> bool
    {
        const auto size = file.Size();
        if (size <= 0 || size > MaxShapeBytes || !StartsWith(file, "Origin "))
            return false;

        // Distinguish this format from unrelated .as source files by its
        // adjacent object and Tri-mesh records.
        file.Seek(0);
        char head[512];
        std::string_view source(head, file.Read(head, sizeof head));
        Line(source);
        return Line(source).starts_with("Named object:") && Line(source).starts_with("Tri-mesh, Vertices:");
    }

    void Parse() override
    {
        _formatId = "SILVERAS";
        _dirSeparator = "";
        _extractInternal = true;

        Require(_stream->Size() > 0 && _stream->Size() <= MaxShapeBytes);
        std::string source(static_cast<size_t>(_stream->Size()), '\0');
        _stream->Seek(0);
        _stream->ReadBuffer(source.data(), source.size());
        _obj = ReadMesh(source);
        const auto name = ChangeFileExt(FileNameOf(_stream->Path()), "");
        Add(name + ".obj", 0, _obj.size());
        Add(name + ".txt", 0, _stream->Size());
    }

    auto Extract(int64_t index, const Sink &sink) -> int32_t override
    {
        if (index == 0)
            return ExtractBytes(_obj.data(), _obj.size(), sink);
        return Archive::Extract(index, sink);
    }

  private:
    std::string _obj;
};
} // namespace

void RegisterSilverAs()
{
    Register<SilverAsArchive>("*.AS", "Silver ASCII shape (*.AS)");
}
} // namespace Dud
