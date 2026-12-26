// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at http://mozilla.org/MPL/2.0/.

#include "Core/SinArchiveModels.h"

#include "Core/ArchiveSource.h"
#include "Core/SinModel.h"

#include <algorithm>
#include <cctype>
#include <charconv>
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

using Vector = std::array<double, 3>;

auto Cross(const Vector &a, const Vector &b) -> Vector
{
    return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
}

auto Normalized(const Vector &v) -> Vector
{
    const auto length = std::hypot(v[0], v[1], v[2]);
    return length > 0 ? Vector{v[0] / length, v[1] / length, v[2] / length} : v;
}

/// The forward, left and up directions of angles in radians: pitch (down), yaw and roll
auto Axes(const Vector &angles) -> std::array<Vector, 3>
{
    const double sp = std::sin(angles[0]), cp = std::cos(angles[0]), sy = std::sin(angles[1]), cy = std::cos(angles[1]);
    const double sr = std::sin(angles[2]), cr = std::cos(angles[2]);
    return {{{cp * cy, cp * sy, -sp}, {sr * sp * cy - cr * sy, sr * sp * sy + cr * cy, sr * cp}, {cr * sp * cy + sr * sy, cr * sp * sy - sr * cy, cr * cp}}};
}

/// The directions of an attached model, for the corners of the triangle of the bone. The axes of the triangle are a mirror
/// image; the game gets a rotation out of them through angles, which keeps the height of the left and up directions.
auto BoneAxes(const std::array<Vector, 3> &corners, const Vector &degrees) -> std::array<Vector, 3>
{
    const auto edge = [&](std::size_t to) {
        return Normalized({corners[to][0] - corners[0][0], corners[to][1] - corners[0][1], corners[to][2] - corners[0][2]});
    };
    const auto first = edge(1);
    const auto normal = Normalized(Cross(first, edge(2)));
    const std::array<Vector, 3> base{{normal, Cross(first, normal), {-first[0], -first[1], -first[2]}}};
    constexpr double Radian = 3.14159265358979323846 / 180;
    const auto turned = Axes({degrees[0] * Radian, degrees[1] * Radian, degrees[2] * Radian});
    std::array<Vector, 3> mirrored{};
    for (std::size_t row = 0; row < 3; ++row)
        for (std::size_t column = 0; column < 3; ++column)
            for (std::size_t k = 0; k < 3; ++k)
                mirrored[row][column] += turned[row][k] * base[k][column];
    const auto &forward = mirrored[0];
    return Axes({-std::asin(std::clamp(forward[2], -1.0, 1.0)), std::atan2(forward[1], forward[0]), std::atan2(mirrored[1][2], mirrored[2][2])});
}

/// The rotation from the axes of a model to the ones given, both in the Y-up space of the scene
auto SceneRotation(const std::array<Vector, 3> &axes) -> std::array<float, 4>
{
    // the columns are where forward (x), up (y) and right (z) go; SiN (x, y, z) is (x, z, -y) in the scene
    const auto &[f, l, u] = axes;
    const double m00 = f[0], m10 = f[2], m20 = -f[1], m01 = u[0], m11 = u[2], m21 = -u[1], m02 = -l[0], m12 = -l[2], m22 = l[1];
    std::array<double, 4> q{};
    if (m00 + m11 + m22 > 0)
        q = {m21 - m12, m02 - m20, m10 - m01, 1 + m00 + m11 + m22};
    else if (m00 >= m11 && m00 >= m22)
        q = {1 + m00 - m11 - m22, m01 + m10, m02 + m20, m21 - m12};
    else if (m11 >= m22)
        q = {m01 + m10, 1 - m00 + m11 - m22, m12 + m21, m02 - m20};
    else
        q = {m02 + m20, m12 + m21, 1 - m00 - m11 + m22, m10 - m01};
    const auto length = std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
    return {static_cast<float>(q[0] / length), static_cast<float>(q[1] / length), static_cast<float>(q[2] / length), static_cast<float>(q[3] / length)};
}
} // namespace

auto IsSinModelEntry(std::string_view name) -> bool
{
    const auto path = ArchivePath(name);
    return path.ends_with(".sbm") || path.ends_with(".sam");
}

