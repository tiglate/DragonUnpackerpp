// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at http://mozilla.org/MPL/2.0/.

#include "PathUtil.h"
#include "Registry.h"
#include "codecs/WfLz.h"

#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <cmath>
#include <optional>

namespace Dud
{
namespace
{
constexpr uint64_t HeaderSize = 24;
constexpr uint64_t NodeSize = 16;
constexpr uint32_t MaxChildren = 65536;
constexpr uint32_t MaxTextureBytes = 64 * 1024 * 1024;
constexpr std::size_t TgaHeaderSize = 18;

enum NodeType : uint32_t
{
    Root = 0,
    Texture = 1,
    Frame = 10,
    SequenceFrame = 11,
    Sequence = 12,
    Animation = 13
};

struct Node
{
    uint32_t Type;
    uint32_t Count;
    uint64_t ChildTable;
};

auto Fits(const Reader &file, uint64_t offset, uint64_t size) -> bool
{
    const auto end = static_cast<uint64_t>(file.Size());
    return offset <= end && size <= end - offset;
}

auto ReadNode(Reader &file, uint64_t offset, uint64_t bodySize = 0) -> std::optional<Node>
{
    if (offset < HeaderSize || offset % 8 != 0 || !Fits(file, offset, NodeSize + bodySize))
        return std::nullopt;
    file.Seek(static_cast<int64_t>(offset));
    return Node{file.U32(), file.U32(), file.U64()};
}

auto AnimationOffset(Reader &file) -> std::optional<uint64_t>
{
    if (file.Size() < static_cast<int64_t>(HeaderSize + NodeSize) || !StartsWith(file, "YCSN") ||
        file.U32() != 0 || file.U32() != 1 || file.U32() != 0 || file.U64() != 0)
        return std::nullopt;
    const auto root = ReadNode(file, HeaderSize);
    if (!root || root->Type != Root || root->Count != 1 || root->ChildTable % 8 != 0 ||
        root->ChildTable < HeaderSize + NodeSize || !Fits(file, root->ChildTable, 8))
        return std::nullopt;
    file.Seek(static_cast<int64_t>(root->ChildTable));
    const auto offset = file.U64();
    const auto animation = ReadNode(file, offset, 24);
    if (!animation || animation->Type != Animation || animation->Count > MaxChildren ||
        (animation->Count != 0 && (animation->ChildTable < HeaderSize || animation->ChildTable % 8 != 0 ||
                                   !Fits(file, animation->ChildTable, uint64_t{animation->Count} * 8))))
        return std::nullopt;
    return offset;
}

auto ReadChildren(Reader &file, const Node &node, uint64_t &budget) -> std::vector<uint64_t>
{
    if (node.Count == 0 || node.Count > MaxChildren || node.Count > budget || node.ChildTable < HeaderSize ||
        node.ChildTable % 8 != 0 || !Fits(file, node.ChildTable, uint64_t{node.Count} * 8))
        return {};
    file.Seek(static_cast<int64_t>(node.ChildTable));
    std::vector<uint64_t> children(node.Count);
    file.ReadBuffer(children.data(), children.size() * sizeof(uint64_t));
    budget -= node.Count;
    return children;
}

struct Image
{
    uint32_t Width;
    uint32_t Height;
    uint64_t Offset;
    uint32_t Packed;
    uint32_t Unpacked;
};

auto ReadImage(Reader &file, uint64_t texture) -> std::optional<Image>
{
    const auto node = ReadNode(file, texture, 24);
    if (!node || node->Type != Texture)
        return std::nullopt;
    const auto width = file.U32();
    const auto height = file.U32();
    const auto bitsPerPixel = file.U32();
    file.U32(); // reserved
    const auto offset = file.U64();
    // An empty texture record is valid, for example on a frame using a shared
    // atlas. Other encodings may still be available in the original ANB.
    if (bitsPerPixel != 32 || width == 0 || height == 0 || width > 65535 || height > 65535 ||
        uint64_t{width} * height * 4 > MaxTextureBytes || offset < HeaderSize ||
        !Fits(file, offset, 8 + WfLzHeaderSize))
        return std::nullopt;
    file.Seek(static_cast<int64_t>(offset + 4));
    const auto length = file.U32();
    if (length < WfLzHeaderSize || length > MaxTextureBytes || !Fits(file, offset + 8, length))
        return std::nullopt;
    std::array<uint8_t, WfLzHeaderSize> header;
    file.ReadBuffer(header.data(), header.size());
    const auto compression = ReadWfLzHeader(header);
    if (!compression || compression->PackedSize != length - WfLzHeaderSize ||
        compression->UnpackedSize != uint64_t{width} * height * 4)
        return std::nullopt;
    return Image{width, height, offset + 8, length, compression->UnpackedSize};
}

auto FormatDelay(float delay) -> std::string
{
    if (!std::isfinite(delay))
        return "null";
    std::array<char, 48> text;
    const auto result = std::to_chars(text.data(), text.data() + text.size(), delay);
    return result.ec == std::errc{} ? std::string(text.data(), result.ptr) : "null";
}

class ShovelAnbArchive : public Archive
{
  public:
    static auto Check(Reader &file) -> bool
    {
        return AnimationOffset(file).has_value();
    }

