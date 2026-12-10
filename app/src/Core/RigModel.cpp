// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at http://mozilla.org/MPL/2.0/.

#include "Core/RigModel.h"

#include "Core/Json.h"
#include "Core/PngDecoder.h"

#include <algorithm>
#include <limits>
#include <cmath>
#include <cstring>
#include <map>
#include <span>

namespace Dup::Core
{
namespace
{
constexpr std::size_t MAX_BUFFER_BYTES = 256U * 1024 * 1024;
constexpr std::size_t MAX_JOINTS = 255;
constexpr std::size_t MAX_STATIC_VERTICES = 400'000;
constexpr std::size_t MAX_STATIC_INDICES = 400'000 * 3;

auto IndexOf(const JsonValue *value, std::size_t size) -> std::optional<std::size_t>
{
    const double n = value != nullptr ? value->NumberOr(-1) : -1;
    if (n < 0 || n >= static_cast<double>(size) || std::floor(n) != n)
    {
        return std::nullopt;
    }
    return static_cast<std::size_t>(n);
}

auto Item(const JsonValue *array, const JsonValue *index) -> const JsonValue *
{
    if (array == nullptr)
    {
        return nullptr;
    }
    const auto i = IndexOf(index, array->Items.size());
    return i ? &array->Items[*i] : nullptr;
}

auto DecodeBase64(std::string_view text) -> std::optional<std::vector<std::uint8_t>>
{
    std::vector<std::uint8_t> out;
    out.reserve(text.size() / 4 * 3);
    std::uint32_t bits = 0;
    int count = 0;
    for (const char c : text)
    {
        int v;
        if (c >= 'A' && c <= 'Z')
        {
            v = c - 'A';
        }
        else if (c >= 'a' && c <= 'z')
        {
            v = c - 'a' + 26;
        }
        else if (c >= '0' && c <= '9')
        {
            v = c - '0' + 52;
        }
        else if (c == '+' || c == '-')
        {
            v = 62;
        }
        else if (c == '/' || c == '_')
        {
            v = 63;
        }
        else if (c == '=' || c == '\n' || c == '\r' || c == ' ')
        {
            continue;
        }
        else
        {
            return std::nullopt;
        }
        bits = (bits << 6) | static_cast<std::uint32_t>(v);
        if (++count == 4)
        {
            out.push_back(static_cast<std::uint8_t>(bits >> 16));
            out.push_back(static_cast<std::uint8_t>(bits >> 8));
            out.push_back(static_cast<std::uint8_t>(bits));
            bits = 0;
            count = 0;
            if (out.size() > MAX_BUFFER_BYTES)
            {
                return std::nullopt;
            }
        }
    }
    if (count == 2)
    {
        out.push_back(static_cast<std::uint8_t>(bits >> 4));
    }
    else if (count == 3)
    {
        out.push_back(static_cast<std::uint8_t>(bits >> 10));
        out.push_back(static_cast<std::uint8_t>(bits >> 2));
    }
    else if (count == 1)
    {
        return std::nullopt;
    }
    return out;
}

struct AccessorData
{
    std::vector<double> Values;
    std::size_t Count{0};
    std::size_t Width{0};
    int Component{0};
};

class Document
{
  public:
    Document(const JsonValue &root, std::vector<std::uint8_t> buffer) : _root(root), _buffer(std::move(buffer))
    {
    }

