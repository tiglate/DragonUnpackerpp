// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at http://mozilla.org/MPL/2.0/.

#include "UnityAnimation.h"

#include "Reader.h"

#include <bit>
#include <charconv>
#include <cmath>
#include <string_view>

namespace Dud
{
namespace
{
struct InvalidClip
{
};

constexpr size_t MaxOutput = 32U * 1024 * 1024;

void Quote(std::string &out, std::string_view value)
{
    constexpr char hex[] = "0123456789abcdef";
    if (value.size() > MaxOutput || out.size() > MaxOutput)
        throw InvalidClip();
    out += '"';
    for (const unsigned char c : value)
    {
        if (c == '"' || c == '\\')
        {
            out += '\\';
            out += static_cast<char>(c);
        }
        else if (c < 32)
        {
            out += "\\u00";
            out += hex[c >> 4];
            out += hex[c & 15];
        }
        else
            out += static_cast<char>(c);
    }
    out += '"';
}

template <typename T>
void Float(std::string &out, T value)
{
    if (!std::isfinite(value))
    {
        Quote(out, std::isnan(value) ? "NaN" : std::signbit(value) ? "-Infinity" : "Infinity");
        return;
    }
    char buffer[64];
    const auto result = std::to_chars(buffer, buffer + sizeof(buffer), value);
    if (result.ec != std::errc())
        throw InvalidClip();
    out.append(buffer, result.ptr);
}

class Cursor
{
  public:
    explicit Cursor(std::span<const uint8_t> data) : _data(data) {}

    auto Take(size_t length) -> std::span<const uint8_t>
    {
        if (length > Remaining())
            throw InvalidClip();
        const auto range = _data.subspan(_position, length);
        _position += length;
        return range;
    }

    auto Number(unsigned width) -> uint64_t
    {
        const auto bytes = Take(width);
        uint64_t value = 0;
        for (unsigned i = 0; i < width; ++i)
            value |= static_cast<uint64_t>(bytes[i]) << (8 * i);
        return value;
    }

    auto F32() -> float
    {
        return std::bit_cast<float>(static_cast<uint32_t>(Number(4)));
    }

    auto Remaining() const -> size_t { return _data.size() - _position; }
    void Align() { Take((4 - _position % 4) % 4); }

  private:
    std::span<const uint8_t> _data;
    size_t _position = 0;
};

class ClipJson
{
  public:
    ClipJson(const std::vector<UsNode> &nodes, std::span<const uint8_t> bytes, std::string &json, std::string &name)
        : _nodes(nodes), _cursor(bytes), _json(json), _name(name)
    {
    }

    void Write(int index, unsigned depth)
    {
        if (_json.size() > MaxOutput || depth > 32 || _remainingNodes-- == 0)
            throw InvalidClip();
        const auto &node = _nodes[static_cast<size_t>(index)];
        if (node.TypeName == "string")
            WriteString(index, depth == 1 && node.Name == "m_Name");
        else if (node.TypeName == "Array" || node.TypeName == "TypelessData")
            WriteArray(index, depth);
        else if (node.EndIdx == index + 1)
            WriteValue(node);
        else if (const auto &child = _nodes[static_cast<size_t>(index + 1)]; child.TypeName == "Array" && child.EndIdx == node.EndIdx)
            Write(index + 1, depth + 1);
        else
            WriteFields(index, depth);
        if ((node.Flags & 0x4000) != 0)
            _cursor.Align();
    }

    auto Complete() const -> bool { return _cursor.Remaining() == 0 && _json.size() <= MaxOutput; }

  private:
    auto ArrayElement(int index) const -> const UsNode &
    {
        if (index >= static_cast<int>(_nodes.size()))
            throw InvalidClip();
        const auto &array = _nodes[static_cast<size_t>(index)];
        if (array.EndIdx <= index + 2 || _nodes[static_cast<size_t>(index + 1)].EndIdx != index + 2 ||
            _nodes[static_cast<size_t>(index + 1)].Size != 4 || _nodes[static_cast<size_t>(index + 2)].EndIdx != array.EndIdx)
            throw InvalidClip();
        return _nodes[static_cast<size_t>(index + 2)];
    }

    void WriteString(int index, bool name)
    {
        if (_nodes[static_cast<size_t>(index)].EndIdx <= index + 1)
            throw InvalidClip();
        const auto &array = _nodes[static_cast<size_t>(index + 1)];
        if (array.TypeName != "Array" || array.EndIdx != _nodes[static_cast<size_t>(index)].EndIdx || ArrayElement(index + 1).Size != 1)
            throw InvalidClip();
        const auto bytes = _cursor.Take(static_cast<size_t>(_cursor.Number(4)));
        const std::string text = EnsureUtf8(std::string(reinterpret_cast<const char *>(bytes.data()), bytes.size()));
        Quote(_json, text);
        if (name)
            _name = text;
        if ((array.Flags & 0x4000) != 0)
            _cursor.Align();
    }

