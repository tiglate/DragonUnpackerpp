// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at http://mozilla.org/MPL/2.0/.

#include "Registry.h"
#include "codecs/Lz4.h"

#include <algorithm>
#include <array>

namespace Dud
{
namespace
{
constexpr int64_t HeaderSize = 16;
constexpr int64_t TgaHeaderSize = 18;
constexpr int PaletteSize = 768;
constexpr uint32_t MaxSide = 4096;
constexpr int64_t MaxPackedBlock = 32 * 1024 * 1024;

struct Block
{
    int64_t Offset;
    int Size;
};

struct Frame
{
    Block Palette;
    Block Pixels;
};

void Require(bool valid)
{
    if (!valid)
        throw Error(DUDI7_ERR_NOTFORMAT, "Invalid Silver SMG layout");
}

auto ReadBlock(Reader &file) -> Block
{
    Require(file.Size() - file.Pos() >= 4);
    const auto size = file.U32();
    const auto start = file.Pos();
    Require(size > 0 && size <= MaxPackedBlock && size <= file.Size() - start);
    file.Skip(size);
    return {start, static_cast<int>(size)};
}

auto FrameName(size_t index, bool loop) -> std::string
{
    if (loop)
        return "loop-frame";
    auto number = std::to_string(index);
    if (number.size() < 4)
        number.insert(0, 4 - number.size(), '0');
    return "frame-" + number;
}

class SilverSmgArchive : public Archive
{
  public:
    static auto RequiresExtension() -> bool { return true; }

    static auto Check(Reader &file) -> bool
    {
        if (file.Size() < HeaderSize + 10)
            return false;
        file.Seek(0);
        const auto width = file.U32();
        const auto height = file.U32();
        const auto frames = file.U32();
        const auto loop = file.U32();
        return width > 0 && height > 0 && width <= MaxSide && height <= MaxSide && frames > 0 &&
               frames <= (file.Size() - HeaderSize) / 10 && loop <= 1;
    }

    void Parse() override
    {
        Require(Check(*_stream));
        _stream->Seek(0);
        _width = _stream->U32();
        _height = _stream->U32();
        const auto primaryFrames = _stream->U32();
        const auto loop = _stream->U32();

        // 0x5074c0 reads four header words. 0x5076f0 reads a palette block
        // followed by a pixel block, both prefixed by their compressed length.
        for (uint32_t i = 0; i < primaryFrames; ++i)
            _frames.push_back({ReadBlock(*_stream), ReadBlock(*_stream)});
        if (loop != 0 && _stream->Pos() != _stream->Size())
            _frames.push_back({ReadBlock(*_stream), ReadBlock(*_stream)});
        Require(_stream->Pos() == _stream->Size());

        _formatId = "SILVERSMG";
        _dirSeparator = "/";
        _extractInternal = true;
        _info = "Silver indexed animation\n\nDimensions\t" + std::to_string(_width) + " x " + std::to_string(_height) +
                "\nPrimary frames\t" + std::to_string(primaryFrames) + "\nExtra loop frame\t" +
                (loop == 0 ? "Not declared" : (_frames.size() > primaryFrames ? "Present" : "Declared, absent at end of file")) +
                "\n\nPalette and pixel blocks contain LZ4-compressed byte deltas. The renderer adds them to the previous frame modulo 256.\n"
                "The TGA entries contain the reconstructed RGB palette and pixel indices.\n"
                "Frame timing and audio are supplied outside this file.\n";
        _table = "frame,palette_offset,palette_size,pixels_offset,pixels_size\n";
        for (size_t i = 0; i < _frames.size(); ++i)
        {
            const auto &frame = _frames[i];
            _table += (i == primaryFrames ? "loop" : std::to_string(i)) + ',' +
                      std::to_string(frame.Palette.Offset) + ',' + std::to_string(frame.Palette.Size) + ',' +
                      std::to_string(frame.Pixels.Offset) + ',' + std::to_string(frame.Pixels.Size) + '\n';
        }
        Add("animation.txt", 0, _info.size());
        Add("frames.csv", 0, _table.size());
        const int64_t firstPreview = Count() + 1;
        const int64_t previewSize = TgaHeaderSize + PaletteSize + static_cast<int64_t>(_width) * _height;
        for (size_t i = 0; i < _frames.size(); ++i)
            Add("frames/" + FrameName(i, i == primaryFrames) + ".tga", 0, previewSize);
        Add("chunks/header.bin", 0, HeaderSize, 1);
        for (size_t i = 0; i < _frames.size(); ++i)
        {
            const auto &frame = _frames[i];
            const auto start = frame.Palette.Offset - 4;
            Add("chunks/" + FrameName(i, i == primaryFrames) + ".bin", start,
                frame.Pixels.Offset + frame.Pixels.Size - start, firstPreview + static_cast<int64_t>(i));
        }
    }