auto SinArchiveModels::MakeScene(const SinMesh &mesh, const SinAnimation &animation, const std::string &name,
                                 std::shared_ptr<const DecodedImage> picture, const Definition &definition) -> std::optional<RigScene>
{
    RigScene scene;
    const auto place = [&](const std::array<float, 3> &p) { // the size and position that the model has in the game
        Vector out;
        for (std::size_t axis = 0; axis < 3; ++axis)
            out[axis] = (p[axis] + definition.Origin[axis]) * definition.Scale;
        return out;
    };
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
            const auto p = place(frame.Positions[point]);
            // SiN is Z-up. Rotate to the right-handed Y-up axes used by glTF and the Viewer.
            const float position[] = {static_cast<float>(p[0]), static_cast<float>(p[2]), static_cast<float>(-p[1])};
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
    for (const auto &bone : definition.Bones)
    {
        const auto group = std::ranges::find(mesh.Groups, bone.Group, &SinGroup::Number);
        if (group == mesh.Groups.end() || group->TriangleCount == 0)
            continue;
        const auto &vertices = mesh.Triangles[group->FirstTriangle].Vertices;
        RigAttachment attachment{bone.Name, {}, {}};
        for (const auto &frame : animation.Frames)
        {
            std::array<Vector, 3> corners;
            Vector center{};
            for (std::size_t i = 0; i < 3; ++i)
            {
                corners[i] = place(frame.Positions[vertices[i]]);
                for (std::size_t axis = 0; axis < 3; ++axis)
                    center[axis] += corners[i][axis] / 3;
            }
            auto rotation = SceneRotation(BoneAxes(corners, bone.Angles));
            if (!attachment.Rotations.empty())
            {
                const auto &last = attachment.Rotations.back();
                if (last[0] * rotation[0] + last[1] * rotation[1] + last[2] * rotation[2] + last[3] * rotation[3] < 0)
                    for (auto &v : rotation) // the same rotation, by the short way
                        v = -v;
            }
            attachment.Rotations.push_back(rotation);
            attachment.Translations.push_back({static_cast<float>(center[0]), static_cast<float>(center[2]), static_cast<float>(-center[1])});
        }
        scene.Attachments.push_back(std::move(attachment));
    }
    return scene;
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
            const auto number = [&](std::size_t index) -> std::optional<double> {
                double value = 0;
                if (index >= fields.size())
                    return std::nullopt;
                const auto field = fields[index];
                const auto [end, error] = std::from_chars(field.data(), field.data() + field.size(), value);
                if (error != std::errc{} || end != field.data() + field.size() || !(std::abs(value) < 1e6))
                    return std::nullopt;
                return value;
            };
            if (command == "scale" && number(1).value_or(0) > 0)
                definition.Scale = *number(1);
            else if (command == "origin" && number(1) && number(2) && number(3))
                definition.Origin = {*number(1), *number(2), *number(3)};
            else if (command == "id" && number(1).value_or(0) >= 1)
            {
                // id NUMBER group NAME ... bone NAME PITCH YAW ROLL ...
                for (std::size_t i = 2; i + 1 < fields.size(); ++i)
                    if (ArchivePath(fields[i]) == "bone" && definition.Bones.size() < 64)
                    {
                        Bone bone{ArchivePath(fields[i + 1]), static_cast<std::uint32_t>(*number(1)) - 1, {}};
                        for (std::size_t angle = 0; angle < 3 && number(i + 2 + angle); ++angle)
                            bone.Angles[angle] = *number(i + 2 + angle);
                        definition.Bones.push_back(std::move(bone));
                        break;
                    }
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
    static const Definition none;
    const auto definitionFor = [&](const std::string &path) -> const Definition & {
        for (const auto &definition : _definitions)
            if (!definition.Skin.empty() && std::ranges::find(definition.Meshes, path) != definition.Meshes.end())
                return definition;
        for (const auto &definition : _definitions) // without a picture, but with the size and the bones
            if (std::ranges::find(definition.Meshes, path) != definition.Meshes.end())
                return definition;
        return none;
    };
    const auto tryPair = [&](const std::string &meshPath, const Clip &clip, const Definition &definition) -> std::optional<RigScene> {
        const auto mesh = selectedMesh ? std::optional<SinMesh>{} :
                                        ParseSinSbm(read(meshPath));
        const auto animation = selectedAnimation ? std::optional<SinAnimation>{} :
                                                   ParseSinSam(read(clip.Path));
        const auto *geometry = selectedMesh ? &*selectedMesh : mesh ? &*mesh : nullptr;
        const auto *poses = selectedAnimation ? &*selectedAnimation : animation ? &*animation : nullptr;
        if (geometry == nullptr || poses == nullptr || poses->Frames.empty() ||
            poses->Frames.front().Positions.size() != geometry->VertexCount)
            return std::nullopt;
        const std::string texture = definition.Skin.empty() ? meshPath.substr(0, meshPath.size() - 4) + ".tga" : definition.Skin;
        std::shared_ptr<const DecodedImage> picture;
        if (_entries.contains(texture))
        {
            if (auto image = DecodeTga(read(texture)))
                picture = std::make_shared<DecodedImage>(std::move(*image));
        }
        return MakeScene(*geometry, *poses, clip.Name, std::move(picture), definition);
    };

    for (const auto &definition : _definitions)
    {
        if (isAnimation)
        {
            for (const auto &clip : definition.Clips)
                if (clip.Path == selected)
                    for (const auto &mesh : definition.Meshes)
                        if (auto scene = tryPair(mesh, clip, definition))
                            return scene;
        }
        else if (std::ranges::find(definition.Meshes, selected) != definition.Meshes.end())
        {
            for (const bool idle : {true, false})
                for (const auto &clip : definition.Clips)
                    if (clip.Name.starts_with("idle") == idle)
                        if (auto scene = tryPair(selected, clip, definition))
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
        if (auto scene = tryPair(mesh, {isAnimation ? selected : companion, std::string(selectedStem)}, definitionFor(mesh)))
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
            return tryPair(mesh.Path, {selected, std::string(selectedStem)}, definitionFor(mesh.Path));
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
                        if (auto scene = tryPair(selected, clip, definition))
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
            if (auto scene = tryPair(selected, {path, std::string(animationStem)}, definitionFor(selected)))
                return scene;
    }
    if (sameTopology && meshes.front().Triangles == topology)
        for (const bool idle : {true, false})
            for (const auto &[path, entry] : _entries)
            {
                const auto animationStem = Stem(path);
                if (Folder(path) == folder && path.ends_with(".sam") &&
                    (animationStem.find("idle") != std::string_view::npos) == idle)
                    if (auto scene = tryPair(selected, {path, std::string(animationStem)}, definitionFor(selected)))
                        return scene;
            }
    return std::nullopt;
}
} // namespace Dup::Core