    void WriteArray(int index, unsigned depth)
    {
        ArrayElement(index);
        const auto count = _cursor.Number(4);
        if (count > _remainingNodes)
            throw InvalidClip();
        _json += '[';
        for (uint64_t i = 0; i < count; ++i)
        {
            if (i != 0)
                _json += ',';
            Write(index + 2, depth + 1);
        }
        _json += ']';
    }

    void WriteValue(const UsNode &node)
    {
        const auto &type = node.TypeName;
        if (node.Size == 0)
        {
            _json += "null";
            return;
        }
        if (node.Size != 1 && node.Size != 2 && node.Size != 4 && node.Size != 8)
            throw InvalidClip();
        if (type == "float" && node.Size == 4)
        {
            Float(_json, _cursor.F32());
            return;
        }
        const auto value = _cursor.Number(static_cast<unsigned>(node.Size));
        if (type == "double" && node.Size == 8)
            Float(_json, std::bit_cast<double>(value));
        else if (type == "bool")
            _json += value == 0 ? "false" : "true";
        else if (node.Size == 8)
            Quote(_json, type == "UInt64" || type == "unsigned long long" ? std::to_string(value) :
                         std::to_string(std::bit_cast<int64_t>(value)));
        else if (type == "int" || type == "Type*" || type == "SInt32")
            _json += std::to_string(std::bit_cast<int32_t>(static_cast<uint32_t>(value)));
        else if (type == "short" || type == "SInt16")
            _json += std::to_string(std::bit_cast<int16_t>(static_cast<uint16_t>(value)));
        else if (type == "SInt8")
            _json += std::to_string(std::bit_cast<int8_t>(static_cast<uint8_t>(value)));
        else
            _json += std::to_string(value);
    }

    void WriteFields(int index, unsigned depth)
    {
        const auto &node = _nodes[static_cast<size_t>(index)];
        _json += '{';
        for (int child = index + 1; child < node.EndIdx; child = _nodes[static_cast<size_t>(child)].EndIdx)
        {
            if (child != index + 1)
                _json += ',';
            const auto &field = _nodes[static_cast<size_t>(child)];
            if (node.TypeName == "StreamedClip" && field.Name == "data")
            {
                _json += "\"frames\":";
                WriteStreamedFrames(child);
            }
            else
            {
                Quote(_json, EnsureUtf8(field.Name));
                _json += ':';
                Write(child, depth + 1);
            }
        }
        _json += '}';
    }

    void WriteStreamedFrames(int index)
    {
        const auto &data = _nodes[static_cast<size_t>(index)];
        const int arrayIndex = data.TypeName == "Array" ? index : index + 1;
        if (ArrayElement(arrayIndex).Size != 4)
            throw InvalidClip();
        const auto count = _cursor.Number(4);
        if (count > _cursor.Remaining() / 4)
            throw InvalidClip();
        Cursor frames(_cursor.Take(static_cast<size_t>(count) * 4));
        _json += '[';
        bool first = true;
        while (frames.Remaining() > 0)
        {
            if (_json.size() > MaxOutput)
                throw InvalidClip();
            if (!first)
                _json += ',';
            first = false;
            _json += "{\"time\":";
            Float(_json, frames.F32());
            const auto keys = frames.Number(4);
            if (keys > frames.Remaining() / 20)
                throw InvalidClip();
            _json += ",\"keys\":[";
            for (uint64_t i = 0; i < keys; ++i)
            {
                if (_json.size() > MaxOutput)
                    throw InvalidClip();
                if (i != 0)
                    _json += ',';
                _json += "{\"index\":" + std::to_string(std::bit_cast<int32_t>(static_cast<uint32_t>(frames.Number(4)))) +
                         ",\"coefficients\":[";
                for (int coefficient = 0; coefficient < 4; ++coefficient)
                {
                    if (coefficient != 0)
                        _json += ',';
                    Float(_json, frames.F32());
                }
                _json += "]}";
            }
            _json += "]}";
        }
        _json += ']';
        if (((data.Flags | _nodes[static_cast<size_t>(arrayIndex)].Flags) & 0x4000) != 0)
            _cursor.Align();
    }

    const std::vector<UsNode> &_nodes;
    Cursor _cursor;
    std::string &_json;
    std::string &_name;
    uint64_t _remainingNodes = 2000000;
};
} // namespace

auto ExportUnityAnimation(const UsObject &object, const std::vector<UsNode> &nodes, std::string_view engineVersion,
                          std::span<const uint8_t> bytes, std::string &name, std::string &json) -> bool
{
    if (nodes.empty() || nodes[0].TypeName != "AnimationClip")
        return false;
    try
    {
        name.clear();
        json = "{\"pathId\":";
        Quote(json, std::to_string(object.PathID));
        json += ",\"unityVersion\":";
        Quote(json, engineVersion);
        json += ",\"clip\":";
        ClipJson writer(nodes, bytes, json, name);
        writer.Write(0, 0);
        if (!writer.Complete())
            return false;
        json += "}\n";
        return true;
    }
    catch (const InvalidClip &)
    {
        return false;
    }
}
} // namespace Dud