    auto Extract(int64_t index, const Sink &sink) -> int32_t override
    {
        if (index == 0)
            return ExtractBytes(_info.data(), _info.size(), sink);
        if (index == 1)
            return ExtractBytes(_table.data(), _table.size(), sink);
        const auto frameIndex = static_cast<size_t>(index - 2);
        if (frameIndex >= _frames.size())
            return Archive::Extract(index, sink);

        if (frameIndex + 1 < _nextFrame || _pixels.empty())
        {
            _nextFrame = 0;
            _palette.fill(0);
            _pixels.assign(static_cast<size_t>(_width) * _height, 0);
        }
        while (_nextFrame <= frameIndex)
            DecodeFrame();

        std::array<uint8_t, TgaHeaderSize + PaletteSize> header{};
        header[1] = 1; // Color map present.
        header[2] = 1; // Uncompressed indexed image.
        header[6] = 1; // 256 entries.
        header[7] = 24;
        header[12] = static_cast<uint8_t>(_width);
        header[13] = static_cast<uint8_t>(_width >> 8);
        header[14] = static_cast<uint8_t>(_height);
        header[15] = static_cast<uint8_t>(_height >> 8);
        header[16] = 8;
        header[17] = 0x20; // Top-left origin.
        for (size_t i = 0; i < _palette.size(); i += 3)
        {
            header[TgaHeaderSize + i] = _palette[i + 2];
            header[TgaHeaderSize + i + 1] = _palette[i + 1];
            header[TgaHeaderSize + i + 2] = _palette[i];
        }
        const auto result = ExtractBytes(header.data(), header.size(), sink);
        return result == DUDI7_OK ? ExtractBytes(_pixels.data(), _pixels.size(), sink) : result;
    }

  private:
    void DecodeBlock(const Block &block, uint8_t *output, size_t size)
    {
        _packed.resize(static_cast<size_t>(block.Size));
        _stream->Seek(block.Offset);
        _stream->ReadBuffer(_packed.data(), _packed.size());
        if (Lz4DecompressBlock(_packed.data(), block.Size, output, static_cast<int>(size)) != static_cast<int>(size))
            Fail(DUDI7_ERR_IO, "Invalid LZ4 delta in Silver SMG frame " + std::to_string(_nextFrame));
    }

    void DecodeFrame()
    {
        const auto &frame = _frames[_nextFrame];
        std::array<uint8_t, PaletteSize> paletteDelta;
        _pixelDelta.resize(_pixels.size());
        DecodeBlock(frame.Palette, paletteDelta.data(), paletteDelta.size());
        DecodeBlock(frame.Pixels, _pixelDelta.data(), _pixelDelta.size());
        // Do not advance or alter either accumulator until both blocks decode successfully.
        for (size_t i = 0; i < _palette.size(); ++i)
            _palette[i] = static_cast<uint8_t>(_palette[i] + paletteDelta[i]);
        for (size_t i = 0; i < _pixels.size(); ++i)
            _pixels[i] = static_cast<uint8_t>(_pixels[i] + _pixelDelta[i]);
        ++_nextFrame;
    }

    uint32_t _width = 0;
    uint32_t _height = 0;
    size_t _nextFrame = 0;
    std::vector<Frame> _frames;
    std::array<uint8_t, PaletteSize> _palette{};
    std::vector<uint8_t> _pixels;
    std::vector<uint8_t> _pixelDelta;
    std::vector<uint8_t> _packed;
    std::string _info;
    std::string _table;
};
} // namespace

void RegisterSilverSmg()
{
    Register<SilverSmgArchive>("*.SMG", "Silver indexed animation (*.SMG)");
}
} // namespace Dud
