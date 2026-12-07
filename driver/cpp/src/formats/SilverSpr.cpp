// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at http://mozilla.org/MPL/2.0/.

#include "Registry.h"
#include "codecs/PngWriter.h"
#include "codecs/SilverPalette.h"

#include <algorithm>
#include <bit>
#include <cstdlib>

namespace Dud
{
namespace
{
constexpr int64_t HeaderSize = 28;
constexpr int64_t FrameRecordSize = 20;
constexpr uint16_t Transparent = 256;
constexpr int64_t MaxPixels = 16 * 1024 * 1024;

enum class SpriteType : uint32_t
{
    Indexed,
    Blend,
    Texture,
};

struct Frame
{
    uint32_t Size;
    uint32_t Width;
    uint32_t Height;
    int32_t X;
    int32_t Y;
    int64_t Offset = 0;
    std::vector<uint16_t> Pixels;
};

void Require(bool valid)
{
    if (!valid)
        throw Error(DUDI7_ERR_NOTFORMAT, "Invalid Silver SPR layout");
}

auto ReadAnimations(Reader &file, uint32_t count, uint32_t frames) -> std::string
{
    // 0x50c100 replaces the pointer slots and walks a 20-byte animation header and its command words.
    Require(24LL * count <= file.Size() - file.Pos());
    file.Skip(4LL * count);
    std::string text = "Silver sprite animations\n";
    for (uint32_t animation = 0; animation < count; ++animation)
    {
        Require(file.Size() - file.Pos() >= 20);
        const auto declaredFrames = file.U32();
        const auto interval = file.U32();
        const int64_t words = file.U32();
        const auto firstFrame = file.U32();
        file.Skip(4);
        Require(words <= (file.Size() - file.Pos()) / 4);
        text += "\nAnimation " + std::to_string(animation) + "\nDeclared frames\t" + std::to_string(declaredFrames) +
                "\nFrame interval (game ticks)\t" + std::to_string(interval) + "\nStart frame\t" + std::to_string(firstFrame) +
                (firstFrame < frames ? "" : " (missing from this bank)") + "\n\nWord\tInstruction\tValue\n";
        for (int64_t word = 0; word < words; ++word)
        {
            const int32_t command = file.I32();
            text += std::to_string(word) + '\t';
            if (command >= 0)
            {
                // The installed bigguns.spr and spinall.spr include references beyond their stored frames.
                text += static_cast<uint32_t>(command) < frames ? "Frame\t" : "Missing frame\t";
                text += std::to_string(command) + '\n';
                continue;
            }
            Require(command >= -7);
            // 0x50bc60 follows the jump, ends the sprite, or selects a random frame.
            constexpr const char *names[]{"Jump to word", "Command 2", "Command 3", "Stop", "Command 5", "Command 6", "Random frame"};
            text += names[-command - 1];
            if (command == -1 || command == -2 || command == -5)
            {
                Require(++word < words);
                const int64_t value = file.I32();
                text += '\t' + std::to_string(command == -1 ? value - 5 : value);
            }
            text += '\n';
        }
    }
    return text;
}

void ReadRows(Reader &file, Frame &frame, bool indexed, int64_t end)
{
    // 0x4d8ed0 reads signed runs. Negative skips pixels and positive draws pixels.
    // Blend rows contain the same coverage runs without palette literals.
    for (uint32_t y = 0; y < frame.Height; ++y)
    {
        Require(end - file.Pos() >= 2);
        const auto size = file.U16();
        const auto rowEnd = file.Pos() + size;
        Require(rowEnd <= end);
        uint32_t x = 0;
        while (file.Pos() < rowEnd)
        {
            const int run = std::bit_cast<int8_t>(file.U8());
            const auto length = static_cast<uint32_t>(std::abs(run));
            Require(length > 0 && length <= frame.Width - x);
            if (indexed && run > 0)
            {
                Require(length <= rowEnd - file.Pos());
                for (uint32_t i = 0; i < length; ++i)
                    frame.Pixels[static_cast<size_t>(y) * frame.Width + x + i] = file.U8();
            }
            x += length;
        }
        Require(x == frame.Width);
    }
    Require(file.Pos() == end);
}

void ReadFrame(Reader &file, Frame &frame, SpriteType type, unsigned &peak)
{
    frame.Offset = file.Pos();
    Require(file.Size() - file.Pos() >= 4 && file.U32() == frame.Size && frame.Size <= file.Size() - file.Pos());
    const auto start = file.Pos();
    const auto end = start + frame.Size;
    const auto area = static_cast<int64_t>(frame.Width) * frame.Height;
    frame.Pixels.resize(static_cast<size_t>(area), Transparent);
    if (type == SpriteType::Indexed)
    {
        Require(frame.Size >= 4 && file.U16() == frame.Width && file.U16() == frame.Height);
        ReadRows(file, frame, true, end);
        return;
    }
    if (type == SpriteType::Blend)
    {
        // 0x4d9900 uses the first word to locate the dense blend-table indices.
        Require(frame.Size >= 2);
        const auto offset = file.U16();
        Require(offset >= 2 && offset + area <= frame.Size);
        ReadRows(file, frame, false, start + offset);
    }
    else
        Require(area == frame.Size);

    for (auto &pixel : frame.Pixels)
    {
        const auto value = file.U8();
        if (value != 0)
            pixel = value;
        peak = std::max(peak, static_cast<unsigned>(value));
    }
    file.Seek(end); // The blend map can be followed by extra bytes retained in the raw frame.
}

auto EncodeFrame(const Frame &frame, SpriteType type, const SilverPalette &palette, unsigned peak) -> std::vector<uint8_t>
{
    std::vector<uint8_t> rgba(frame.Pixels.size() * 4);
    for (size_t i = 0; i < frame.Pixels.size(); ++i)
    {
        const auto value = frame.Pixels[i];
        if (value == Transparent)
            continue;
        auto *color = rgba.data() + i * 4;
        if (type == SpriteType::Blend)
        {
            std::fill_n(color, 3, uint8_t{255});
            color[3] = static_cast<uint8_t>(value * 255 / peak);
        }
        else
        {
            std::copy_n(palette.Colors.data() + value * 3, 3, color);
            color[3] = 255;
        }
    }
    return EncodeRgbaPng(rgba, frame.Width, frame.Height);
}

class SilverSprArchive : public Archive
{
  public:
    static auto RequiresExtension() -> bool { return true; }