    auto Read(int index, std::size_t maxCount = 50'000'000) const -> std::optional<AccessorData>
    {
        const auto *accessors = _root.Find("accessors");
        const auto *views = _root.Find("bufferViews");
        if (accessors == nullptr || views == nullptr || index < 0 || static_cast<std::size_t>(index) >= accessors->Items.size())
        {
            return std::nullopt;
        }
        const auto &accessor = accessors->Items[static_cast<std::size_t>(index)];
        const auto view = IndexOf(accessor.Find("bufferView"), views->Items.size());
        const auto component = IndexOf(accessor.Find("componentType"), 5127);
        const auto count = IndexOf(accessor.Find("count"), maxCount + 1);
        const auto *type = accessor.Find("type");
        if (!view || !component || !count || type == nullptr || accessor.Find("sparse") != nullptr)
        {
            return std::nullopt;
        }
        static const std::map<std::string, std::size_t> widths{{"SCALAR", 1}, {"VEC2", 2}, {"VEC3", 3}, {"VEC4", 4}};
        const auto width = widths.find(type->TextOr({}));
        std::size_t size = 0;
        switch (*component)
        {
        case 5126: case 5125: size = 4; break;
        case 5123: size = 2; break;
        case 5121: size = 1; break;
        default: return std::nullopt;
        }
        if (width == widths.end())
        {
            return std::nullopt;
        }
        const auto &bufferView = views->Items[*view];
        const auto bytes = View(static_cast<int>(*view));
        const auto *offsetField = accessor.Find("byteOffset");
        const auto offset = offsetField ? IndexOf(offsetField, bytes.size() + 1) : std::optional<std::size_t>(0);
        const std::size_t element = width->second * size;
        const auto *stride = bufferView.Find("byteStride");
        const auto step = stride ? IndexOf(stride, 253) : std::optional<std::size_t>(element);
        AccessorData data;
        data.Count = *count;
        data.Width = width->second;
        data.Component = static_cast<int>(*component);
        if (!offset || !step || *step < element ||
            (data.Count != 0 && (element > bytes.size() - *offset || data.Count - 1 > (bytes.size() - *offset - element) / *step)))
        {
            return std::nullopt;
        }
        data.Values.reserve(data.Count * data.Width);
        for (std::size_t i = 0; i < data.Count; ++i)
        {
            for (std::size_t c = 0; c < data.Width; ++c)
            {
                const auto *p = reinterpret_cast<const std::uint8_t *>(bytes.data()) + *offset + i * *step + c * size;
                switch (*component)
                {
                case 5126: {
                    float f;
                    std::memcpy(&f, p, 4);
                    data.Values.push_back(f);
                    break;
                }
                case 5125: {
                    std::uint32_t u;
                    std::memcpy(&u, p, 4);
                    data.Values.push_back(u);
                    break;
                }
                case 5123: data.Values.push_back(static_cast<double>(p[0] | p[1] << 8)); break;
                default: data.Values.push_back(p[0]); break;
                }
            }
        }
        return data;
    }

    /// The bytes of a buffer view (an embedded picture); empty if it does not fit the buffer
    auto View(int index) const -> std::span<const std::byte>
    {
        const auto *views = _root.Find("bufferViews");
        if (views == nullptr || index < 0 || static_cast<std::size_t>(index) >= views->Items.size())
        {
            return {};
        }
        const auto &view = views->Items[static_cast<std::size_t>(index)];
        const auto *start = view.Find("byteOffset");
        const auto offset = start ? IndexOf(start, _buffer.size() + 1) : std::optional<std::size_t>(0);
        const auto length = IndexOf(view.Find("byteLength"), _buffer.size() + 1);
        const auto *buffer = view.Find("buffer");
        if (!offset || !length || *length > _buffer.size() - *offset || (buffer != nullptr && !IndexOf(buffer, 1)))
        {
            return {};
        }
        return std::as_bytes(std::span(_buffer)).subspan(*offset, *length);
    }