    void Parse() override
    {
        const auto offset = AnimationOffset(*_stream);
        if (!offset)
            Fail(DUDI7_ERR_NOTFORMAT, "Invalid Shovel Knight animation header");
        _formatId = "SHOVELANB";
        _dirSeparator = "/";
        _extractInternal = true;

        const auto animation = *ReadNode(*_stream, *offset, 24);
        const auto sequences = _stream->U32();
        const auto frames = _stream->U32();
        const auto sharedTexture = _stream->U32();
        const auto palette = _stream->U32();
        uint64_t pointerBudget = std::min<uint64_t>(MaxChildren, static_cast<uint64_t>(_stream->Size()) / 8);
        const auto children = ReadChildren(*_stream, animation, pointerBudget);
        const auto sequenceCount = std::min<std::size_t>(sequences, children.size());
        const auto frameCount = std::min<std::size_t>(frames, children.size() - sequenceCount);

        _metadata = "{\"version\":1,\"sharedTexture\":";
        _metadata += sharedTexture != 0 ? "true" : "false";
        _metadata += ",\"paletteIndex\":" + (palette == UINT32_MAX ? std::string("null") : std::to_string(palette));
        _metadata += ",\"frameCount\":" + std::to_string(frames) + ",\"sequenceCount\":" + std::to_string(sequences);
        _metadata += ",\"textures\":[";
        for (std::size_t frame = 0; frame < frameCount; ++frame)
        {
            const auto node = ReadNode(*_stream, children[frame + sequenceCount]);
            if (!node || node->Type != Frame)
                continue;
            for (const auto child : ReadChildren(*_stream, *node, pointerBudget))
            {
                if (const auto image = ReadImage(*_stream, child))
                {
                    AddImage(frame, *image);
                    break;
                }
            }
        }
        _metadata += "],\"sequences\":[";
        bool first = true;
        for (std::size_t i = 0; i < sequenceCount; ++i)
        {
            const auto sequence = ReadNode(*_stream, children[i], 8);
            if (!sequence || sequence->Type != Sequence)
                continue;
            if (!first)
                _metadata += ',';
            first = false;
            const auto hash = _stream->U32();
            const auto declaredFrames = _stream->U32();
            _metadata += "{\"nameHash\":" + std::to_string(hash) + ",\"frameCount\":" +
                         std::to_string(declaredFrames) + ",\"frames\":[";
            const auto members = ReadChildren(*_stream, *sequence, pointerBudget);
            bool firstFrame = true;
            for (std::size_t j = 0; j < std::min<std::size_t>(declaredFrames, members.size()); ++j)
            {
                const auto node = ReadNode(*_stream, members[j], 8);
                if (!node || node->Type != SequenceFrame)
                    continue;
                if (!firstFrame)
                    _metadata += ',';
                firstFrame = false;
                const auto frame = _stream->U32();
                const auto delay = std::bit_cast<float>(_stream->U32());
                _metadata += "{\"frame\":" + std::to_string(frame) + ",\"delay\":" + FormatDelay(delay) + '}';
            }
            _metadata += "]}";
        }
        _metadata += "]}\n";
        Add("metadata/animation.json", static_cast<int64_t>(*offset), static_cast<int64_t>(_metadata.size()));
        Add("source/" + FileNameOf(_stream->Path()), 0, _stream->Size());
    }

    auto Extract(int64_t index, const Sink &sink) -> int32_t override
    {
        const auto i = static_cast<std::size_t>(index);
        if (i == _images.size())
            return ExtractBytes(_metadata.data(), static_cast<int64_t>(_metadata.size()), sink);
        if (i > _images.size())
            return Archive::Extract(index, sink);

        const auto &image = _images[i];
        std::vector<uint8_t> packed(image.Packed);
        _stream->Seek(static_cast<int64_t>(image.Offset));
        _stream->ReadBuffer(packed.data(), packed.size());
        std::vector<uint8_t> tga(TgaHeaderSize + image.Unpacked, 0);
        const auto pixels = std::span(tga).subspan(TgaHeaderSize);
        if (!DecodeWfLz(packed, pixels))
        {
            LastError = "Invalid wfLZ texture stream";
            return DUDI7_ERR_IO;
        }
        tga[2] = 2; // true-colour, uncompressed
        tga[12] = static_cast<uint8_t>(image.Width);
        tga[13] = static_cast<uint8_t>(image.Width >> 8);
        tga[14] = static_cast<uint8_t>(image.Height);
        tga[15] = static_cast<uint8_t>(image.Height >> 8);
        tga[16] = 32;
        tga[17] = 0x28; // top-left origin, 8 alpha bits
        for (std::size_t pixel = 0; pixel < pixels.size(); pixel += 4)
            std::swap(pixels[pixel], pixels[pixel + 2]); // RGBA to BGRA
        return ExtractBytes(tga.data(), static_cast<int64_t>(tga.size()), sink);
    }

  private:
    void AddImage(std::size_t frame, const Image &image)
    {
        const auto name = "textures/frame_" + std::to_string(frame) + ".tga";
        if (!_images.empty())
            _metadata += ',';
        _metadata += "{\"frame\":" + std::to_string(frame) + ",\"path\":\"" + name + "\",\"width\":" +
                     std::to_string(image.Width) + ",\"height\":" + std::to_string(image.Height) + '}';
        Add(name, static_cast<int64_t>(image.Offset), static_cast<int64_t>(TgaHeaderSize + image.Unpacked));
        _images.push_back(image);
    }

    std::string _metadata;
    std::vector<Image> _images;
};
} // namespace

void RegisterShovelAnb()
{
    Register<ShovelAnbArchive>("*.ANB", "Shovel Knight animation (*.ANB)");
}
} // namespace Dud
