// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at http://mozilla.org/MPL/2.0/.

#include "Core/SinPath.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <limits>
#include <locale>
#include <sstream>
#include <string_view>

namespace Dup::Core
{
namespace
{
using Bytes = std::span<const std::byte>;
using Point = std::array<float, 3>;
constexpr auto MaxNodeId = 2048U;
constexpr auto MaxLinksPerNode = 16U;

enum Field : std::uint32_t
{
    Vector = 1, Integer = 2, Unsigned = 3, Short = 6, Float = 8, Boolean = 10, String = 11, Raw = 12, Object = 13
};

auto LittleEndian(Bytes bytes) -> std::uint32_t
{
    std::uint32_t value = 0;
    for (std::size_t i = 0; i < bytes.size(); ++i)
        value |= std::to_integer<std::uint32_t>(bytes[i]) << (8 * i);
    return value;
}

struct Cursor
{
    Bytes Remaining;

    auto Take(std::size_t size) -> std::optional<Bytes>
    {
        if (size > Remaining.size())
            return std::nullopt;
        const auto result = Remaining.first(size);
        Remaining = Remaining.subspan(size);
        return result;
    }

    auto Word() -> std::optional<std::uint32_t>
    {
        if (const auto bytes = Take(4))
            return LittleEndian(*bytes);
        return std::nullopt;
    }

    auto Read(Field type, std::size_t length) -> std::optional<Bytes>
    {
        if (Word() != type || Word() != length)
            return std::nullopt;
        return Take(length);
    }

    auto Number(Field type, std::size_t length = 4) -> std::optional<std::uint32_t>
    {
        if (const auto bytes = Read(type, length))
            return LittleEndian(*bytes);
        return std::nullopt;
    }

    auto Text() -> std::optional<std::string_view>
    {
        if (Word() != String)
            return std::nullopt;
        const auto length = Word();
        if (!length || *length > 4096)
            return std::nullopt;
        if (const auto bytes = Take(*length))
            return std::string_view(reinterpret_cast<const char *>(bytes->data()), bytes->size());
        return std::nullopt;
    }

    auto Coordinates() -> std::optional<Point>
    {
        const auto bytes = Read(Vector, 12);
        if (!bytes)
            return std::nullopt;
        Point result{};
        for (std::size_t i = 0; i < result.size(); ++i)
        {
            result[i] = std::bit_cast<float>(LittleEndian(bytes->subspan(i * 4, 4)));
            if (!std::isfinite(result[i]))
                return std::nullopt;
        }
        return result;
    }

