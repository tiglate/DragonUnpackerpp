// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at http://mozilla.org/MPL/2.0/.

#include "SilverLevel.h"
#include "SilverBitmap.h"

#include "Archive.h"
#include "codecs/GltfWriter.h"
#include "codecs/PngWriter.h"

#include <algorithm>
#include <bit>
#include <cmath>

namespace Dud
{
namespace
{
using Section = SilverLevel::Section;

void Require(bool condition)
{
    if (!condition)
        throw Error(DUDI7_ERR_NOTFORMAT, "Invalid Silver level layout");
}

struct Block
{
    int64_t Offset;
    int64_t Size;
    auto End() const -> int64_t { return Offset + Size; }
};

auto LengthPrefixed(Reader &file, int64_t end) -> Block
{
    Require(end - file.Pos() >= 4);
    const int64_t size = file.U32();
    const auto offset = file.Pos();
    Require(size <= end - offset);
    file.Skip(size);
    return {offset, size};
}

auto ReadFloat(Reader &file) -> float
{
    const float value = std::bit_cast<float>(file.U32());
    Require(std::isfinite(value));
    return value;
}

auto ReadOcclusion(Reader &file, Block block, uint32_t width, uint32_t height, std::string &report) -> std::vector<uint8_t>
{
    // 0x4f9270 relocates the tile table into depth lists, then fixes each list's mask references.
    Require(block.Size >= 32);
    file.Seek(block.Offset);
    const auto columns = file.U32();
    const auto rows = file.U32();
    const auto tileSize = file.U32();
    Require(tileSize == 32 && columns == (width + 31) / 32 && rows == (height + 31) / 32);
    file.Skip(16);
    const int64_t extra = file.U32();
    Require(extra * 20 <= block.End() - file.Pos());
    file.Skip(extra * 20);
    const auto table = LengthPrefixed(file, block.End());
    const auto lists = LengthPrefixed(file, block.End());
    const auto masks = LengthPrefixed(file, block.End());
    Require(table.Size >= 4LL * columns * rows && table.Size % 4 == 0 && file.Pos() == block.End());

    std::vector<uint8_t> rgb(static_cast<size_t>(width) * height * 3);
    std::vector<bool> decodedMasks(static_cast<size_t>(masks.Size));
    uint64_t layers = 0;
    for (int64_t tile = 0; tile < table.Size / 4; ++tile)
    {
        file.Seek(table.Offset + tile * 4LL);
        const int64_t offset = file.U32();
        Require(offset <= lists.Size - 4);
        file.Seek(lists.Offset + offset);
        const uint32_t count = file.U32();
        Require(count <= (lists.End() - file.Pos()) / 8);
        layers += count;
        Require(layers <= static_cast<uint64_t>(lists.Size / 8));
        for (uint32_t layer = 0; layer < count; ++layer)
        {
            file.Seek(lists.Offset + offset + 8 + layer * 8LL);
            const int64_t mask = file.U32();
            Require(mask <= masks.Size - 4);
            if (decodedMasks[mask])
                continue;
            decodedMasks[mask] = true;
            file.Seek(masks.Offset + mask);
            const int x = std::bit_cast<int16_t>(file.U16());
            const int y = std::bit_cast<int16_t>(file.U16());
            // 0x4d9310 copies the foreground for negative runs and skips positive runs.
            for (int row = 0; row < 32; ++row)
            {
                for (int col = 0; col < 32;)
                {
                    Require(file.Pos() < masks.End());
                    const int run = std::bit_cast<int8_t>(file.U8());
                    const int length = std::abs(run);
                    Require(length != 0 && length <= 32 - col);
                    if (run < 0 && y + row >= 0 && y + row < static_cast<int>(height))
                    {
                        const int left = std::max(0, x + col);
                        const int right = std::min(static_cast<int>(width), x + col + length);
                        if (left < right)
                        {
                            const auto pixel = static_cast<size_t>(y + row) * width + left;
                            std::fill_n(rgb.data() + pixel * 3, (right - left) * 3, uint8_t{255});
                        }
                    }
                    col += length;
                }
            }
        }
    }
    report += "\nOcclusion grid\t" + std::to_string(columns) + " x " + std::to_string(rows) +
              " tiles\nAdditional occlusion regions\t" + std::to_string(extra) +
              "\nForeground layers\t" + std::to_string(layers) + '\n';
    return EncodePng(rgb, width, height);
}

auto ReadGeometry(Reader &file, Block block, std::string &report) -> std::string
{
    // 0x472dd0 fixes the navigation polygons and world point tables in place.
    Require(block.Size >= 0x46c);
    file.Seek(block.Offset);
    std::array<float, 6> bounds;
    for (auto &bound : bounds)
        bound = ReadFloat(file);
    file.Seek(block.Offset + 0x18);
    const int64_t groups = file.U32();
    file.Skip(4);
    const int64_t faces = file.U32();
    file.Seek(block.Offset + 0x430);
    const int64_t vertices = file.U32();
    file.Seek(block.Offset + 0x450);
    const int64_t auxiliary = file.U32();
    file.Seek(block.Offset + 0x468);
    const int64_t groupIndices = file.U32();
    const auto align = [](int64_t size) { return (size + 3) & ~int64_t{3}; };
    const auto indexHeader = block.Offset + align(align(0x46c + 2 * groupIndices) + 8 * groups + 2 * auxiliary);
    Require(indexHeader <= block.End() - 4);
    file.Seek(indexHeader);
    const int64_t indices = file.U32();
    const auto indexStart = file.Pos();
    const auto planeHeader = indexStart + align(2 * indices);
    Require(planeHeader <= block.End() - 4);
    file.Seek(planeHeader);
    const int64_t planes = file.U32();
    const auto faceStart = file.Pos() + 4 * planes;
    const auto edgeHeader = faceStart + 48 * faces;
    Require(edgeHeader <= block.End() - 4);
    file.Seek(edgeHeader);
    const int64_t edgePlanes = file.U32();
    const auto vertexStart = file.Pos() + 12 * edgePlanes;
    Require(vertexStart <= block.End() && vertices <= (block.End() - vertexStart) / 12);

    report += "\nNavigation vertices\t" + std::to_string(vertices) +
              "\nNavigation polygons\t" + std::to_string(faces) + '\n';
    if (faces == 0)
        return {};

    std::vector<std::array<float, 3>> positions(static_cast<size_t>(vertices));
    file.Seek(vertexStart);
    for (auto &position : positions)
        for (auto &component : position)
            component = ReadFloat(file);

    std::string obj = "# Silver level navigation geometry\n";
    std::string polygons;
    std::vector<uint32_t> remap(static_cast<size_t>(vertices));
    std::vector<uint16_t> corners;
    uint32_t used = 0;
    int64_t boundaries = 0;
    int64_t next = 0;
    for (int64_t face = 0; face < faces; ++face)
    {
        file.Seek(faceStart + face * 48 + 37);
        const auto flags = file.U8();
        file.Seek(faceStart + face * 48 + 44);
        const auto count = file.U16();
        Require(count >= 3 && count <= indices - next);
        file.Seek(indexStart + next * 2);
        corners.resize(count);
        for (auto &vertex : corners)
        {
            vertex = file.U16();
            Require(vertex < vertices);
        }
        next += count;

        // The shipped files enclose the level with flagged faces 12 units inside the recorded bounds.
        bool boundary = false;
        if ((flags & 0x11) == 0x11)
        {
            for (size_t side = 0; side < bounds.size() && !boundary; ++side)
            {
                const float plane = bounds[side] + (side % 2 == 0 ? 12.F : -12.F);
                boundary = std::ranges::all_of(corners, [&](uint16_t vertex) {
                    return std::abs(positions[vertex][side / 2] - plane) < 0.01F;
                });
            }
        }
        if (boundary)
        {
            ++boundaries;
            continue;
        }

        polygons += 'f';
        for (auto vertex : corners)
        {
            auto &index = remap[vertex];
            if (index == 0)
            {
                index = ++used;
                obj += 'v';
                for (float component : positions[vertex])
                    obj += ' ' + GltfWriter::Num(component);
                obj += '\n';
            }
            polygons += ' ' + std::to_string(index);
        }
        polygons += '\n';
    }
    Require(next == indices);
    report += "World boundary polygons omitted from OBJ\t" + std::to_string(boundaries) + '\n';
    return polygons.empty() ? std::string{} : obj + polygons;
}
} // namespace

auto ReadSilverLevel(Reader &file) -> SilverLevel
{
    file.Seek(0);
    std::array<Block, 7> blocks;
    for (auto &block : blocks)
        block = LengthPrefixed(file, file.Size());
    // 0x4ff710 loads the bitmap descriptor, RGB palette and indexed bitmap before the world sections.
    Require(file.Pos() == file.Size() && blocks[0].Size == 44 && blocks[1].Size == 768 &&
            blocks[5].Size == 112 && blocks[6].Size == 64 * 64 * 64);
    file.Seek(blocks[0].Offset + 4);
    const auto width = file.U32();
    const auto height = file.U32();
    const auto bytesPerPixel = file.U32();
    const auto imageBytes = file.U32();
    const auto stride = file.U32();
    Require(width > 0 && height > 0 && stride >= width && bytesPerPixel == 1 &&
            static_cast<uint64_t>(stride) * height == imageBytes && imageBytes == blocks[2].Size);

    SilverLevel level;
    const auto add = [&level](const char *name, std::vector<uint8_t> bytes) -> int64_t {
        level.Previews.emplace_back(name, std::move(bytes));
        return static_cast<int64_t>(level.Previews.size());
    };
    const auto text = [&add](const char *name, const std::string &value) {
        return add(name, {value.begin(), value.end()});
    };
    SilverBitmapPalette palette;
    file.Seek(blocks[1].Offset);
    file.ReadBuffer(palette.data(), palette.size());
    std::string report = "Silver level package\n\nBackground\t" + std::to_string(width) + " x " + std::to_string(height) +
                         " pixels\nRow stride\t" + std::to_string(stride) + " bytes\nPalette entries\t256\n";
    const auto background = add("background.png", EncodeSilverBitmap(file, blocks[2].Offset, palette, width, height, stride));
    const auto palettePreview = add("palette.png", EncodeSilverBitmapPalette(palette));
    const auto occlusion = add("occlusion.png", ReadOcclusion(file, blocks[3], width, height, report));
    const auto obj = ReadGeometry(file, blocks[4], report);
    const auto geometry = obj.empty() ? 0 : text("navigation.obj", obj);

    std::string camera = "Silver level camera\n\n";
    file.Seek(blocks[5].Offset);
    constexpr std::array labels{"Lens", "Eye X", "Eye Y", "Eye Z", "Target X", "Target Y", "Target Z", "Roll",
                                "Parameter 8", "Parameter 9", "Projection divisor"};
    for (const auto *label : labels)
        camera += std::string(label) + '\t' + GltfWriter::Num(ReadFloat(file)) + '\n';
    const auto cameraPreview = text("camera.txt", camera);

    // 0x4f1b80 addresses a 64^3 RGB cube of palette indices. Lay the red slices out as 8 by 8 tiles.
    std::vector<uint8_t> lookup(512 * 512 * 3);
    file.Seek(blocks[6].Offset);
    for (unsigned red = 0; red < 64; ++red)
        for (unsigned green = 0; green < 64; ++green)
            for (unsigned blue = 0; blue < 64; ++blue)
            {
                const auto x = (red % 8) * 64 + blue;
                const auto y = (red / 8) * 64 + green;
                std::copy_n(palette.data() + 3 * file.U8(), 3, lookup.data() + 3 * (y * 512 + x));
            }
    const auto lookupPreview = add("color-lookup.png", EncodePng(lookup, 512, 512));

    constexpr std::array names{"bitmap-header", "palette", "background-indices", "occlusion", "geometry", "camera", "color-lookup"};
    const std::array<int64_t, 7> views{0, palettePreview, background, occlusion, geometry, cameraPreview, lookupPreview};
    report += "\nSection\tPayload offset\tPayload size\n";
    for (size_t i = 0; i < names.size(); ++i)
    {
        const auto &block = blocks[i];
        report += std::string(names[i]) + '\t' + std::to_string(block.Offset) + '\t' + std::to_string(block.Size) + '\n';
        level.Sections[i] = {names[i], block.Offset - 4, block.Size + 4, views[i]};
    }
    report += "\nOffsets are in the unpacked level. Chunk exports include their four-byte length prefixes.\n"
              "The OBJ uses Silver's world coordinates.\n"
              "White pixels in occlusion.png mark the combined coverage of all foreground masks.\n"
              "The color lookup image tiles the red slices from left to right and top to bottom. Green varies down each tile and blue varies across it.\n";
    const auto summary = text("level.txt", report);
    level.Sections[0].Preview = summary;
    if (geometry == 0)
        level.Sections[4].Preview = summary;
    return level;
}
} // namespace Dud
