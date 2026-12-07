// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at http://mozilla.org/MPL/2.0/.

#include "Registry.h"
#include "codecs/GltfWriter.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>
#include <string_view>

namespace Dud
{
namespace
{
constexpr int64_t HeaderSize = 56;
constexpr int64_t LegacyHeaderSize = 20;
constexpr int64_t LegacyFrameSize = 772;
constexpr int64_t LegacyNodeCount = 20;
constexpr int64_t LegacyNodeSize = 37;
constexpr int64_t LegacyPrefixWords = (LegacyFrameSize - 4 - LegacyNodeCount * LegacyNodeSize) / 4;
constexpr std::array<const char *, 3> TrackNames{"translation", "rotation", "scale"};
constexpr std::array<int64_t, 3> KeySizes{16, 36, 16};

struct Track
{
    int64_t Offset;
    uint8_t Node;
    uint8_t Keys;
};

struct Animation
{
    uint32_t RigType;
    uint32_t Frames;
    uint32_t Loop;
    uint32_t Nodes;
    int64_t TrackData;
    std::array<std::vector<Track>, TrackNames.size()> Tracks;
};

void Require(bool valid)
{
    if (!valid)
        throw Error(DUDI7_ERR_NOTFORMAT, "Invalid Silver ANM track layout");
}

struct LegacyAnimation
{
    uint32_t Frames;
    std::vector<uint32_t> Keys;
};

auto ReadLegacy(Reader &file) -> std::optional<LegacyAnimation>
{
    if (file.Size() < LegacyHeaderSize + LegacyFrameSize || file.Size() > 16 * 1024 * 1024)
        return std::nullopt;
    // Four clips under chars/pig use a different frame-major layout. The
    // stored timestamps and fixed record size are consistent across all four.
    file.Seek(0);
    if (file.U32() != 0)
        return std::nullopt;
    const uint32_t keys = file.U32();
    if (file.U32() != LegacyHeaderSize || LegacyHeaderSize + keys * LegacyFrameSize != file.Size())
        return std::nullopt;
    LegacyAnimation result{file.U32(), {}};
    if (file.U32() != 0)
        return std::nullopt;
    for (uint32_t i = 0; i < keys; ++i)
    {
        file.Seek(LegacyHeaderSize + i * LegacyFrameSize);
        const uint32_t frame = file.U32();
        if (frame >= result.Frames || (!result.Keys.empty() && frame <= result.Keys.back()))
            return std::nullopt;
        result.Keys.push_back(frame);
    }
    return result;
}

auto ReadLayout(Reader &file) -> Animation
{
    Require(file.Size() >= HeaderSize && file.Size() <= 16 * 1024 * 1024);
    file.Seek(0);
    Animation animation{file.U32(), file.U32(), file.U32(), file.U32(), 0, {}};
    Require(animation.RigType <= 6 && animation.Nodes > 0 && animation.Nodes <= 256);

    // The Steam loader at 0x4d6190 relocates the track directories relative
    // to the end of all the offset tables. Only the first three are populated
    // in the installed files. The final five words are runtime pointer slots.
    const std::array counts{file.U32(), file.U32(), file.U32()};
    Require(file.U32() == 0 && file.U32() == 0);
    for (unsigned i = 0; i < 5; ++i)
        Require(file.U32() == 0);
    animation.TrackData = HeaderSize + 4LL * (static_cast<int64_t>(counts[0]) + counts[1] + counts[2]);
    Require(animation.TrackData <= file.Size());

    std::vector<std::pair<int64_t, int64_t>> spans;
    int64_t table = HeaderSize;
    for (size_t kind = 0; kind < counts.size(); ++kind)
    {
        for (uint32_t i = 0; i < counts[kind]; ++i)
        {
            file.Seek(table);
            const int64_t offset = animation.TrackData + file.U32();
            table += 4;
            Require(offset <= file.Size() - 4);
            file.Seek(offset);
            Require(file.U8() == kind);
            const uint8_t node = file.U8();
            const uint8_t keys = file.U8();
            // The last header byte is unused by the track readers.
            Require(keys != 0);
            const int64_t size = 4 + keys * KeySizes[kind];
            Require(size <= file.Size() - offset);
            animation.Tracks[kind].push_back({offset, node, keys});
            spans.emplace_back(offset, size);
        }
    }
    std::ranges::sort(spans);
    int64_t end = animation.TrackData;
    for (const auto &[offset, size] : spans)
    {
        Require(offset == end);
        end += size;
    }
    Require(end == file.Size());
    return animation;
}

enum class Encoding
{
    Zero,
    Float,
    Fixed,
    Mixed,
};

auto Classify(uint32_t bits) -> Encoding
{
    const float value = std::bit_cast<float>(bits);
    if (value == 0)
        return Encoding::Zero;
    const float magnitude = std::abs(value);
    return std::isfinite(value) && magnitude >= 1e-30f && magnitude <= 1e8f ? Encoding::Float : Encoding::Fixed;
}

auto Number(uint32_t bits, Encoding encoding) -> std::string
{
    if (encoding == Encoding::Mixed)
    {
        char hex[8];
        const auto end = std::to_chars(hex, hex + sizeof(hex), bits, 16).ptr;
        return "0x" + std::string(sizeof(hex) - (end - hex), '0') + std::string(hex, end);
    }
    if (encoding == Encoding::Fixed)
        return GltfWriter::Num(std::bit_cast<int32_t>(bits) / 65536.0);
    return GltfWriter::Num(std::bit_cast<float>(bits));
}

struct Key
{
    uint32_t Frame;
    std::array<uint32_t, 3> Vector;
    int32_t Angle = 0;
    std::array<uint32_t, 4> Quaternion{};
};

using KeyTables = std::array<std::vector<std::vector<Key>>, TrackNames.size()>;

void Column(std::string &text, std::string_view value, size_t width)
{
    text += value;
    text.append(value.size() < width ? width - value.size() : 1, ' ');
}

auto ReadKeys(Reader &file, const Animation &animation, Encoding &encoding) -> KeyTables
{
    KeyTables tables;
    const auto observe = [&encoding](uint32_t bits) {
        const auto candidate = Classify(bits);
        if (candidate == Encoding::Zero || encoding == candidate)
            return;
        encoding = encoding == Encoding::Zero ? candidate : Encoding::Mixed;
    };

    // 0x46b980 and 0x46b1a0 use frame/vector records and, for rotations,
    // an additional angle in 1/256 degrees and an absolute XYZW quaternion.
    for (size_t kind = 0; kind < tables.size(); ++kind)
    {
        for (const auto &track : animation.Tracks[kind])
        {
            file.Seek(track.Offset + 4);
            auto &keys = tables[kind].emplace_back();
            keys.reserve(track.Keys);
            for (unsigned i = 0; i < track.Keys; ++i)
            {
                Key key;
                key.Frame = file.U32();
                Require(key.Frame <= animation.Frames && (keys.empty() || key.Frame > keys.back().Frame));
                for (auto &value : key.Vector)
                {
                    value = file.U32();
                    observe(value);
                }
                if (kind == 1)
                {
                    key.Angle = file.I32();
                    for (auto &value : key.Quaternion)
                    {
                        value = file.U32();
                        observe(value);
                    }
                }
                keys.push_back(key);
            }
        }
    }
    return tables;
}

auto DescribeAnimation(const Animation &animation, Encoding encoding, int64_t size) -> std::string
{
    constexpr std::array encodings{"Zero values only", "IEEE float", "16.16 fixed point", "Mixed word patterns (shown in hex)"};
    std::string text = "Silver animation\n\nRig type\t" + std::to_string(animation.RigType) +
                       "\nFrame count\t" + std::to_string(animation.Frames) +
                       "\nLoop flag\t" + std::to_string(animation.Loop) +
                       "\nDeclared node count\t" + std::to_string(animation.Nodes) +
                       "\nCoordinate storage\t" + encodings[static_cast<size_t>(encoding)] + "\n";
    for (size_t kind = 0; kind < TrackNames.size(); ++kind)
        text += std::string(TrackNames[kind]) + " tracks\t" + std::to_string(animation.Tracks[kind].size()) + "\n";
    text += "\nSection             File offset   Size in bytes\n";
    const auto row = [&text](const char *name, int64_t offset, int64_t length) {
        Column(text, name, 20);
        Column(text, std::to_string(offset), 14);
        text += std::to_string(length) + "\n";
    };
    row("Header", 0, HeaderSize);
    row("Track offsets", HeaderSize, animation.TrackData - HeaderSize);
    row("Keyframes", animation.TrackData, size - animation.TrackData);
    return text;
}

auto DescribeOffsets(const Animation &animation) -> std::string
{
    if (animation.TrackData == HeaderSize)
        return "Silver animation track offsets\n\nNo tracks.\n";

    std::string text = "Silver animation track offsets\n\n"
                       "File offsets are relative to the start of the ANM file.\n"
                       "Keyframe offsets are relative to the start of keyframes.bin.\n\n"
                       "Track type    Track   Node    Keys   File offset   Keyframe offset\n";
    for (size_t kind = 0; kind < animation.Tracks.size(); ++kind)
    {
        for (size_t i = 0; i < animation.Tracks[kind].size(); ++i)
        {
            const auto &track = animation.Tracks[kind][i];
            Column(text, TrackNames[kind], 14);
            Column(text, std::to_string(i), 8);
            Column(text, std::to_string(track.Node), 8);
            Column(text, std::to_string(track.Keys), 7);
            Column(text, std::to_string(track.Offset), 14);
            text += std::to_string(track.Offset - animation.TrackData) + "\n";
        }
    }
    return text;
}

auto DescribeKeys(const Animation &animation, const KeyTables &tables, Encoding encoding) -> std::string
{
    std::string text = "Silver animation keyframes\n";
    if (animation.TrackData == HeaderSize)
        return text + "\nNo keyframes.\n";
    if (encoding == Encoding::Mixed)
        text += "\nCoordinate words are shown in hex because their numeric encoding is mixed.\n";

    constexpr std::array titles{"Translation", "Rotation", "Scale"};
    for (size_t kind = 0; kind < tables.size(); ++kind)
    {
        if (tables[kind].empty())
            continue;
        text += "\n" + std::string(titles[kind]) + "\n";
        for (size_t i = 0; i < tables[kind].size(); ++i)
        {
            const auto node = animation.Tracks[kind][i].Node;
            text += "\nTrack " + std::to_string(i) + ", node " + std::to_string(node) + "\n";
            text += kind == 1 ? "Frame   Angle (deg)   Axis (X, Y, Z)\n"
                              : "Frame   X                Y                Z\n";
            for (const auto &key : tables[kind][i])
            {
                Column(text, std::to_string(key.Frame), 8);
                if (kind == 1)
                {
                    Column(text, GltfWriter::Num(key.Angle / 256.0), 14);
                    text += "(" + Number(key.Vector[0], encoding) + ", " + Number(key.Vector[1], encoding) +
                            ", " + Number(key.Vector[2], encoding) + ")\n";
                    text += "        Quaternion    (" + Number(key.Quaternion[0], encoding) + ", " +
                            Number(key.Quaternion[1], encoding) + ", " + Number(key.Quaternion[2], encoding) +
                            ", " + Number(key.Quaternion[3], encoding) + ")\n";
                }
                else
                {
                    Column(text, Number(key.Vector[0], encoding), 17);
                    Column(text, Number(key.Vector[1], encoding), 17);
                    text += Number(key.Vector[2], encoding) + "\n";
                }
            }
        }
    }
    return text;
}

class SilverAnmArchive : public Archive
{
  public:
    static auto RequiresExtension() -> bool { return false; }