  private:
    const JsonValue &_root;
    std::vector<std::uint8_t> _buffer;
};

auto Normalized(std::array<float, 4> q) -> std::array<float, 4>
{
    const double n = std::sqrt(static_cast<double>(q[0]) * q[0] + static_cast<double>(q[1]) * q[1] + static_cast<double>(q[2]) * q[2] + static_cast<double>(q[3]) * q[3]);
    if (n < 1e-12)
    {
        return {0, 0, 0, 1};
    }
    return {static_cast<float>(q[0] / n), static_cast<float>(q[1] / n), static_cast<float>(q[2] / n), static_cast<float>(q[3] / n)};
}

/// The rotation of a quaternion (x y z w, normalized here) as a row major matrix.
auto ToMatrix(const std::array<double, 4> &q) -> std::array<double, 9>
{
    const double n = q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3];
    const double s = n > 0 ? 2.0 / n : 0.0;
    const double x = q[0], y = q[1], z = q[2], w = q[3];
    return {1 - s * (y * y + z * z), s * (x * y - z * w), s * (x * z + y * w),
            s * (x * y + z * w), 1 - s * (x * x + z * z), s * (y * z - x * w),
            s * (x * z - y * w), s * (y * z + x * w), 1 - s * (x * x + y * y)};
}

auto Multiply(const std::array<double, 9> &a, const std::array<double, 9> &b) -> std::array<double, 9>
{
    std::array<double, 9> r{};
    for (int i = 0; i < 3; ++i)
    {
        for (int j = 0; j < 3; ++j)
        {
            r[static_cast<std::size_t>(i * 3 + j)] = a[static_cast<std::size_t>(i * 3)] * b[static_cast<std::size_t>(j)] + a[static_cast<std::size_t>(i * 3 + 1)] * b[static_cast<std::size_t>(3 + j)] +
                                                     a[static_cast<std::size_t>(i * 3 + 2)] * b[static_cast<std::size_t>(6 + j)];
        }
    }
    return r;
}

auto Rotate(const std::array<double, 9> &m, const std::array<double, 3> &v) -> std::array<double, 3>
{
    return {m[0] * v[0] + m[1] * v[1] + m[2] * v[2], m[3] * v[0] + m[4] * v[1] + m[5] * v[2], m[6] * v[0] + m[7] * v[1] + m[8] * v[2]};
}

/// The segment of a track at a time: the keys on both sides and the fraction between them.
struct Segment
{
    std::size_t A{0};
    std::size_t B{0};
    double F{0};
};

auto Locate(const RigTrack &track, double t) -> Segment
{
    const auto &times = track.Times;
    if (times.size() < 2 || t <= times.front())
    {
        return {0, 0, 0};
    }
    if (t >= times.back())
    {
        return {times.size() - 1, times.size() - 1, 0};
    }
    const auto upper = std::upper_bound(times.begin(), times.end(), static_cast<float>(t));
    const auto b = static_cast<std::size_t>(upper - times.begin());
    const std::size_t a = b - 1;
    const double span = static_cast<double>(times[b]) - times[a];
    return {a, b, span > 0 ? (t - times[a]) / span : 0.0};
}
void FrameScene(RigScene &scene)
{
    // size of the model, from its rest pose
    const auto rest = EvaluateRig(scene, -1, 0);
    const double infinity = std::numeric_limits<double>::infinity();
    double lo[3] = {infinity, infinity, infinity};
    double hi[3] = {-infinity, -infinity, -infinity};
    for (std::size_t v = 0; v < scene.JointOf.size(); ++v)
    {
        const auto &joint = rest[scene.JointOf[v]];
        const auto p = Rotate(joint.R, {scene.Positions[v * 3], scene.Positions[v * 3 + 1], scene.Positions[v * 3 + 2]});
        for (int c = 0; c < 3; ++c)
        {
            const double w = p[static_cast<std::size_t>(c)] + joint.O[static_cast<std::size_t>(c)];
            lo[c] = std::min(lo[c], w);
            hi[c] = std::max(hi[c], w);
        }
    }
    double radius = 0;
    for (int c = 0; c < 3; ++c)
    {
        scene.Center[static_cast<std::size_t>(c)] = (lo[c] + hi[c]) / 2;
        radius = std::max(radius, (hi[c] - lo[c]) / 2);
    }
    scene.Radius = radius > 0 && std::isfinite(radius) ? radius : 1.0;
}

auto NodePose(const JsonValue &node) -> std::optional<RigJointPose>
{
    RigJointPose pose;
    const auto read = [&node](const char *name, auto &values) {
        const auto *field = node.Find(name);
        if (field == nullptr)
        {
            return true;
        }
        if (field->Items.size() != values.size() ||
            !std::ranges::all_of(field->Items, [](const JsonValue &v) { return v.IsNumber() && std::isfinite(v.Number); }))
        {
            return false;
        }
        std::ranges::transform(field->Items, values.begin(), &JsonValue::Number);
        return true;
    };
    if (node.Find("matrix") != nullptr)
    {
        std::array<double, 16> matrix;
        if (!read("matrix", matrix) || matrix[3] != 0 || matrix[7] != 0 || matrix[11] != 0 || matrix[15] != 1)
        {
            return std::nullopt;
        }
        pose.R = {matrix[0], matrix[4], matrix[8], matrix[1], matrix[5], matrix[9], matrix[2], matrix[6], matrix[10]};
        pose.O = {matrix[12], matrix[13], matrix[14]};
        return pose;
    }
    std::array<double, 4> rotation{0, 0, 0, 1};
    std::array<double, 3> scale{1, 1, 1};
    if (!read("translation", pose.O) || !read("rotation", rotation) || !read("scale", scale))
    {
        return std::nullopt;
    }
    pose.R = ToMatrix(rotation);
    for (std::size_t i = 0; i < pose.R.size(); ++i)
    {
        pose.R[i] *= scale[i % 3];
    }
    return pose;
}

auto ReadTexture(const Document &document, const JsonValue &image) -> std::shared_ptr<const DecodedImage>
{
    std::optional<DecodedImage> decoded;
    constexpr std::string_view PREFIX = "data:image/png;base64,";
    if (const auto *uri = image.Find("uri"); uri != nullptr && uri->Text.starts_with(PREFIX))
    {
        if (auto bytes = DecodeBase64(std::string_view(uri->Text).substr(PREFIX.size())))
        {
            decoded = DecodePng(std::as_bytes(std::span(*bytes)));
        }
    }
    else if (const auto view = IndexOf(image.Find("bufferView"), std::numeric_limits<int>::max()))
    {
        decoded = DecodePng(document.View(static_cast<int>(*view)));
    }
    return decoded ? std::make_shared<const DecodedImage>(std::move(*decoded)) : nullptr;
}

auto ReadStaticScene(const JsonValue &root, const Document &document, const JsonValue &nodes, const JsonValue &meshes)
    -> std::optional<RigScene>
{
    const auto *scenes = root.Find("scenes");
    const auto *sceneIndex = root.Find("scene");
    const auto *active = sceneIndex != nullptr ? Item(scenes, sceneIndex) :
                         (scenes != nullptr && !scenes->Items.empty() ? &scenes->Items.front() : nullptr);
    const auto *roots = active != nullptr ? active->Find("nodes") : nullptr;
    if (roots == nullptr)
    {
        return std::nullopt;
    }

    RigScene scene;
    scene.Static = true;
    scene.Parent = {-1};
    scene.RestTranslation = {{0, 0, 0}};
    scene.RestRotation = {{0, 0, 0, 1}};
    std::map<const JsonValue *, std::shared_ptr<const DecodedImage>> pictures;
    std::vector<std::pair<const JsonValue *, RigJointPose>> pending;
    for (const auto &index : roots->Items)
    {
        pending.emplace_back(&index, RigJointPose{});
    }
    std::vector<bool> visited(nodes.Items.size());
    while (!pending.empty())
    {
        const auto [index, parent] = pending.back();
        pending.pop_back();
        const auto current = IndexOf(index, nodes.Items.size());
        if (!current || visited[*current])
        {
            return std::nullopt;
        }
        visited[*current] = true;
        const auto &node = nodes.Items[*current];
        const auto local = NodePose(node);
        if (!local)
        {
            return std::nullopt;
        }
        auto translation = Rotate(parent.R, local->O);
        for (std::size_t axis = 0; axis < translation.size(); ++axis)
        {
            translation[axis] += parent.O[axis];
        }
        const RigJointPose pose{Multiply(parent.R, local->R), translation};
        if (const auto *children = node.Find("children"))
        {
            for (const auto &child : children->Items)
            {
                pending.emplace_back(&child, pose);
            }
        }
        if (node.Find("mesh") == nullptr)
        {
            continue;
        }
        const auto *mesh = Item(&meshes, node.Find("mesh"));
        const auto *primitives = mesh != nullptr ? mesh->Find("primitives") : nullptr;
        if (primitives == nullptr)
        {
            return std::nullopt;
        }
        for (const auto &primitive : primitives->Items)
        {
            const auto *mode = primitive.Find("mode");
            const auto *attributes = primitive.Find("attributes");
            if ((mode != nullptr && mode->NumberOr(-1) != 4) || attributes == nullptr)
            {
                return std::nullopt;
            }
            const auto read = [&document](const JsonValue *accessor, std::size_t limit) -> std::optional<AccessorData> {
                const auto number = IndexOf(accessor, std::numeric_limits<int>::max());
                return number ? document.Read(static_cast<int>(*number), limit) : std::nullopt;
            };
            const auto positions = read(attributes->Find("POSITION"), MAX_STATIC_VERTICES - scene.JointOf.size());
            if (!positions || positions->Width != 3 || positions->Component != 5126 || positions->Count == 0)
            {
                return std::nullopt;
            }
            const auto *indexAccessor = primitive.Find("indices");
            const auto indices = read(indexAccessor, MAX_STATIC_INDICES - scene.Indices.size());
            if (indexAccessor != nullptr && (!indices || indices->Width != 1 || indices->Component == 5126))
            {
                return std::nullopt;
            }
            const std::size_t count = indices ? indices->Count : positions->Count;
            if (count == 0 || count % 3 != 0 || count > MAX_STATIC_INDICES - scene.Indices.size())
            {
                return std::nullopt;
            }

            const auto base = scene.JointOf.size();
            RigPart part;
            part.FirstIndex = scene.Indices.size();
            part.IndexCount = count;
            for (std::size_t i = 0; i < count; ++i)
            {
                const auto indexValue = indices ? static_cast<std::size_t>(indices->Values[i]) : i;
                if (indexValue >= positions->Count)
                {
                    return std::nullopt;
                }
                scene.Indices.push_back(static_cast<std::uint32_t>(base + indexValue));
            }

            for (std::size_t i = 0; i < positions->Count; ++i)
            {
                const auto *p = positions->Values.data() + i * 3;
                const auto world = Rotate(pose.R, {p[0], p[1], p[2]});
                for (std::size_t axis = 0; axis < world.size(); ++axis)
                {
                    const double v = world[axis] + pose.O[axis];
                    if (!std::isfinite(v) || std::abs(v) > std::numeric_limits<float>::max())
                    {
                        return std::nullopt;
                    }
                    scene.Positions.push_back(static_cast<float>(v));
                }
            }
            scene.JointOf.resize(base + positions->Count, 0);
            scene.Uvs.resize(scene.JointOf.size() * 2, 0);
            const auto uvs = read(attributes->Find("TEXCOORD_0"), positions->Count);
            if (uvs && uvs->Width == 2 && uvs->Count == positions->Count && uvs->Component == 5126 &&
                std::ranges::all_of(uvs->Values, [](double v) { return std::isfinite(v) && std::abs(v) <= 1e9; }))
            {
                std::ranges::copy(uvs->Values, scene.Uvs.begin() + base * 2);
                const auto *material = Item(root.Find("materials"), primitive.Find("material"));
                const auto *pbr = material != nullptr ? material->Find("pbrMetallicRoughness") : nullptr;
                const auto *sampler = pbr != nullptr ? pbr->Find("baseColorTexture") : nullptr;
                const auto *coord = sampler != nullptr ? sampler->Find("texCoord") : nullptr;
                const auto *texture = sampler != nullptr && (coord == nullptr || coord->NumberOr(-1) == 0) ?
                    Item(root.Find("textures"), sampler->Find("index")) : nullptr;
                const auto *image = texture != nullptr ? Item(root.Find("images"), texture->Find("source")) : nullptr;
                if (image != nullptr)
                {
                    const auto [picture, inserted] = pictures.try_emplace(image);
                    if (inserted)
                    {
                        picture->second = ReadTexture(document, *image);
                    }
                    part.Texture = picture->second;
                }
            }
            scene.Parts.push_back(std::move(part));
        }
    }
    if (scene.Indices.empty())
    {
        return std::nullopt;
    }
    FrameScene(scene);
    return scene;
}

} // namespace