    // Archived objects store a body length followed by the class name and archive object ID.
    auto StartObject(std::string_view name, std::uint32_t id) -> std::optional<std::uint32_t>
    {
        if (Word() != Object)
            return std::nullopt;
        const auto length = Word();
        if (!length || Text() != name || Number(Integer) != id)
            return std::nullopt;
        return length;
    }
};

auto Header(Cursor &file, std::uint64_t size) -> std::optional<std::uint32_t>
{
    const auto headSize = file.Remaining.size();
    if (file.Number(Unsigned) != 0x004e4953 || file.Number(Unsigned) != 2 ||
        file.Text() != "Sin Archive Version 2")
        return std::nullopt;
    const auto objectCount = file.Number(Integer);
    if (!objectCount || file.Number(Integer) != 4)
        return std::nullopt;
    const auto bodyLength = file.StartObject("PathSearch", 1);
    const auto bodyOffset = headSize - file.Remaining.size();
    if (!bodyLength || bodyOffset > size || *bodyLength != size - bodyOffset || *bodyLength < 12)
        return std::nullopt;
    const auto nodeCount = file.Number(Integer);
    if (!nodeCount || *nodeCount > MaxNodeId + 1 || *objectCount != *nodeCount + 1)
        return std::nullopt;
    return nodeCount;
}

struct Connection
{
    std::uint32_t Destination;
    std::uint32_t Distance;
    Bytes Clearance;
    std::uint32_t DoorEntity;
};

struct Node
{
    std::uint32_t Id;
    std::uint32_t SpawnFlags;
    Point Position;
    Point Angles;
    bool HasAngles;
    std::string_view Target;
    std::string_view TargetName;
    std::string_view Animation;
    std::vector<Connection> Links;
};

auto ReadNode(Cursor &file, std::uint32_t objectId) -> std::optional<Node>
{
    const auto bodyLength = file.StartObject("PathNode", objectId);
    const auto body = bodyLength ? file.Take(*bodyLength) : std::nullopt;
    if (!body)
        return std::nullopt;
    Cursor record{*body};
    const auto id = record.Number(Integer);
    const auto flags = record.Number(Integer);
    const auto position = record.Coordinates();
    const auto angles = record.Coordinates();
    const auto hasAngles = record.Number(Boolean);
    const auto target = record.Text();
    const auto targetName = record.Text();
    const auto animation = record.Text();
    // Two transient runtime fields are discarded by the game when loading a map.
    const auto runtimeFloat = record.Number(Float);
    const auto runtimeInt = record.Number(Integer);
    const auto linkCount = record.Number(Integer);
    if (!id || *id > MaxNodeId || !flags || !position || !angles || !hasAngles || *hasAngles > 1 ||
        !target || !targetName || !animation || !runtimeFloat || !runtimeInt || !linkCount || *linkCount > MaxLinksPerNode)
        return std::nullopt;
    Node node{*id, *flags, *position, *angles, *hasAngles != 0, *target, *targetName, *animation, {}};
    for (std::uint32_t i = 0; i < *linkCount; ++i)
    {
        const auto destination = record.Number(Short, 2);
        const auto distance = record.Number(Short, 2);
        const auto clearance = record.Read(Raw, 16);
        const auto doorEntity = record.Number(Integer);
        if (!destination || *destination > MaxNodeId || !distance || !clearance || !doorEntity)
            return std::nullopt;
        node.Links.push_back({*destination, *distance, *clearance, *doorEntity});
    }
    if (!record.Remaining.empty())
        return std::nullopt;
    return node;
}

void Quote(std::ostream &out, std::string_view value)
{
    constexpr char hex[] = "0123456789abcdef";
    out << '"';
    for (const unsigned char c : value)
    {
        if (c == '\\' || c == '"')
            out << '\\' << c;
        else if (c < 32 || c >= 127)
            out << "\\u00" << hex[c >> 4] << hex[c & 15];
        else
            out << c;
    }
    out << '"';
}

void WritePoint(std::ostream &out, const Point &point)
{
    out << '[' << point[0] << ", " << point[1] << ", " << point[2] << ']';
}

auto Report(const std::vector<Node> &nodes, std::size_t linkCount) -> std::string
{
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out.precision(std::numeric_limits<float>::max_digits10);
    out << "{\n  \"format\": \"SiN navigation paths\",\n  \"archiveVersion\": 2,\n  \"pathVersion\": 4,\n"
        << "  \"nodeCount\": " << nodes.size() << ",\n  \"connectionCount\": " << linkCount
        // The game tests bounding boxes in eight-unit width steps and records the allowed Z extent.
        << ",\n  \"clearanceWidths\": [8, 16, 24, 32, 40, 48, 56, 64, 72, 80, 88, 96, 104, 112, 120, 128],\n  \"nodes\": [";
    for (std::size_t i = 0; i < nodes.size(); ++i)
    {
        const auto &node = nodes[i];
        if (i != 0)
            out << ',';
        out << "\n    {\n      \"id\": " << node.Id << ",\n      \"position\": ";
        WritePoint(out, node.Position);
        if (node.HasAngles)
        {
            out << ",\n      \"angles\": ";
            WritePoint(out, node.Angles);
        }
        out << ",\n      \"spawnFlags\": " << node.SpawnFlags;
        if (!node.Target.empty())
        {
            out << ",\n      \"target\": ";
            Quote(out, node.Target);
        }
        if (!node.TargetName.empty())
        {
            out << ",\n      \"targetName\": ";
            Quote(out, node.TargetName);
        }
        if (!node.Animation.empty())
        {
            out << ",\n      \"animation\": ";
            Quote(out, node.Animation);
        }
        out << ",\n      \"connections\": [";
        for (std::size_t link = 0; link < node.Links.size(); ++link)
        {
            const auto &edge = node.Links[link];
            if (link != 0)
                out << ',';
            out << "\n        {\"to\": " << edge.Destination << ", \"distance\": " << edge.Distance
                << ", \"doorEntity\": " << edge.DoorEntity << ", \"clearanceZ\": [";
            for (std::size_t byte = 0; byte < edge.Clearance.size(); ++byte)
            {
                if (byte != 0)
                    out << ", ";
                out << std::to_integer<unsigned>(edge.Clearance[byte]);
            }
            out << "]}";
        }
        if (!node.Links.empty())
            out << "\n      ";
        out << "]\n    }";
    }
    if (!nodes.empty())
        out << "\n  ";
    out << "]\n}\n";
    return std::move(out).str();
}

auto RenderGraph(const std::vector<Node> &nodes, const std::array<std::size_t, MaxNodeId + 1> &index) -> DecodedImage
{
    if (nodes.empty())
        return {};

    constexpr int maxSize = 720;
    constexpr int minSize = 120;
    constexpr int margin = 24;
    constexpr std::array<std::uint8_t, 4> background{22, 29, 37, 255};
    constexpr std::array<std::uint8_t, 4> line{82, 128, 151, 255};
    constexpr std::array<std::uint8_t, 4> marker{169, 231, 221, 255};

    const auto [minX, maxX] = std::ranges::minmax_element(nodes, {}, [](const Node &node) { return node.Position[0]; });
    const auto [minY, maxY] = std::ranges::minmax_element(nodes, {}, [](const Node &node) { return node.Position[1]; });
    const double left = minX->Position[0];
    const double right = maxX->Position[0];
    const double bottom = minY->Position[1];
    const double top = maxY->Position[1];
    const double span = std::max({right - left, top - bottom, 1.0});
    const double scale = (maxSize - 2 * margin) / span;
    const int width = std::max(minSize, static_cast<int>(std::lround((right - left) * scale)) + 2 * margin);
    const int height = std::max(minSize, static_cast<int>(std::lround((top - bottom) * scale)) + 2 * margin);
    DecodedImage image{static_cast<std::uint32_t>(width), static_cast<std::uint32_t>(height),
                       std::vector<std::uint8_t>(static_cast<std::size_t>(4 * width * height))};
    for (std::size_t i = 0; i < image.Rgba.size(); i += background.size())
        std::ranges::copy(background, image.Rgba.begin() + static_cast<std::ptrdiff_t>(i));
    const auto pixel = [&](int x, int y, const auto &color) {
        std::ranges::copy(color, image.Rgba.begin() + 4 * (width * y + x));
    };
    std::vector<std::array<int, 2>> points;
    points.reserve(nodes.size());
    for (const auto &node : nodes)
        points.push_back({static_cast<int>(std::lround(width / 2.0 + (node.Position[0] - (left + right) / 2) * scale)),
                          static_cast<int>(std::lround(height / 2.0 - (node.Position[1] - (bottom + top) / 2) * scale))});

    for (std::size_t i = 0; i < nodes.size(); ++i)
    {
        const auto [x, y] = points[i];
        for (const auto &link : nodes[i].Links)
        {
            const auto [endX, endY] = points[index[link.Destination]];
            const int dx = endX - x;
            const int dy = endY - y;
            const int steps = std::max({std::abs(dx), std::abs(dy), 1});
            for (int step = 0; step <= steps; ++step)
                pixel(x + dx * step / steps, y + dy * step / steps, line);
        }
    }
    for (const auto &[x, y] : points)
        for (int dy = -2; dy <= 2; ++dy)
            for (int dx = -2; dx <= 2; ++dx)
                if (dx * dx + dy * dy <= 4)
                    pixel(x + dx, y + dy, marker);
    return image;
}
} // namespace

auto IsSinPath(std::span<const std::byte> head, std::uint64_t size) -> bool
{
    Cursor file{head};
    return Header(file, size).has_value();
}

auto DecodeSinPath(std::span<const std::byte> data) -> std::optional<SinPathPreview>
{
    Cursor file{data};
    const auto nodeCount = Header(file, data.size());
    if (!nodeCount)
        return std::nullopt;
    std::vector<Node> nodes;
    nodes.reserve(*nodeCount);
    constexpr auto missing = std::numeric_limits<std::size_t>::max();
    std::array<std::size_t, MaxNodeId + 1> index;
    index.fill(missing);
    std::size_t linkCount = 0;
    for (std::uint32_t i = 0; i < *nodeCount; ++i)
    {
        auto node = ReadNode(file, i + 2);
        if (!node || index[node->Id] != missing)
            return std::nullopt;
        index[node->Id] = nodes.size();
        linkCount += node->Links.size();
        nodes.push_back(std::move(*node));
    }
    if (!file.Remaining.empty())
        return std::nullopt;
    for (const auto &node : nodes)
        for (const auto &link : node.Links)
            if (index[link.Destination] == missing)
                return std::nullopt;
    return SinPathPreview{Report(nodes, linkCount), RenderGraph(nodes, index)};
}
} // namespace Dup::Core
