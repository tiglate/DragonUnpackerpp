// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at http://mozilla.org/MPL/2.0/.

#include "Core/SinArchiveModels.h"

#include "Core/SinModel.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <limits>
#include <unordered_map>

namespace Dup::Core
{
namespace
{
constexpr std::size_t MaxDefinitionBytes = 256 * 1024;
constexpr std::size_t MaxPoseComponents = 12 * 1024 * 1024;

auto ArchivePath(std::string_view input, std::string_view separator = "/") -> std::string
{
    std::string path(input);
    for (auto &c : path)
    {
        if (c == '\\' || (separator.size() == 1 && c == separator.front()))
            c = '/';
        else
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    while (path.starts_with("./"))
        path.erase(0, 2);
    return path;
}

auto Folder(std::string_view path) -> std::string_view
{
    const auto slash = path.rfind('/');
    return slash == std::string_view::npos ? std::string_view{} : path.substr(0, slash + 1);
}

auto Stem(std::string_view path) -> std::string_view
{
    const auto folder = Folder(path);
    return path.substr(folder.size(), path.rfind('.') - folder.size());
}

// Before !init, SDEF files declare paths, model files, skins and named animations.
auto Fields(std::string_view &input) -> std::vector<std::string_view>
{
    const auto next = input.find('\n');
    auto line = input.substr(0, next);
    input.remove_prefix(next == std::string_view::npos ? input.size() : next + 1);
    std::vector<std::string_view> result;
    while (!line.empty())
    {
        const auto start = line.find_first_not_of(" \t\r");
        if (start == std::string_view::npos)
            break;
        line.remove_prefix(start);
        if (line.starts_with("//") || line.starts_with("/*"))
            break;
        const bool quoted = line.front() == '"';
        if (quoted)
            line.remove_prefix(1);
        const auto end = quoted ? line.find('"') : line.find_first_of(" \t\r");
        result.push_back(line.substr(0, end));
        line.remove_prefix(end == std::string_view::npos ? line.size() : end + static_cast<std::size_t>(quoted));
    }
    return result;
}

auto ReadEntry(const Dudi7::IArchive &archive, std::int64_t index, std::size_t limit) -> std::vector<std::byte>
{
    const auto size = archive.GetEntry(index).Size;
    if (size <= 0 || static_cast<std::uint64_t>(size) > limit)
        return {};
    try
    {
        return archive.ExtractToMemory(index, limit);
    }
    catch (const Dudi7::Error &)
    {
        return {};
    }
}

auto MakeScene(const SinMesh &mesh, const SinAnimation &animation, const std::string &name,
               std::shared_ptr<const DecodedImage> picture) -> std::optional<RigScene>
{
    RigScene scene;
    std::vector<std::uint32_t> pointIndices;
    std::unordered_map<std::uint64_t, std::uint32_t> corners;
    for (const auto &triangle : mesh.Triangles)
    {
        for (std::size_t corner = 0; corner < 3; ++corner)
        {
            const auto point = triangle.Vertices[corner];
            const auto uv = triangle.Uvs[corner];
            const auto key = (static_cast<std::uint64_t>(point) << 32) | uv;
            const auto [where, inserted] = corners.try_emplace(key, static_cast<std::uint32_t>(pointIndices.size()));
            if (inserted)
            {
                pointIndices.push_back(point);
                scene.Uvs.insert(scene.Uvs.end(), mesh.Uvs[uv].begin(), mesh.Uvs[uv].end());
            }
            scene.Indices.push_back(where->second);
        }
    }
    if (pointIndices.empty() || animation.Frames.empty() ||
        pointIndices.size() > MaxPoseComponents / 3 / animation.Frames.size())
        return std::nullopt;
    scene.Parts.push_back({0, scene.Indices.size(), -1, 1, {}, std::move(picture)});
    scene.VertexAnimationName = name;
    scene.VertexDuration = animation.Duration;
    const bool ordered = std::ranges::is_sorted(animation.Frames, {}, &SinPose::Time) &&
                         std::ranges::adjacent_find(animation.Frames, {}, &SinPose::Time) == animation.Frames.end();
    const double firstTime = animation.Frames.front().Time;
    const auto coords = pointIndices.size() * 3;
    std::array<double, 3> low, high;
    low.fill(std::numeric_limits<double>::infinity());
    high.fill(-std::numeric_limits<double>::infinity());
    for (std::size_t i = 0; i < animation.Frames.size(); ++i)
    {
        const auto &frame = animation.Frames[i];
        RigVertexFrame pose;
        pose.Time = ordered ? static_cast<float>(frame.Time - firstTime) :
                              static_cast<float>(scene.VertexDuration * i / animation.Frames.size());
        pose.Positions.reserve(coords);
        for (const auto point : pointIndices)
        {
            const auto &p = frame.Positions[point];
            // SiN is Z-up. Rotate to the right-handed Y-up axes used by glTF and the Viewer.
            const float position[] = {p[0], p[2], -p[1]};
            for (std::size_t axis = 0; axis < 3; ++axis)
            {
                pose.Positions.push_back(position[axis]);
                low[axis] = std::min(low[axis], static_cast<double>(position[axis]));
                high[axis] = std::max(high[axis], static_cast<double>(position[axis]));
            }
        }
        scene.VertexFrames.push_back(std::move(pose));
    }
    scene.VertexDuration = std::max(scene.VertexDuration, static_cast<double>(scene.VertexFrames.back().Time));
    scene.Positions = scene.VertexFrames.front().Positions;
    double radiusSquared = 0;
    for (std::size_t axis = 0; axis < 3; ++axis)
    {
        scene.Center[axis] = (low[axis] + high[axis]) * 0.5;
        const auto extent = high[axis] - scene.Center[axis];
        radiusSquared += extent * extent;
    }
    scene.Radius = std::max(0.001, std::sqrt(radiusSquared));
    scene.Static = scene.VertexFrames.size() == 1;
    return scene;
}
} // namespace

auto IsSinModelEntry(std::string_view name) -> bool
{
    const auto path = ArchivePath(name);
    return path.ends_with(".sbm") || path.ends_with(".sam");
}

SinArchiveModels::SinArchiveModels(const Dudi7::IArchive &archive) : _archive(archive)
{
    for (std::int64_t i = 0; i < archive.GetEntryCount(); ++i)
    {
        const auto path = ArchivePath(archive.GetEntry(i).Name, archive.GetDirSeparator());
        if (path.ends_with(".sbm") || path.ends_with(".sam") || path.ends_with(".tga") || path.ends_with(".def"))
            _entries.try_emplace(path, i);
    }
    for (const auto &[path, index] : _entries)
    {
        if (!path.ends_with(".def"))
            continue;
        const auto bytes = ReadEntry(archive, index, MaxDefinitionBytes);
        if (bytes.empty())
            continue;
        std::string_view text(reinterpret_cast<const char *>(bytes.data()), bytes.size());
        if (const auto first = Fields(text); first.empty() || first.front() != "SDEF")
            continue;
        Definition definition;
        std::string folder(Folder(path));
        const auto resolve = [this, &folder](const std::string &name) -> std::string {
            if (!folder.empty() && _entries.contains(folder + name))
                return folder + name;
            return _entries.contains(name) ? name : std::string{};
        };
        while (!text.empty())
        {
            const auto fields = Fields(text);
            if (fields.empty())
                continue;
            const auto command = ArchivePath(fields.front());
            if (command.starts_with('!'))
                break;
            if (command == "path" && fields.size() > 1)
            {
                folder = ArchivePath(fields[1]);
                if (!folder.empty() && !folder.ends_with('/'))
                    folder += '/';
                continue;
            }
            for (const auto field : fields)
            {
                const auto filename = ArchivePath(field);
                if (filename.ends_with(".sbm"))
                {
                    if (auto match = resolve(filename); !match.empty())
                        definition.Meshes.push_back(std::move(match));
                }
                else if (filename.ends_with(".sam"))
                {
                    if (auto match = resolve(filename); !match.empty())
                        definition.Clips.push_back({std::move(match), command});
                }
                else if (filename.ends_with(".tga") && (definition.Skin.empty() || command == "normal"))
                {
                    if (auto match = resolve(filename); !match.empty())
                        definition.Skin = std::move(match);
                }
            }
        }
        if (!definition.Meshes.empty() && !definition.Clips.empty())
            _definitions.push_back(std::move(definition));
    }
}

auto SinArchiveModels::Load(std::int64_t index, std::size_t byteLimit) const -> std::optional<RigScene>
{
    const auto selected = ArchivePath(_archive.GetEntry(index).Name, _archive.GetDirSeparator());
    const bool isAnimation = selected.ends_with(".sam");
    if (!isAnimation && !selected.ends_with(".sbm"))
        return std::nullopt;
    const auto bytes = ReadEntry(_archive, index, byteLimit);
    const auto selectedAnimation = isAnimation ? ParseSinSam(bytes) : std::optional<SinAnimation>{};
    const auto selectedMesh = isAnimation ? std::optional<SinMesh>{} : ParseSinSbm(bytes);
    if (isAnimation ? !selectedAnimation : !selectedMesh)
        return std::nullopt;
    const auto tryPair = [&](const std::string &meshPath, const Clip &clip, const std::string &skin) -> std::optional<RigScene> {
        const auto mesh = selectedMesh ? std::optional<SinMesh>{} :
                                        ParseSinSbm(ReadEntry(_archive, _entries.at(meshPath), byteLimit));
        const auto animation = selectedAnimation ? std::optional<SinAnimation>{} :
                                                   ParseSinSam(ReadEntry(_archive, _entries.at(clip.Path), byteLimit));
        const auto *geometry = selectedMesh ? &*selectedMesh : mesh ? &*mesh : nullptr;
        const auto *poses = selectedAnimation ? &*selectedAnimation : animation ? &*animation : nullptr;
        if (geometry == nullptr || poses == nullptr || poses->Frames.empty() ||
            poses->Frames.front().Positions.size() != geometry->VertexCount)
            return std::nullopt;
        const std::string texture = skin.empty() ? meshPath.substr(0, meshPath.size() - 4) + ".tga" : skin;
        std::shared_ptr<const DecodedImage> picture;
        if (const auto found = _entries.find(texture); found != _entries.end())
        {
            if (auto image = DecodeTga(ReadEntry(_archive, found->second, byteLimit)))
                picture = std::make_shared<DecodedImage>(std::move(*image));
        }
        return MakeScene(*geometry, *poses, clip.Name, std::move(picture));
    };

    for (const auto &definition : _definitions)
    {
        if (isAnimation)
        {
            for (const auto &clip : definition.Clips)
                if (clip.Path == selected)
                    for (const auto &mesh : definition.Meshes)
                        if (auto scene = tryPair(mesh, clip, definition.Skin))
                            return scene;
        }
        else if (std::ranges::find(definition.Meshes, selected) != definition.Meshes.end())
        {
            for (const bool idle : {true, false})
                for (const auto &clip : definition.Clips)
                    if (clip.Name.starts_with("idle") == idle)
                        if (auto scene = tryPair(selected, clip, definition.Skin))
                            return scene;
        }
    }

    // Some PAKs expose the files without a DEF. Use an unambiguous same-family
    // companion, keeping the vertex-count check even for a matching file name.
    const auto selectedStem = Stem(selected);
    const auto suffix = selectedStem.rfind('_');
    const auto family = selectedStem.substr(0, suffix);
    for (const auto &[path, candidate] : _entries)
    {
        if (Folder(path) != Folder(selected) || candidate == index)
            continue;
        const auto stem = Stem(path);
        if (isAnimation)
        {
            if (path.ends_with(".sbm") && stem.ends_with("_base") && stem.substr(0, stem.size() - 5) == family)
                if (auto scene = tryPair(path, {selected, std::string(selectedStem)}, {}))
                    return scene;
        }
        else if (path.ends_with(".sam") && stem.starts_with(family) && stem.substr(family.size()).starts_with("_idle"))
        {
            if (auto scene = tryPair(selected, {path, std::string(stem)}, {}))
                return scene;
        }
    }
    return std::nullopt;
}
} // namespace Dup::Core