auto ParseRigGltf(std::string_view text) -> std::optional<RigScene>
{
    const auto root = ParseJson(text);
    if (!root || !root->IsObject())
    {
        return std::nullopt;
    }
    const auto *buffers = root->Find("buffers");
    const auto *nodes = root->Find("nodes");
    const auto *skins = root->Find("skins");
    const auto *meshes = root->Find("meshes");
    if (buffers == nullptr || nodes == nullptr || meshes == nullptr || buffers->Items.empty() || meshes->Items.empty())
    {
        return std::nullopt;
    }
    const auto uri = buffers->Items[0].Find("uri") ? buffers->Items[0].Find("uri")->TextOr({}) : std::string();
    constexpr std::string_view PREFIX = "base64,";
    const auto comma = uri.find(PREFIX);
    if (uri.rfind("data:", 0) != 0 || comma == std::string::npos)
    {
        return std::nullopt; // external or binary buffers are not read
    }
    auto buffer = DecodeBase64(std::string_view(uri).substr(comma + PREFIX.size()));
    if (!buffer)
    {
        return std::nullopt;
    }
    const Document document(*root, std::move(*buffer));

    if (skins == nullptr || skins->Items.empty())
    {
        return ReadStaticScene(*root, document, *nodes, *meshes);
    }

    // the joints
    const auto *jointList = skins->Items[0].Find("joints");
    if (jointList == nullptr || jointList->Items.empty() || jointList->Items.size() > MAX_JOINTS)
    {
        return std::nullopt;
    }
    RigScene scene;
    const std::size_t jointCount = jointList->Items.size();
    std::map<int, int> jointOfNode;
    for (std::size_t j = 0; j < jointCount; ++j)
    {
        const int node = static_cast<int>(jointList->Items[j].NumberOr(-1));
        if (node < 0 || static_cast<std::size_t>(node) >= nodes->Items.size() || jointOfNode.contains(node))
        {
            return std::nullopt;
        }
        jointOfNode[node] = static_cast<int>(j);
    }
    scene.Parent.assign(jointCount, -1);
    scene.RestTranslation.assign(jointCount, {0, 0, 0});
    scene.RestRotation.assign(jointCount, {0, 0, 0, 1});
    for (std::size_t j = 0; j < jointCount; ++j)
    {
        const auto &node = nodes->Items[static_cast<std::size_t>(jointList->Items[j].Number)];
        if (const auto *t = node.Find("translation"); t != nullptr && t->Items.size() == 3)
        {
            scene.RestTranslation[j] = {static_cast<float>(t->Items[0].NumberOr(0)), static_cast<float>(t->Items[1].NumberOr(0)), static_cast<float>(t->Items[2].NumberOr(0))};
        }
        if (const auto *r = node.Find("rotation"); r != nullptr && r->Items.size() == 4)
        {
            scene.RestRotation[j] = Normalized({static_cast<float>(r->Items[0].NumberOr(0)), static_cast<float>(r->Items[1].NumberOr(0)),
                                                static_cast<float>(r->Items[2].NumberOr(0)), static_cast<float>(r->Items[3].NumberOr(1))});
        }
        if (const auto *children = node.Find("children"))
        {
            for (const auto &child : children->Items)
            {
                if (const auto found = jointOfNode.find(static_cast<int>(child.NumberOr(-1))); found != jointOfNode.end())
                {
                    scene.Parent[static_cast<std::size_t>(found->second)] = static_cast<int>(j);
                }
            }
        }
    }
    for (std::size_t j = 0; j < jointCount; ++j)
    {
        if (scene.Parent[j] >= static_cast<int>(j))
        {
            return std::nullopt; // parents must come first (the pose is built in one pass)
        }
    }

    // the mesh: every primitive is a part; primitives that share their attributes share the vertices
    const auto *primitives = meshes->Items[0].Find("primitives");
    if (primitives == nullptr || primitives->Items.empty())
    {
        return std::nullopt;
    }
    const auto *materials = root->Find("materials");
    std::string previousAttributes;
    std::size_t base = 0;
    for (const auto &primitive : primitives->Items)
    {
        const auto *attributes = primitive.Find("attributes");
        if (attributes == nullptr || attributes->Find("POSITION") == nullptr || attributes->Find("JOINTS_0") == nullptr || primitive.Find("indices") == nullptr)
        {
            return std::nullopt;
        }
        const auto accessorOf = [&](const char *name) { return attributes->Find(name) ? static_cast<int>(attributes->Find(name)->NumberOr(-1)) : -1; };
        const std::string key = std::to_string(accessorOf("POSITION")) + "/" + std::to_string(accessorOf("JOINTS_0")) + "/" + std::to_string(accessorOf("TEXCOORD_0")) + "/" + std::to_string(accessorOf("TEXCOORD_1"));
        std::size_t vertexCount = scene.JointOf.size() - base;
        if (key != previousAttributes)
        {
            const auto positions = document.Read(accessorOf("POSITION"));
            const auto joints = document.Read(accessorOf("JOINTS_0"));
            if (!positions || !joints || positions->Width != 3 || joints->Width != 4 || positions->Count == 0 || joints->Count != positions->Count)
            {
                return std::nullopt;
            }
            base = scene.JointOf.size();
            vertexCount = positions->Count;
            scene.Positions.insert(scene.Positions.end(), positions->Values.begin(), positions->Values.end());
            for (std::size_t v = 0; v < positions->Count; ++v)
            {
                const double joint = joints->Values[v * 4];
                if (joint < 0 || joint >= static_cast<double>(jointCount))
                {
                    return std::nullopt;
                }
                scene.JointOf.push_back(static_cast<std::uint8_t>(joint));
            }
            std::vector<float> uvValues(positions->Count * 2, 0.0f);
            if (accessorOf("TEXCOORD_0") >= 0)
            {
                const auto uvs = document.Read(accessorOf("TEXCOORD_0"));
                if (uvs && uvs->Width == 2 && uvs->Count == positions->Count)
                {
                    uvValues.assign(uvs->Values.begin(), uvs->Values.end());
                }
            }
            scene.Uvs.insert(scene.Uvs.end(), uvValues.begin(), uvValues.end());
            std::vector<float> lightValues(positions->Count * 2, 0.0f);
            if (accessorOf("TEXCOORD_1") >= 0)
            {
                const auto light = document.Read(accessorOf("TEXCOORD_1"));
                if (light && light->Width == 2 && light->Count == positions->Count)
                {
                    lightValues.assign(light->Values.begin(), light->Values.end());
                }
            }
            scene.LightUvs.insert(scene.LightUvs.end(), lightValues.begin(), lightValues.end());
            previousAttributes = key;
        }
        const auto indices = document.Read(static_cast<int>(primitive.Find("indices")->NumberOr(-1)));
        if (!indices || indices->Width != 1 || indices->Count == 0 || indices->Count % 3 != 0)
        {
            return std::nullopt;
        }
        RigPart part;
        part.FirstIndex = scene.Indices.size();
        part.IndexCount = indices->Count;
        for (const double index : indices->Values)
        {
            if (index < 0 || index >= static_cast<double>(vertexCount))
            {
                return std::nullopt;
            }
            scene.Indices.push_back(static_cast<std::uint32_t>(base + static_cast<std::size_t>(index)));
        }
        const int material = primitive.Find("material") ? static_cast<int>(primitive.Find("material")->NumberOr(-1)) : -1;
        if (materials != nullptr && material >= 0 && static_cast<std::size_t>(material) < materials->Items.size())
        {
            if (const auto *extras = materials->Items[static_cast<std::size_t>(material)].Find("extras"))
            {
                part.ArtSlot = static_cast<int>(extras->Find("artSlot") ? extras->Find("artSlot")->NumberOr(-1) : -1);
                part.UvSize = extras->Find("uvSize") ? std::max(1.0, extras->Find("uvSize")->NumberOr(1)) : 1.0;
                part.Label = extras->Find("label") ? extras->Find("label")->TextOr({}) : std::string();
            }
        }
        scene.Parts.push_back(std::move(part));
    }
    if (scene.JointOf.size() > std::numeric_limits<std::uint32_t>::max())
    {
        return std::nullopt;
    }
    // the lightmaps of a level: the occlusion texture of the materials, with the coordinates TEXCOORD_1 (one picture for all)
    if (materials != nullptr && !materials->Items.empty())
    {
        const auto *occlusion = materials->Items[0].Find("occlusionTexture");
        const auto *textures = root->Find("textures");
        const auto *images = root->Find("images");
        if (occlusion != nullptr && occlusion->Find("texCoord") != nullptr && occlusion->Find("texCoord")->NumberOr(0) == 1 && textures != nullptr &&
            images != nullptr)
        {
            const double texture = occlusion->Find("index") ? occlusion->Find("index")->NumberOr(-1) : -1;
            if (texture >= 0 && texture < static_cast<double>(textures->Items.size()))
            {
                const auto *source = textures->Items[static_cast<std::size_t>(texture)].Find("source");
                const double image = source != nullptr ? source->NumberOr(-1) : -1;
                if (image >= 0 && image < static_cast<double>(images->Items.size()))
                {
                    const auto *view = images->Items[static_cast<std::size_t>(image)].Find("bufferView");
                    if (view != nullptr)
                    {
                        if (auto picture = DecodePng(document.View(static_cast<int>(view->NumberOr(-1)))))
                        {
                            scene.Lightmap = std::make_shared<const DecodedImage>(std::move(*picture));
                        }
                    }
                }
            }
        }
    }
    scene.ArtSlot = scene.Parts.front().ArtSlot;
    scene.UvSize = scene.Parts.front().UvSize;
    scene.Label = scene.Parts.front().Label;

    // the animations
    if (const auto *animations = root->Find("animations"))
    {
        for (const auto &animation : animations->Items)
        {
            RigAnimation out;
            out.Name = animation.Find("name") ? animation.Find("name")->TextOr({}) : std::string();
            out.Translation.resize(jointCount);
            out.Rotation.resize(jointCount);
            const auto *samplers = animation.Find("samplers");
            const auto *channels = animation.Find("channels");
            if (samplers == nullptr || channels == nullptr)
            {
                continue;
            }
            bool valid = true;
            for (const auto &channel : channels->Items)
            {
                const auto *target = channel.Find("target");
                const auto *sampler = channel.Find("sampler");
                if (target == nullptr || sampler == nullptr || target->Find("node") == nullptr || target->Find("path") == nullptr ||
                    sampler->Number < 0 || static_cast<std::size_t>(sampler->Number) >= samplers->Items.size())
                {
                    valid = false;
                    break;
                }
                const auto joint = jointOfNode.find(static_cast<int>(target->Find("node")->NumberOr(-1)));
                if (joint == jointOfNode.end())
                {
                    continue;
                }
                const auto &s = samplers->Items[static_cast<std::size_t>(sampler->Number)];
                const auto input = document.Read(static_cast<int>(s.Find("input") ? s.Find("input")->NumberOr(-1) : -1));
                const auto output = document.Read(static_cast<int>(s.Find("output") ? s.Find("output")->NumberOr(-1) : -1));
                const std::string path = target->Find("path")->TextOr({});
                const std::size_t width = path == "rotation" ? 4 : 3;
                if (!input || !output || input->Width != 1 || output->Width != width || input->Count != output->Count || input->Count == 0 ||
                    (path != "rotation" && path != "translation"))
                {
                    valid = false;
                    break;
                }
                RigTrack track;
                track.Times.assign(input->Values.begin(), input->Values.end());
                track.Values.assign(output->Values.begin(), output->Values.end());
                out.Duration = std::max<double>(out.Duration, track.Times.back());
                (path == "rotation" ? out.Rotation : out.Translation)[static_cast<std::size_t>(joint->second)] = std::move(track);
            }
            if (valid)
            {
                scene.Animations.push_back(std::move(out));
            }
        }
    }

    FrameScene(scene);
    return scene;
}