    static auto Check(Reader &file) -> bool
    {
        // Some shipped animations have no suffix at all.
        if (!ExtensionMatches("*.ANM;*.AN2;*", file.Path()))
            return false;
        if (ReadLegacy(file))
            return true;
        // The complete bounded directory is the signature for these files.
        ReadLayout(file);
        return true;
    }

    void Parse() override
    {
        _formatId = "SILVERANM";
        _dirSeparator = "/";
        _extractInternal = true;

        if (const auto legacy = ReadLegacy(*_stream))
        {
            const auto headerView = AddText("animation.txt", "Silver frame-major animation\n\nFrame count\t" +
                                            std::to_string(legacy->Frames) + "\nStored frames\t" +
                                            std::to_string(legacy->Keys.size()) + "\nFrame record size\t" +
                                            std::to_string(LegacyFrameSize) +
                                            " bytes\n\nFrame indexes are listed in frames.csv. The frame prefix and node records are exported separately.\n"
                                            "The node values are signed 16.16 numbers. Their individual meanings and the flag bits are unverified.\n");
            std::string csv = "frame,file_offset\n";
            std::string prefixes = "frame,file_offset,word0,word1,word2,word3,word4,word5,word6\n";
            std::string nodes = "frame,node,file_offset,flag,v0,v1,v2,v3,v4,v5,v6,v7,v8\n";
            // The four shipped frame-major clips have seven prefix words followed by twenty 37-byte records.
            for (size_t i = 0; i < legacy->Keys.size(); ++i)
            {
                const auto offset = LegacyHeaderSize + static_cast<int64_t>(i) * LegacyFrameSize;
                const auto frame = std::to_string(legacy->Keys[i]);
                csv += frame + ',' + std::to_string(offset) + '\n';
                _stream->Seek(offset + 4);
                prefixes += frame + ',' + std::to_string(_stream->Pos());
                for (int64_t word = 0; word < LegacyPrefixWords; ++word)
                    prefixes += ',' + std::to_string(_stream->I32());
                prefixes += '\n';
                for (int64_t node = 0; node < LegacyNodeCount; ++node)
                {
                    const auto recordOffset = _stream->Pos();
                    nodes += frame + ',' + std::to_string(node) + ',' + std::to_string(recordOffset) + ',' + std::to_string(_stream->U8());
                    for (int axis = 0; axis < 9; ++axis)
                        nodes += ',' + GltfWriter::Num(_stream->I32() / 65536.0);
                    nodes += '\n';
                }
            }
            AddText("frames.csv", std::move(csv));
            AddText("frame-prefixes.csv", std::move(prefixes));
            const auto framesView = AddText("frame-records.csv", std::move(nodes));
            Add("header.bin", 0, LegacyHeaderSize, headerView);
            Add("keyframes.bin", LegacyHeaderSize, _stream->Size() - LegacyHeaderSize, framesView);
            return;
        }

        const auto animation = ReadLayout(*_stream);
        auto encoding = Encoding::Zero;
        const auto tables = ReadKeys(*_stream, animation, encoding);
        const auto headerView = AddText("animation.txt", DescribeAnimation(animation, encoding, _stream->Size()));
        for (size_t kind = 0; kind < tables.size(); ++kind)
        {
            if (tables[kind].empty())
                continue;
            std::string csv = kind == 1 ? "track,node,frame,axis_x,axis_y,axis_z,angle_degrees,qx,qy,qz,qw\n"
                                       : "track,node,frame,x,y,z\n";
            for (size_t i = 0; i < tables[kind].size(); ++i)
            {
                const auto node = animation.Tracks[kind][i].Node;
                const auto prefix = std::to_string(i) + "," + std::to_string(node) + ",";
                for (const auto &key : tables[kind][i])
                {
                    csv += prefix + std::to_string(key.Frame);
                    for (auto value : key.Vector)
                        csv += "," + Number(value, encoding);
                    if (kind == 1)
                    {
                        csv += "," + GltfWriter::Num(key.Angle / 256.0);
                        for (auto value : key.Quaternion)
                            csv += "," + Number(value, encoding);
                    }
                    csv += "\n";
                }
            }
            AddText(std::string(TrackNames[kind]) + ".csv", std::move(csv));
        }

        const auto offsetsView = AddText("decoded/track-offsets.txt", DescribeOffsets(animation));
        const auto keyframesView = AddText("decoded/keyframes.txt", DescribeKeys(animation, tables, encoding));
        // DataX stores the one-based index of the decoded preview.
        Add("header.bin", 0, HeaderSize, headerView);
        Add("track-offsets.bin", HeaderSize, animation.TrackData - HeaderSize, offsetsView);
        Add("keyframes.bin", animation.TrackData, _stream->Size() - animation.TrackData, keyframesView);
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
    auto AddText(const std::string &name, std::string text) -> int64_t
    {
        Add(name, 0, text.size());
        _text.push_back(std::move(text));
        return static_cast<int64_t>(_text.size());
    }

    std::vector<std::string> _text;
};
} // namespace

void RegisterSilverAnm()
{
    Register<SilverAnmArchive>("*.ANM;*.AN2", "Silver character animation (*.ANM, *.AN2)");
}
} // namespace Dud
