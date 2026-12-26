// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at http://mozilla.org/MPL/2.0/.

#include "Core/SinArchiveModels.h"

#include "Core/ArchiveSource.h"
#include "Core/SinModel.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <filesystem>
#include <limits>
#include <tuple>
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

auto FolderName(std::string_view path) -> std::string_view
{
    auto folder = Folder(path);
    if (folder.empty())
        return {};
    folder.remove_suffix(1);
    return folder.substr(Folder(folder).size());
}

// Before !init, SDEF files declare paths, model files, skins and named animations.
auto Fields(std::string_view &input, bool &blockComment) -> std::vector<std::string_view>
{
    const auto next = input.find('\n');
    auto line = input.substr(0, next);
    input.remove_prefix(next == std::string_view::npos ? input.size() : next + 1);
    std::vector<std::string_view> result;
    while (!line.empty())
    {
        if (blockComment)
        {
            const auto end = line.find("*/");
            if (end == std::string_view::npos)
                break;
            line.remove_prefix(end + 2);
            blockComment = false;
        }
        const auto start = line.find_first_not_of(" \t\r");
        if (start == std::string_view::npos)
            break;
        line.remove_prefix(start);
        if (line.starts_with("//"))
            break;
        if (line.starts_with("/*"))
        {
            line.remove_prefix(2);
            blockComment = true;
            continue;
        }
        const bool quoted = line.front() == '"';
        if (quoted)
            line.remove_prefix(1);
        const auto end = quoted ? line.find('"') : line.find_first_of(" \t\r");
        result.push_back(line.substr(0, end));
        line.remove_prefix(end == std::string_view::npos ? line.size() : end + static_cast<std::size_t>(quoted));
    }
    return result;
}

auto RelatedPaks(const std::filesystem::path &selected) -> std::vector<std::filesystem::path>
{
    const auto name = ArchivePath(selected.filename().string());
    if (!name.starts_with("pak") || !name.ends_with(".sin"))
        return {};
    std::vector<std::filesystem::path> result;
    const auto add = [&](const std::filesystem::path &directory) {
        std::vector<std::filesystem::path> paths;
        std::error_code error;
        for (auto entry = std::filesystem::directory_iterator(directory, error);
             !error && entry != std::filesystem::directory_iterator(); entry.increment(error))
        {
            const auto file = entry->path();
            const auto filename = ArchivePath(file.filename().string());
            if (file != selected && filename.starts_with("pak") && filename.ends_with(".sin") &&
                entry->is_regular_file(error))
                paths.push_back(file);
        }
        std::ranges::sort(paths, std::greater{}, [](const auto &path) {
            // SiN overlays higher numbered pak files over lower numbered ones.
            const auto stem = path.stem().string();
            const auto suffix = stem.size() > 3 ? stem.substr(3) : std::string{};
            return std::tuple{suffix.size(), suffix};
        });
        result.insert(result.end(), paths.begin(), paths.end());
    };
    add(selected.parent_path());
    const auto game = ArchivePath(selected.parent_path().filename().string());
    if (game == "2015" || game == "ctf")
        add(selected.parent_path().parent_path() / "base");
    return result;
}

/// The other parts beside a model file outside the archives (as in the SDK), up to a number of files.
auto LooseCompanions(const std::filesystem::path &selected) -> std::vector<std::filesystem::path>
{
    constexpr std::size_t MaxCompanions = 1024;
    std::vector<std::filesystem::path> result;
    std::error_code error;
    for (auto entry = std::filesystem::directory_iterator(selected.parent_path(), error);
         !error && entry != std::filesystem::directory_iterator() && result.size() < MaxCompanions; entry.increment(error))
    {
        const auto extension = ArchivePath(entry->path().extension().string());
        std::error_code typeError;
        if (entry->path() != selected && (extension == ".sbm" || extension == ".sam" || extension == ".tga" || extension == ".def") &&
            entry->is_regular_file(typeError))
            result.push_back(entry->path());
    }
    std::ranges::sort(result);
    return result;
}