auto EvaluateRig(const RigScene &scene, int animation, double seconds) -> std::vector<RigJointPose>
{
    const std::size_t count = scene.Parent.size();
    std::vector<RigJointPose> pose(count);
    const RigAnimation *anim = animation >= 0 && static_cast<std::size_t>(animation) < scene.Animations.size() ? &scene.Animations[static_cast<std::size_t>(animation)] : nullptr;
    for (std::size_t j = 0; j < count; ++j)
    {
        std::array<double, 3> t{scene.RestTranslation[j][0], scene.RestTranslation[j][1], scene.RestTranslation[j][2]};
        std::array<double, 4> q{scene.RestRotation[j][0], scene.RestRotation[j][1], scene.RestRotation[j][2], scene.RestRotation[j][3]};
        if (anim != nullptr)
        {
            if (const auto &track = anim->Translation[j]; !track.Times.empty())
            {
                const auto s = Locate(track, seconds);
                for (std::size_t c = 0; c < 3; ++c)
                {
                    t[c] = track.Values[s.A * 3 + c] + (track.Values[s.B * 3 + c] - track.Values[s.A * 3 + c]) * s.F;
                }
            }
            if (const auto &track = anim->Rotation[j]; !track.Times.empty())
            {
                const auto s = Locate(track, seconds);
                std::array<double, 4> a{}, b{};
                for (std::size_t c = 0; c < 4; ++c)
                {
                    a[c] = track.Values[s.A * 4 + c];
                    b[c] = track.Values[s.B * 4 + c];
                }
                double dot = a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3];
                if (dot < 0)
                {
                    for (auto &x : b)
                    {
                        x = -x;
                    }
                    dot = -dot;
                }
                double wa = 1.0 - s.F;
                double wb = s.F;
                if (dot < 0.9995)
                {
                    const double angle = std::acos(std::min(dot, 1.0));
                    wa = std::sin((1.0 - s.F) * angle) / std::sin(angle);
                    wb = std::sin(s.F * angle) / std::sin(angle);
                }
                for (std::size_t c = 0; c < 4; ++c)
                {
                    q[c] = a[c] * wa + b[c] * wb;
                }
            }
        }
        const auto local = ToMatrix(q);
        const int parent = scene.Parent[j];
        if (parent < 0)
        {
            pose[j].R = local;
            pose[j].O = t;
        }
        else
        {
            const auto &p = pose[static_cast<std::size_t>(parent)];
            pose[j].R = Multiply(p.R, local);
            const auto d = Rotate(p.R, t);
            pose[j].O = {p.O[0] + d[0], p.O[1] + d[1], p.O[2] + d[2]};
        }
    }
    return pose;
}

auto EvaluateRigVertices(const RigScene &scene, double seconds) -> std::vector<float>
{
    const auto &frames = scene.VertexFrames;
    if (frames.empty())
        return scene.Positions;
    if (std::isnan(seconds) || seconds <= frames.front().Time)
        return frames.front().Positions;
    if (seconds >= frames.back().Time)
        return frames.back().Positions;

    const auto next = std::upper_bound(frames.begin(), frames.end(), seconds,
                                       [](double time, const RigVertexFrame &frame) { return time < frame.Time; });
    const auto &before = *(next - 1);
    const double fraction = (seconds - before.Time) / (next->Time - before.Time);
    if (before.Positions.size() != scene.Positions.size() || next->Positions.size() != scene.Positions.size())
        return scene.Positions;
    std::vector<float> positions(scene.Positions.size());
    for (std::size_t i = 0; i < positions.size(); ++i)
        positions[i] = static_cast<float>(std::lerp(static_cast<double>(before.Positions[i]),
                                                     static_cast<double>(next->Positions[i]), fraction));
    return positions;
}
} // namespace Dup::Core