    static auto Check(Reader &file) -> bool
    {
        if (file.Size() <= HeaderSize || file.Size() > 16 * 1024 * 1024)
            return false;
        file.Seek(0);
        if (file.U32() != file.Size() - 4)
            return false;
        file.Skip(4);
        const auto type = file.U32();
        const auto frames = file.U32();
        return type <= static_cast<uint32_t>(SpriteType::Texture) && frames > 0 &&
               frames <= (file.Size() - HeaderSize) / (FrameRecordSize + 4);
    }

    void Parse() override
    {
        Require(Check(*_stream));
        _stream->Seek(4);
        const auto id = _stream->U32();
        const auto type = static_cast<SpriteType>(_stream->U32());
        const auto count = _stream->U32();
        _stream->Skip(4);
        const auto animations = _stream->U32();
        _stream->Skip(4);
        // 0x50c240 loads the frame descriptors and patches the size words to point at the actual pixel blocks.
        std::vector<Frame> frames;
        int64_t pixels = 0;
        for (uint32_t i = 0; i < count; ++i)
        {
            Frame frame{_stream->U32(), _stream->U32(), _stream->U32(), _stream->I32(), _stream->I32(), 0, {}};
            Require(frame.Width > 0 && frame.Height > 0 && frame.Width <= 8192 && frame.Height <= 8192);
            pixels += static_cast<int64_t>(frame.Width) * frame.Height;
            Require(pixels <= MaxPixels);
            frames.push_back(std::move(frame));
        }
        const auto animationStart = _stream->Pos();
        const auto animationText = ReadAnimations(*_stream, animations, count);
        const auto framesStart = _stream->Pos();
        unsigned peak = 1;
        for (auto &frame : frames)
            ReadFrame(*_stream, frame, type, peak);
        Require(_stream->Pos() == _stream->Size());

        _formatId = "SILVERSPR";
        _dirSeparator = "/";
        _extractInternal = true;
        const auto palette = type == SpriteType::Blend ? SilverPalette{} : LoadSilverPalette(_stream->Path());
        constexpr const char *types[]{"Indexed runs", "Background-dependent blend effect", "Raw indexed texture"};
        std::string summary = "Silver sprite bank\n\nBank ID\t" + std::to_string(id) + "\nType\t" +
                              types[static_cast<uint32_t>(type)] + "\nFrames\t" + std::to_string(count) +
                              "\nAnimations\t" + std::to_string(animations) + '\n';
        if (type == SpriteType::Blend)
            summary += "\nBlend frames show mask intensity scaled to the bank's largest value. The game blends these values with the scene.\n";
        else
            summary += palette.FromGame ? "\nPalette\tfixed.pal\n" : "\nPalette\tGrayscale fallback (fixed.pal unavailable)\n";
        const auto headerView = AddText("sprites.txt", summary);
        const auto animView = animations != 0 ? AddText("animations.txt", animationText) : 0;
        std::string table = "frame,width,height,x_offset,y_offset,payload_offset,payload_size\n";
        for (uint32_t i = 0; i < count; ++i)
        {
            const auto &frame = frames[i];
            table += std::to_string(i) + ',' + std::to_string(frame.Width) + ',' + std::to_string(frame.Height) + ',' +
                     std::to_string(frame.X) + ',' + std::to_string(frame.Y) + ',' +
                     std::to_string(frame.Offset + 4) + ',' + std::to_string(frame.Size) + '\n';
        }
        const auto frameView = AddText("frames.csv", table);
        for (uint32_t i = 0; i < count; ++i)
            AddGenerated("frames/" + FrameName(i) + ".png", EncodeFrame(frames[i], type, palette, peak));
        Add("chunks/header.bin", 0, HeaderSize, headerView);
        Add("chunks/frame-table.bin", HeaderSize, animationStart - HeaderSize, frameView);
        if (animations != 0)
            Add("chunks/animations.bin", animationStart, framesStart - animationStart, animView);
        for (uint32_t i = 0; i < count; ++i)
            Add("chunks/" + FrameName(i) + ".bin", frames[i].Offset, 4LL + frames[i].Size, frameView + 1 + i);
    }

    auto Extract(int64_t index, const Sink &sink) -> int32_t override
    {
        if (static_cast<size_t>(index) < _generated.size())
        {
            const auto &data = _generated[index];
            return ExtractBytes(data.data(), data.size(), sink);
        }
        return Archive::Extract(index, sink);
    }

  private:
    static auto FrameName(uint32_t i) -> std::string
    {
        auto number = std::to_string(i);
        if (number.size() < 3)
            number.insert(0, 3 - number.size(), '0');
        return "frame-" + number;
    }

    auto AddGenerated(const std::string &name, std::vector<uint8_t> data) -> int64_t
    {
        Add(name, 0, data.size());
        _generated.push_back(std::move(data));
        return static_cast<int64_t>(_generated.size());
    }

    auto AddText(const std::string &name, const std::string &text) -> int64_t
    {
        return AddGenerated(name, {text.begin(), text.end()});
    }

    std::vector<std::vector<uint8_t>> _generated;
};
} // namespace

void RegisterSilverSpr()
{
    Register<SilverSprArchive>("*.SPR", "Silver sprite bank (*.SPR)");
}
} // namespace Dud