auto Topology(const SinMesh &mesh) -> std::vector<std::array<std::uint32_t, 3>>
{
    std::vector<std::array<std::uint32_t, 3>> topology;
    topology.reserve(mesh.Triangles.size());
    for (const auto &triangle : mesh.Triangles)
    {
        auto vertices = triangle.Vertices;
        std::ranges::sort(vertices);
        topology.push_back(vertices);
    }
    std::ranges::sort(topology);
    return topology;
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

SinArchiveModels::SinArchiveModels(const Dudi7::IArchive &archive, const ArchiveSource *source) : _archive(archive)
{
    const auto indexArchive = [this](const Dudi7::IArchive &pak) {
        for (std::int64_t i = 0; i < pak.GetEntryCount(); ++i)
        {
            const auto path = ArchivePath(pak.GetEntry(i).Name, pak.GetDirSeparator());
            if (path.ends_with(".sbm") || path.ends_with(".sam") || path.ends_with(".tga") || path.ends_with(".def"))
                _entries.try_emplace(path, Entry{&pak, i});
        }
    };
    indexArchive(archive);
    const bool loose = archive.GetEntryCount() == 1 && archive.GetFormatId() == "SINGLEASSET";
    if (source != nullptr && (loose || archive.GetFormatId() == "SIN"))
    {
        for (const auto &path : loose ? LooseCompanions(source->GetPath()) : RelatedPaks(source->GetPath()))
        {
            try
            {
                auto fallback = source->OpenFile(path);
                if (fallback && (loose || fallback->GetFormatId() == "SIN"))
                {
                    indexArchive(*fallback);
                    _fallbackArchives.push_back(std::move(fallback));
                }
            }
            catch (const Dudi7::Error &)
            {
                // Other resources remain usable when a sibling PAK cannot be opened.
            }
        }
    }
    for (const auto &[path, entry] : _entries)
    {
        if (!path.ends_with(".def"))
            continue;
        const auto bytes = ReadEntry(*entry.Archive, entry.Index, MaxDefinitionBytes);
        if (bytes.empty())
            continue;
        std::string_view text(reinterpret_cast<const char *>(bytes.data()), bytes.size());
        bool blockComment = false;
        std::vector<std::string_view> first;
        while (first.empty() && !text.empty())
            first = Fields(text, blockComment);
        if (first.empty() || ArchivePath(first.front()) != "sdef")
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
            const auto fields = Fields(text, blockComment);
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
    const auto read = [&](const std::string &path) {
        const auto &entry = _entries.at(path);
        return ReadEntry(*entry.Archive, entry.Index, byteLimit);
    };
    const auto skinFor = [&](const std::string &path) -> std::string {
        for (const auto &definition : _definitions)
            if (!definition.Skin.empty() && std::ranges::find(definition.Meshes, path) != definition.Meshes.end())
                return definition.Skin;
        return {};
    };
    const auto tryPair = [&](const std::string &meshPath, const Clip &clip, const std::string &skin) -> std::optional<RigScene> {
        const auto mesh = selectedMesh ? std::optional<SinMesh>{} :
                                        ParseSinSbm(read(meshPath));
        const auto animation = selectedAnimation ? std::optional<SinAnimation>{} :
                                                   ParseSinSam(read(clip.Path));
        const auto *geometry = selectedMesh ? &*selectedMesh : mesh ? &*mesh : nullptr;
        const auto *poses = selectedAnimation ? &*selectedAnimation : animation ? &*animation : nullptr;
        if (geometry == nullptr || poses == nullptr || poses->Frames.empty() ||
            poses->Frames.front().Positions.size() != geometry->VertexCount)
            return std::nullopt;
        const std::string texture = skin.empty() ? meshPath.substr(0, meshPath.size() - 4) + ".tga" : skin;
        std::shared_ptr<const DecodedImage> picture;
        if (_entries.contains(texture))
        {
            if (auto image = DecodeTga(read(texture)))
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

    // Static items commonly share the exact stem, without a _base/_idle
    // suffix. These named pairs take precedence over inferred relationships.
    const auto selectedStem = Stem(selected);
    const auto companion = selected.substr(0, selected.size() - 4) + (isAnimation ? ".sbm" : ".sam");
    if (_entries.contains(companion))
    {
        const auto &mesh = isAnimation ? companion : selected;
        if (auto scene = tryPair(mesh, {isAnimation ? selected : companion, std::string(selectedStem)}, skinFor(mesh)))
            return scene;
    }

    // For files not named in a DEF, restrict fallback to the same model
    // directory. The directory and a compatible vertex count are necessary,
    // but ambiguous mesh variants must also be disambiguated by the model
    // family's name or by identical indexed topology.
    const auto vertexCount = isAnimation ? selectedAnimation->Frames.front().Positions.size() : selectedMesh->VertexCount;
    struct Candidate
    {
        std::string Path;
        std::vector<std::array<std::uint32_t, 3>> Triangles;
    };
    std::vector<Candidate> meshes;
    const auto folder = Folder(selected);
    const auto family = FolderName(selected);
    for (const auto &[path, entry] : _entries)
    {
        if (Folder(path) != folder || !path.ends_with(".sbm"))
            continue;
        if (const auto mesh = ParseSinSbm(read(path)); mesh && mesh->VertexCount == vertexCount)
            meshes.push_back({path, Topology(*mesh)});
    }
    const bool sameTopology = !meshes.empty() && std::ranges::all_of(meshes, [&](const Candidate &candidate) {
        return candidate.Triangles == meshes.front().Triangles;
    });
    if (isAnimation)
    {
        const auto tryMesh = [&](const Candidate &mesh) {
            return tryPair(mesh.Path, {selected, std::string(selectedStem)}, skinFor(mesh.Path));
        };
        // Canonical named base meshes are preferable to old backups and
        // temporary variants when no DEF names this clip.
        for (const auto &mesh : meshes)
        {
            const auto stem = Stem(mesh.Path);
            if (stem.ends_with("_base") && selectedStem.starts_with(std::string(stem.substr(0, stem.size() - 5)) + "_"))
                if (auto scene = tryMesh(mesh))
                    return scene;
        }
        const Candidate *canonical = nullptr;
        for (const auto &mesh : meshes)
        {
            const auto stem = Stem(mesh.Path);
            if (stem != family && stem != std::string(family) + "_base" && stem != std::string(family) + "base")
                continue;
            if (canonical != nullptr && canonical->Triangles != mesh.Triangles)
            {
                canonical = nullptr;
                break;
            }
            canonical = &mesh;
        }
        if (canonical != nullptr)
            if (auto scene = tryMesh(*canonical))
                return scene;
        if (sameTopology)
            for (const auto &mesh : meshes)
                if (auto scene = tryMesh(mesh))
                    return scene;
        return std::nullopt;
    }

    const auto topology = Topology(*selectedMesh);
    // A revised UV/skin mesh can reuse an existing DEF's pose when its indexed
    // triangle topology is identical, even though its own name is absent.
    for (const auto &mesh : meshes)
    {
        if (mesh.Path == selected || mesh.Triangles != topology)
            continue;
        for (const auto &definition : _definitions)
        {
            if (std::ranges::find(definition.Meshes, mesh.Path) == definition.Meshes.end())
                continue;
            for (const bool idle : {true, false})
                for (const auto &clip : definition.Clips)
                    if (clip.Name.starts_with("idle") == idle)
                        if (auto scene = tryPair(selected, clip, definition.Skin))
                            return scene;
        }
    }
    // If the directory has multiple incompatible mesh variants, a matching
    // animation size alone cannot establish which variant the clip targets.
    const auto stem = std::string(selectedStem);
    std::string name = stem;
    if (name.ends_with("_base"))
        name.resize(name.size() - 5);
    for (const auto &[path, entry] : _entries)
    {
        if (Folder(path) != folder || !path.ends_with(".sam"))
            continue;
        const auto animationStem = Stem(path);
        if (animationStem.starts_with(name + "_idle"))
            if (auto scene = tryPair(selected, {path, std::string(animationStem)}, skinFor(selected)))
                return scene;
    }
    if (sameTopology && meshes.front().Triangles == topology)
        for (const bool idle : {true, false})
            for (const auto &[path, entry] : _entries)
            {
                const auto animationStem = Stem(path);
                if (Folder(path) == folder && path.ends_with(".sam") &&
                    (animationStem.find("idle") != std::string_view::npos) == idle)
                    if (auto scene = tryPair(selected, {path, std::string(animationStem)}, skinFor(selected)))
                        return scene;
            }
    return std::nullopt;
}
} // namespace Dup::Core
