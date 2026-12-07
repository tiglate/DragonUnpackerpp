// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at http://mozilla.org/MPL/2.0/.

#include "PathUtil.h"
#include "Registry.h"
#include "codecs/Rnc.h"
#include "codecs/SilverBitmap.h"

#include <optional>

namespace Dud
{
namespace
{
constexpr int64_t PaletteOffset = 44;
constexpr int64_t PixelsOffset = PaletteOffset + std::tuple_size_v<SilverBitmapPalette>;
constexpr uint32_t MaxPixels = 16 * 1024 * 1024;

struct BitmapLayout
{
    uint32_t Width;
    uint32_t Height;
    uint32_t ImageSize;
    uint32_t Stride;
    std::optional<RncHeader> Compression;
};

auto ReadLayout(Reader &file) -> std::optional<BitmapLayout>
{
    // The menu (0x4e9890), map (0x4da830) and credits (0x49b0a0) loaders
    // read 40 descriptor bytes, a four-byte word, and 256 RGB triples.
    if (file.Size() <= PixelsOffset)
        return std::nullopt;
    file.Seek(0);
    if (file.U32() != 0)
        return std::nullopt;
    const auto width = file.U32();
    const auto height = file.U32();
    const auto bytesPerPixel = file.U32();
    const auto size = file.U32();
    const auto stride = file.U32();
    if (width == 0 || height == 0 || stride < width || bytesPerPixel != 1 ||
        size > MaxPixels || static_cast<uint64_t>(stride) * height != size)
        return std::nullopt;

    const auto storedSize = file.Size() - PixelsOffset;
    if (storedSize == size)
        return BitmapLayout{width, height, size, stride, std::nullopt};
    // bridge.alt stores its pixel plane as a single RNC stream after the RGB palette.
    std::array<uint8_t, RncHeaderSize> header;
    file.Seek(PixelsOffset);
    RncHeader rnc;
    if (file.Read(header.data(), header.size()) != header.size() ||
        !RncReadHeader(header.data(), header.size(), rnc) || rnc.UnpackedSize != size ||
        static_cast<int64_t>(rnc.PackedSize) + static_cast<int64_t>(RncHeaderSize) != storedSize)
        return std::nullopt;
    return BitmapLayout{width, height, size, stride, rnc};
}

auto Hex(uint32_t value) -> std::string
{
    constexpr char digits[] = "0123456789abcdef";
    std::string hex = "0x00000000";
    for (std::size_t i = hex.size(); i > 2; --i)
    {
        hex[i - 1] = digits[value & 0xf];
        value >>= 4;
    }
    return hex;
}

class SilverBitmapArchive : public Archive
{
  public:
    static auto Check(Reader &file) -> bool
    {
        const auto extension = ToLower(ExtensionOf(file.Path()));
        return (extension.empty() || extension == ".raw" || extension == ".alt") && ReadLayout(file).has_value();
    }

    void Parse() override
    {
        const auto layout = ReadLayout(*_stream);
        if (!layout)
            Fail(DUDI7_ERR_NOTFORMAT, "Invalid Silver bitmap layout");
        _formatId = "SILVERBITMAP";
        _dirSeparator = "/";
        _extractInternal = true;

        SilverBitmapPalette palette;
        _stream->Seek(PaletteOffset);
        _stream->ReadBuffer(palette.data(), palette.size());
        const auto storedSize = _stream->Size() - PixelsOffset;
        const auto &compression = layout->Compression;
        std::string report = "Silver indexed bitmap\n\nDimensions\t" + std::to_string(layout->Width) + " x " +
                             std::to_string(layout->Height) + " pixels\nRow stride\t" + std::to_string(layout->Stride) +
                             " bytes\nPalette entries\t256\nPixel encoding\t" +
                             (compression ? "RNC method " + std::to_string(compression->Method) : "Uncompressed") +
                             "\nStored pixel bytes\t" + std::to_string(storedSize) +
                             "\nDecoded pixel bytes\t" + std::to_string(layout->ImageSize) + '\n';
        if (compression)
            report += "Packed CRC-16\t" + Hex(compression->PackedCrc) + "\nDecoded CRC-16\t" + Hex(compression->UnpackedCrc) + '\n';
        report += "\nBitmap descriptor words\nOffset\tField\tStored value\n";
        constexpr std::array fields{"Unknown", "Width", "Height", "Bytes per pixel", "Decoded pixel bytes", "Row stride",
                                    "Pixel pointer slot", "Row table pointer slot", "Unknown", "Unknown", "Extra word"};
        _stream->Seek(0);
        for (unsigned i = 0; i < fields.size(); ++i)
            report += std::to_string(i * 4) + '\t' + fields[i] + '\t' + Hex(_stream->U32()) + '\n';

        const auto reportIndex = AddPreview("bitmap.txt", {report.begin(), report.end()});
        std::vector<uint8_t> indexedPixels;
        int64_t bitmapIndex;
        if (compression)
        {
            std::vector<uint8_t> packed(static_cast<size_t>(storedSize));
            _stream->Seek(PixelsOffset);
            _stream->ReadBuffer(packed.data(), packed.size());
            try
            {
                indexedPixels = RncUnpack(packed, *compression);
            }
            catch (const RncError &e)
            {
                Fail(DUDI7_ERR_NOTFORMAT, e.what());
            }
            Reader decoded(indexedPixels);
            bitmapIndex = AddPreview("bitmap.png", EncodeSilverBitmap(decoded, 0, palette, layout->Width, layout->Height, layout->Stride));
            AddPreview("indices.bin", std::move(indexedPixels), bitmapIndex);
        }
        else
        {
            bitmapIndex = AddPreview("bitmap.png", EncodeSilverBitmap(*_stream, PixelsOffset, palette, layout->Width, layout->Height, layout->Stride));
        }
        const auto paletteIndex = AddPreview("palette.png", EncodeSilverBitmapPalette(palette));
        Add("chunks/header.bin", 0, PaletteOffset, reportIndex);
        Add("chunks/palette.bin", PaletteOffset, palette.size(), paletteIndex);
        Add(compression ? "chunks/pixel-stream.bin" : "chunks/pixels.bin", PixelsOffset, storedSize, bitmapIndex);
    }

    auto Extract(int64_t index, const Sink &sink) -> int32_t override
    {
        if (static_cast<size_t>(index) < _previews.size())
        {
            const auto &data = _previews[index];
            return ExtractBytes(data.data(), data.size(), sink);
        }
        return Archive::Extract(index, sink);
    }

  private:
    auto AddPreview(const char *name, std::vector<uint8_t> data, int64_t linkedPreview = 0) -> int64_t
    {
        Add(name, 0, data.size(), linkedPreview);
        _previews.push_back(std::move(data));
        return static_cast<int64_t>(_previews.size());
    }

    std::vector<std::vector<uint8_t>> _previews;
};
} // namespace

void RegisterSilverBitmap()
{
    Register<SilverBitmapArchive>("*.RAW;*.ALT", "Silver indexed bitmap (*.RAW, *.ALT)");
}
} // namespace Dud
