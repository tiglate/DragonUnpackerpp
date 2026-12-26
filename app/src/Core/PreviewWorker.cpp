// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at http://mozilla.org/MPL/2.0/.

#include "Core/PreviewWorker.h"
#include "Core/SinArchiveModels.h"
#include "Core/SinBsp.h"
#include "Core/SinMapPalette.h"
#include "Core/SinModel.h"
#include "Core/SinPath.h"
#include "Core/OofTextures.h"
#include "Core/PsdDecoder.h"
#include "Core/SinBspScene.h"
#include "Core/SinResources.h"
#include "Core/SinSprite.h"
#include "codecs/LegacyScriptText.h"
#include "codecs/Dm2Demo.h"
#include "codecs/Dm2State.h"
#include "codecs/MilesPlugin.h"

#include "Core/DdsDecoder.h"
#include "Core/OutrageGraphics.h"
#include "Core/OutrageModel.h"
#include "Core/RigModel.h"

#include <spdlog/spdlog.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <set>
#include <unordered_map>
#include <utility>

namespace Dup::Core
{
namespace
{
auto ExtensionOf(const std::string &name) -> std::string
{
    const auto dot = name.rfind('.');
    if (dot == std::string::npos)
    {
        return {};
    }
    std::string extension = name.substr(dot + 1);
    for (auto &c : extension)
    {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return extension;
}

/// Valid UTF-8 (or plain ASCII) without control characters other than tab, line feeds and escape.
auto LooksLikeText(std::span<const std::byte> bytes) -> bool
{
    if (bytes.empty())
    {
        return false;
    }
    std::size_t i = 0;
    const std::size_t checked = std::min<std::size_t>(bytes.size(), 8192);
    while (i < checked)
    {
        const auto c = static_cast<unsigned char>(bytes[i]);
        if (c < 0x80)
        {
            if (c < 0x20 && c != '\t' && c != '\n' && c != '\r' && c != 0x1b && c != '\f')
            {
                return false;
            }
            ++i;
            continue;
        }
        const std::size_t extra = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
        if (extra == 0 || (c >= 0xF8))
        {
            return false;
        }
        if (i + extra >= checked) // a character cut by the limit of the check is not an error
        {
            break;
        }
        for (std::size_t k = 1; k <= extra; ++k)
        {
            if ((static_cast<unsigned char>(bytes[i + k]) & 0xC0) != 0x80)
            {
                return false;
            }
        }
        i += extra + 1;
    }
    return true;
}

auto HexDump(std::span<const std::byte> bytes) -> std::string
{
    std::string text;
    char line[96];
    for (std::size_t offset = 0; offset < bytes.size(); offset += 16)
    {
        int length = std::snprintf(line, sizeof(line), "%08zx  ", offset);
        std::string ascii;
        for (std::size_t i = 0; i < 16; ++i)
        {
            if (offset + i < bytes.size())
            {
                const auto b = static_cast<unsigned>(bytes[offset + i]);
                length += std::snprintf(line + length, sizeof(line) - static_cast<std::size_t>(length), "%02x ", b);
                ascii += (b >= 0x20 && b < 0x7f) ? static_cast<char>(b) : '.';
            }
            else
            {
                length += std::snprintf(line + length, sizeof(line) - static_cast<std::size_t>(length), "   ");
            }
            if (i == 7)
            {
                length += std::snprintf(line + length, sizeof(line) - static_cast<std::size_t>(length), " ");
            }
        }
        text += line;
        text += " |" + ascii + "|\n";
    }
    return text;
}

auto LowerName(std::string name) -> std::string
{
    for (auto &c : name)
    {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return name;
}

/// The art archives of the game that the pictures of the Requiem models come from, kept open between previews (opening one
/// decompresses every texture of the set: half a second).
struct RigTextureCache
{
    std::string Path; // file of the open archive
    std::unique_ptr<Dudi7::IArchive> Archive;
    std::unordered_map<std::string, std::int64_t> ByName;
    std::string Source; // the model the cache was searched for
    bool Searched{false};
};

/// The picture of a Requiem model: the entry tex_NNNN.tga (NNNN is the slot of the model) of the art archive of the game,
/// found from the folder of the model: Art/D3D (colours and alpha of its own), else Art/HW, else Art/SW, in the folder
/// that holds the Models folder or one of its parents.
auto MakeRigTextureResolver(const ArchiveSource &source, RigTextureCache &cache) -> std::function<std::shared_ptr<const DecodedImage>(int)>
{
    return [&source, &cache](int slot) -> std::shared_ptr<const DecodedImage> {
        namespace fs = std::filesystem;
        std::error_code error;
        const auto lower = [](std::string text) {
            for (auto &c : text)
            {
                c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            }
            return text;
        };
        const auto child = [&](const fs::path &folder, const std::string &name) -> fs::path {
            for (const auto &item : fs::directory_iterator(folder, error))
            {
                if (lower(item.path().filename().string()) == name)
                {
                    return item.path();
                }
            }
            return {};
        };
        char wanted[32];
        std::snprintf(wanted, sizeof wanted, "tex_%04d.tga", slot);
        const auto fetch = [&]() -> std::shared_ptr<const DecodedImage> {
            const auto entry = cache.ByName.find(wanted);
            if (cache.Archive == nullptr || entry == cache.ByName.end())
            {
                return nullptr;
            }
            try
            {
                if (auto image = DecodeTga(cache.Archive->ExtractToMemory(entry->second, 16U * 1024 * 1024)))
                {
                    return std::make_shared<const DecodedImage>(std::move(*image));
                }
            }
            catch (const std::exception &)
            {
                // a texture that does not extract is a missing one
            }
            return nullptr;
        };
        const std::string sourcePath = source.GetPath().string();
        if (cache.Searched && cache.Source == sourcePath)
        {
            return fetch();
        }
        cache.Searched = true;
        cache.Source = sourcePath;
        cache.Archive.reset();
        cache.ByName.clear();
        fs::path folder = source.GetPath().parent_path();
        for (int level = 0; level < 4 && !folder.empty(); ++level, folder = folder.parent_path())
        {
            const fs::path art = child(folder, "art");
            if (art.empty())
            {
                continue;
            }
            for (const char *set : {"d3d", "hw", "sw"})
            {
                const fs::path setFolder = child(art, set);
                if (setFolder.empty())
                {
                    continue;
                }
                for (const auto &item : fs::directory_iterator(setFolder, error))
                {
                    if (lower(item.path().extension().string()) != ".dat")
                    {
                        continue;
                    }
                    try
                    {
                        auto archive = source.OpenFile(item.path());
                        if (archive == nullptr)
                        {
                            return nullptr;
                        }
                        for (std::int64_t i = 0; i < archive->GetEntryCount(); ++i)
                        {
                            cache.ByName.emplace(archive->GetEntry(i).Name, i);
                        }
                        cache.Path = item.path().string();
                        cache.Archive = std::move(archive);
                        return fetch();
                    }
                    catch (const std::exception &)
                    {
                        // not an archive of the game: another file
                    }
                }
            }
            return nullptr;
        }
        return nullptr;
    };
}

constexpr std::size_t MAX_PALETTE_ENTRY_BYTES = 65536;
/// The Descent 3 formats that are decoded for the preview (a .fnt that is not an Outrage font stays text).
auto IsOutrageExtension(const std::string &extension) -> bool
{
    return extension == "ogf" || extension == "oaf" || extension == "fnt" || extension == "oof";
}

const std::set<std::string> IMAGE_FILE_EXTENSIONS{"png", "jpg", "jpeg", "bmp", "gif", "ppm", "webp", "ico"};
const std::set<std::string> FONT_EXTENSIONS{"ttf", "otf", "ttc", "otc"};
const std::set<std::string> AUDIO_EXTENSIONS{"wav", "aif", "aiff", "mp3", "ogg", "flac", "oga", "opus"};
const std::set<std::string> TEXT_EXTENSIONS{"txt", "json", "xml", "ini", "cfg", "conf", "lua", "c", "h", "cpp", "hpp", "cs", "csv", "md", "yml", "yaml",
                                            "html", "htm", "css", "js", "py", "shader", "fnt", "obj", "mtl", "log", "bat", "sh", "toml", "def", "lst"};

auto IsStructuredExtension(std::string_view extension) -> bool
{
    return extension == "json" || extension == "xml" || extension == "yaml" || extension == "yml";
}

auto HasStructuredPrefix(std::span<const std::byte> bytes) -> bool
{
    if (bytes.empty())
        return false;
    std::string_view prefix(reinterpret_cast<const char *>(bytes.data()), bytes.size());
    if (prefix.starts_with("\xEF\xBB\xBF"))
        prefix.remove_prefix(3);
    const auto start = prefix.find_first_not_of(" \t\r\n");
    if (start == std::string_view::npos)
        return false;
    prefix.remove_prefix(start);
    return prefix.front() == '{' || prefix.front() == '[' || prefix.front() == '<' ||
           prefix.starts_with("%YAML") || prefix.starts_with("---");
}

auto HasUtf16Bom(std::span<const std::byte> bytes) -> bool
{
    if (bytes.size() < 2)
        return false;
    const auto first = static_cast<unsigned char>(bytes[0]);
    const auto second = static_cast<unsigned char>(bytes[1]);
    return (first == 0xff && second == 0xfe) || (first == 0xfe && second == 0xff);
}

auto DecodeLegacyScript(std::span<const std::byte> bytes) -> std::optional<std::string>
{
    if (bytes.empty() || !std::ranges::all_of(Dud::WithoutDosEnd(bytes), [](std::byte byte) {
            return Dud::IsLegacyScriptTextByte(std::to_integer<std::uint8_t>(byte));
        }))
        return std::nullopt;

    // Windows-1252 localization files, including the punctuation range that
    // differs from ISO-8859-1. Convert to UTF-8 for the structured text viewer.
    constexpr std::uint16_t windows[] = {0x20ac, 0x81, 0x201a, 0x192, 0x201e, 0x2026, 0x2020, 0x2021,
        0x2c6, 0x2030, 0x160, 0x2039, 0x152, 0x8d, 0x17d, 0x8f, 0x90, 0x2018, 0x2019, 0x201c,
        0x201d, 0x2022, 0x2013, 0x2014, 0x2dc, 0x2122, 0x161, 0x203a, 0x153, 0x9d, 0x17e, 0x178};
    std::string text;
    for (const auto byte : Dud::WithoutDosEnd(bytes))
    {
        const unsigned value = std::to_integer<unsigned>(byte);
        const unsigned code = value >= 128 && value < 160 ? windows[value - 128] : value;
        if (code < 128)
            text += static_cast<char>(code);
        else if (code < 2048)
        {
            text += static_cast<char>(0xc0 | (code >> 6));
            text += static_cast<char>(0x80 | (code & 63));
        }
        else
        {
            text += static_cast<char>(0xe0 | (code >> 12));
            text += static_cast<char>(0x80 | ((code >> 6) & 63));
            text += static_cast<char>(0x80 | (code & 63));
        }
    }
    return text;
}
} // namespace

auto PreviewWorker::Prepare(const std::string &fileName, const std::string &formatId, std::span<const std::byte> bytes, std::int64_t entrySize,
                            const EntryContext &context) -> PreviewResult
{
    PreviewResult result;
    result.EntrySize = entrySize;
    result.Extension = ExtensionOf(fileName);
    const std::string &extension = result.Extension;
    const bool truncated = static_cast<std::int64_t>(bytes.size()) < entrySize;

    const auto setReport = [&](std::string report) {
        result.ResourceName = fileName.substr(0, fileName.find_last_of('.'));
        result.ResourceReport = std::move(report);
    };
    if (extension == "spr" && IsSinSprite(bytes) && !truncated)
    {
        if (auto sprite = DecodeSinSprite(bytes, context.Textures, fileName))
        {
            setReport(std::move(sprite->Report));
            if (sprite->Image.Width != 0)
            {
                result.Kind = PreviewKind::IMAGE;
                result.Image = std::move(sprite->Image);
            }
            else
            {
                result.Kind = PreviewKind::TEXT;
                result.Text = result.ResourceReport;
                result.Extension = "json";
            }
            if (!sprite->MissingImages.empty())
                result.Message = std::to_string(sprite->MissingImages.size()) + " referenced sprite images unavailable";
            return result;
        }
    }
    if (extension == "bsp" && IsSinBsp(bytes))
    {
        if (!truncated)
        {
            if (auto bsp = DecodeSinBsp(bytes))
            {
                if (auto scene = DecodeSinBspScene(bytes, context.Textures))
                {
                    result.Kind = PreviewKind::RIG;
                    result.Rig = scene->Rig;
                    if (scene->FoundTextures < scene->TextureCount)
                        result.Message = std::to_string(scene->FoundTextures) + " of " + std::to_string(scene->TextureCount) + " textures found";
                    result.Map = std::make_shared<const SinBspScene>(std::move(*scene));
                }
                else
                {
                    result.Kind = PreviewKind::MESH;
                    result.Geometry = std::make_shared<const Mesh>(std::move(bsp->Geometry));
                }
                result.ModelName = fileName.substr(0, fileName.find_last_of('.'));
                result.MapEntities = std::move(bsp->Entities);
                setReport(std::move(bsp->Report));
                return result;
            }
        }
        result.Message = truncated ? "the map exceeds the preview size limit" : "invalid SiN map data";
    }
    else if (extension == "pal" && IsSinMapPalette(bytes, entrySize))
    {
        if (auto palette = DecodeSinMapPalette(bytes))
        {
            result.Kind = PreviewKind::IMAGE;
            result.Image = std::move(palette->Swatches);
            setReport(std::move(palette->Report));
            return result;
        }
    }
    else if (extension == "pth" && entrySize >= 0 && IsSinPath(bytes, static_cast<std::uint64_t>(entrySize)))
    {
        if (!truncated)
        {
            if (auto path = DecodeSinPath(bytes))
            {
                setReport(std::move(path->Report));
                if (path->Image.Width != 0)
                {
                    result.Kind = PreviewKind::IMAGE;
                    result.Image = std::move(path->Image);
                }
                else
                {
                    result.Kind = PreviewKind::TEXT;
                    result.Text = result.ResourceReport;
                    result.Extension = "json";
                }
                return result;
            }
        }
        result.Message = truncated ? "the path file exceeds the preview size limit" : "invalid SiN path data";
    }

    if (extension == "psd" && !truncated)
    {
        if (auto psd = DecodePsd(bytes))
        {
            result.Kind = PreviewKind::IMAGE;
            result.Image = std::move(psd->Composite);
            setReport(std::move(psd->Report));
            return result;
        }
        result.Message = "unsupported or damaged PSD file (8-bit RGB is supported)";
    }

    const TextureEntry texture{formatId, fileName, context.DataX, context.DataY};
    if (extension == "swl" && !truncated)
    {
        if (auto wall = DecodeSinWallTexture(bytes))
        {
            result.Kind = PreviewKind::IMAGE;
            result.Image = std::move(wall->Levels.front());
            setReport(std::move(wall->Report));
            return result;
        }
    }
    if (IsTextureEntry(texture))
    {
        if (NeedsPalette(texture) && context.Palette == nullptr)
        {
            result.Message = "this picture needs a palette: choose one in the options (the archive has no PALETTE.DAT or PALETTE.LMP)";
        }
        else if (auto image = DecodeTexture(texture, bytes, context.Palette))
        {
            result.Kind = PreviewKind::IMAGE;
            result.Image = std::move(*image);
            return result;
        }
        else
        {
            result.Message = truncated ? "the image is too large to preview" : "cannot decode this texture";
        }
    }
    else if (extension == "tga" || extension == "med")
    {
        if (auto image = DecodeTga(bytes, context.Palette))
        {
            result.Kind = PreviewKind::IMAGE;
            result.Image = std::move(*image);
            return result;
        }
        result.Message = truncated ? "the image is too large to preview" : "cannot decode this TGA file";
    }
    else if (extension == "dds")
    {
        auto dds = DecodeDds(bytes);
        if (dds.Image)
        {
            result.Kind = PreviewKind::IMAGE;
            result.Image = std::move(*dds.Image);
            // the rows of the DDS files made from Unity textures are stored bottom first
            if (formatId.rfind("Unity", 0) == 0)
            {
                FlipRows(result.Image);
            }
            return result;
        }
        result.Message = truncated ? "the image is too large to preview" : dds.Message;
    }
    else if ((extension == "ogf" || extension == "oaf" || (extension == "fnt" && IsFnt(bytes))) && !truncated)
    {
        std::string why;
        std::optional<DecodedImage> image;
        if (extension == "ogf")
        {
            if (auto ogf = DecodeOgf(bytes, &why))
            {
                image = std::move(ogf->Levels.front());
                result.Message = ogf->Levels.size() > 1 ? std::to_string(ogf->Levels.size()) + " mip levels, the largest is shown" : "";
            }
            else
            {
                image = DecodeTga(bytes, context.Palette); // the loader also reads plain TGA (types 2 and 10) in .ogf files
            }
        }
        else if (extension == "oaf")
        {
            if (auto oaf = DecodeOaf(bytes, &why))
            {
                image = MakeFrameSheet(*oaf);
                result.Message = std::to_string(oaf->Frames.size()) + " frames";
            }
        }
        else if (auto font = DecodeFnt(bytes, &why))
        {
            image = MakeGlyphSheet(*font);
            result.Message = font->Name + ", characters " + std::to_string(font->FirstChar) + " to " + std::to_string(font->LastChar);
        }
        if (image)
        {
            result.Kind = PreviewKind::IMAGE;
            result.Image = std::move(*image);
            return result;
        }
        result.Message = why.empty() ? "cannot decode this file" : why;
    }
    else if (extension == "oof" && !truncated)
    {
        std::string why;
        if (auto parsed = ParseOof(bytes, &why))
        {
            auto model = std::make_shared<const OofModel>(std::move(*parsed));
            auto scene = MakeOofScene(model, context.Textures);
            result.Message = DescribeOof(*model);
            bool effects = false;
            for (const auto &properties : scene->Properties)
            {
                effects = effects || properties.Facing || properties.Glow || properties.Thruster;
            }
            if (scene->Triangles == 0 && !effects)
            {
                result.Message = "nothing in this model is drawn as ordinary polygons (effects and helpers only)";
            }
            else
            {
                if (!model->Textures.empty() && context.Textures)
                {
                    result.Message += "; " + std::to_string(scene->ResolvedTextures) + " of " + std::to_string(model->Textures.size()) + " textures found";
                }
                result.Kind = PreviewKind::MODEL;
                result.Scene = std::move(scene);
                result.ModelName = fileName.substr(0, fileName.find_last_of('.'));
                return result;
            }
        }
        else
        {
            result.Message = why;
        }
    }
    else if (extension == "gltf" && !truncated)
    {
        if (auto rig = ParseRigGltf(std::string_view(reinterpret_cast<const char *>(bytes.data()), bytes.size())))
        {
            auto scene = std::make_shared<const RigScene>(std::move(*rig));
            if (context.RigTexture)
            {
                // one picture per part (a level has one per texture), each slot fetched once
                std::unordered_map<int, std::shared_ptr<const DecodedImage>> bySlot;
                std::vector<int> missing;
                for (const auto &part : scene->Parts)
                {
                    std::shared_ptr<const DecodedImage> picture;
                    if (part.ArtSlot >= 0)
                    {
                        if (const auto known = bySlot.find(part.ArtSlot); known != bySlot.end())
                        {
                            picture = known->second;
                        }
                        else
                        {
                            picture = context.RigTexture(part.ArtSlot);
                            bySlot.emplace(part.ArtSlot, picture);
                            if (picture == nullptr)
                            {
                                missing.push_back(part.ArtSlot);
                            }
                        }
                    }
                    result.RigTextures.push_back(std::move(picture));
                }
                if (missing.size() == 1)
                {
                    result.Message = "texture " + std::to_string(missing.front()) + " of the art archive not found (it is looked for in the Art folder of the game)";
                }
                else if (!missing.empty())
                {
                    result.Message = std::to_string(missing.size()) + " textures of the art archive not found (they are looked for in the Art folder of the game)";
                }
            }
            result.Kind = PreviewKind::RIG;
            result.Rig = std::move(scene);
            result.ModelName = fileName.substr(0, fileName.find_last_of('.'));
            result.ModelDocument.assign(reinterpret_cast<const char *>(bytes.data()), bytes.size());
            return result;
        }
        result.Message = "Unsupported glTF model";
    }
    else if (extension == "obj" && !truncated)
    {
        if (auto mesh = ParseObj(std::string_view(reinterpret_cast<const char *>(bytes.data()), bytes.size())))
        {
            result.Kind = PreviewKind::MESH;
            result.Geometry = std::make_shared<const Mesh>(std::move(*mesh));
            result.ModelName = fileName.substr(0, fileName.find_last_of('.'));
            result.ModelDocument.assign(reinterpret_cast<const char *>(bytes.data()), bytes.size());
            return result;
        }
        // not a usable mesh: shown as text below
        if (!bytes.empty() && LooksLikeText(bytes))
        {
            result.Kind = PreviewKind::TEXT;
            result.Text.assign(reinterpret_cast<const char *>(bytes.data()), bytes.size());
            result.Message = "no triangles in this OBJ file";
            return result;
        }
    }
    else if (IMAGE_FILE_EXTENSIONS.contains(extension) && !truncated)
    {
        result.Kind = PreviewKind::IMAGE_FILE;
        result.Bytes.assign(bytes.begin(), bytes.end());
        return result;
    }
    else if (FONT_EXTENSIONS.contains(extension) && !bytes.empty())
    {
        if (!truncated && bytes.size() <= MAX_FONT_BYTES)
        {
            result.Kind = PreviewKind::FONT;
            result.Bytes.assign(bytes.begin(), bytes.end());
            return result;
        }
        result.Message = "the font is too large to preview";
    }
    else if ((AUDIO_EXTENSIONS.contains(extension) || extension == "ogv") && !truncated)
    {
        result.Kind = extension == "ogv" ? PreviewKind::VIDEO : PreviewKind::AUDIO;
        if (extension == "wav" && bytes.size() >= 12 && std::memcmp(bytes.data(), "FORM", 4) == 0 &&
            (std::memcmp(bytes.data() + 8, "AIFF", 4) == 0 || std::memcmp(bytes.data() + 8, "AIFC", 4) == 0))
            result.Extension = "aiff";
        result.Bytes.assign(bytes.begin(), bytes.end());
        return result;
    }
    else if (extension == "dm2" && entrySize >= 0)
    {
        const auto size = static_cast<std::uint64_t>(entrySize);
        const auto state = Dud::ProbeDm2(bytes, size) == 4 ? Dud::DecodeSinDemo(bytes).Summary : std::string();
        if (auto report = Dud::DescribeDm2(bytes, size, state))
        {
            result.Kind = PreviewKind::TEXT;
            result.Text = std::move(*report);
            result.Extension = "json";
            result.DemoName = fileName.substr(0, fileName.size() - 4);
            if (truncated)
                result.Message = "the report covers the part of the recording loaded for preview";
            return result;
        }
    }
    else if (Dud::IsMilesPluginExtension(extension))
    {
        if (!truncated)
        {
            if (auto report = Dud::DescribeMilesPlugin(bytes))
            {
                setReport(std::move(*report));
                result.Kind = PreviewKind::TEXT;
                result.Text = result.ResourceReport;
                result.Extension = "json";
                return result;
            }
        }
        else
        {
            result.Message = "the plugin exceeds the preview size limit";
        }
    }
    else if (LooksLikeText(bytes) || (IsStructuredExtension(extension) && HasUtf16Bom(bytes)))
    {
        result.Kind = PreviewKind::TEXT;
        result.Text.assign(reinterpret_cast<const char *>(bytes.data()), bytes.size()); // already limited by the reader
        result.TextTruncated = truncated;
        if (truncated)
        {
            result.Message = "only the beginning is shown";
        }
        return result;
    }
    else if (Dud::IsLegacyScriptExtension(extension))
    {
        if (auto text = DecodeLegacyScript(bytes))
        {
            result.Kind = PreviewKind::TEXT;
            result.Text = std::move(*text);
            result.TextTruncated = truncated;
            result.Message = truncated ? "Windows-1252 text (only the beginning is shown)" : "Windows-1252 text";
            return result;
        }
    }

    if (bytes.empty())
    {
        result.Kind = PreviewKind::NONE;
        result.Message = "empty";
        return result;
    }
    // anything else: a hex dump of the beginning
    result.Kind = PreviewKind::HEX;
    result.Text = HexDump(bytes.first(std::min(bytes.size(), HEX_BYTES)));
    if (!result.Message.empty())
    {
        result.Message += "; ";
    }
    result.Message += "hex dump of the first " + std::to_string(std::min(bytes.size(), HEX_BYTES)) + " bytes";
    return result;
}

PreviewWorker::PreviewWorker(ResultCallback callback) : _callback(std::move(callback))
{
    _thread = std::jthread([this](const std::stop_token &stop) { Run(stop); });
}

PreviewWorker::~PreviewWorker()
{
    _thread.request_stop();
    _condition.notify_all();
}

void PreviewWorker::SetFallbackPalette(std::optional<PaletteRgb> palette)
{
    const std::scoped_lock lock(_paletteMutex);
    _fallbackPalette = std::move(palette);
}

void PreviewWorker::SetLimits(std::size_t imageBytes, std::size_t textBytes)
{
    _imageLimit = imageBytes;
    _textLimit = textBytes;
}

void PreviewWorker::Submit(PreviewRequest request)
{
    {
        const std::scoped_lock lock(_mutex);
        _pending = std::move(request);
    }
    _condition.notify_one();
}

void PreviewWorker::Run(const std::stop_token &stop)
{
    std::unique_ptr<Dudi7::IArchive> archive;
    const ArchiveSource *archiveSource = nullptr;
    PaletteLookup palettes;
    ArchiveNames names;
    RigTextureCache rigTextures;
    std::unique_ptr<SinArchiveModels> sinModels;
    OofTextureResolver sinImages; // of the archive: dropped before it
    while (true)
    {
        PreviewRequest request;
        {
            std::unique_lock lock(_mutex);
            _condition.wait(lock, stop, [this] { return _pending.has_value(); });
            if (stop.stop_requested())
            {
                return;
            }
            request = std::move(*_pending);
            _pending.reset();
        }
        PreviewResult result;
        try
        {
            if (archive == nullptr || archiveSource != request.Source.get())
            {
                sinModels.reset();
                sinImages = nullptr;
                archive.reset();
                archive = request.Source->Open();
                archiveSource = request.Source.get();
                palettes.Reset();
                names.Built = false;
                names.ByName.clear();
            }
            const auto info = archive->GetEntry(request.Entry);
            // Silver binary sections refer to their decoded previews by one-based index.
            const bool silverPreview = request.FormatId == "SILVERSCT" || request.FormatId == "SILVERANM" ||
                                       request.FormatId == "SILVERS3D" || request.FormatId == "SILVERGBL" ||
                                       request.FormatId == "SILVERPAK" || request.FormatId == "SILVERSPR" ||
                                       request.FormatId == "SILVERENG" || request.FormatId == "SILVERSMG" ||
                                       request.FormatId == "SILVERBITMAP" || request.FormatId == "SHELLLINK";
            const bool decoded = silverPreview && ExtensionOf(request.FileName) == "bin" &&
                                 info.DataX > 0 && info.DataX <= archive->GetEntryCount();
            const auto previewIndex = decoded ? info.DataX - 1 : request.Entry;
            const auto previewInfo = decoded ? archive->GetEntry(previewIndex) : info;
            const auto &previewName = decoded ? previewInfo.Name : request.FileName;
            const std::string extension = ExtensionOf(previewName);
            const bool sinModel = IsSinModelEntry(previewName);
            const auto mediaPath = request.FormatId == "OGGMEDIA" && request.Entry == 0 && info.DataX != 0
                                       ? request.Source->GetPath() : std::filesystem::path();
            const bool text = TEXT_EXTENSIONS.contains(extension) || Dud::IsLegacyScriptExtension(extension) || request.FormatId == "PLAINTEXT";
            std::size_t limit = text ? _textLimit.load() : HEX_BYTES;
            if (extension == "tga" || extension == "med" || extension == "dds" || extension == "obj" || extension == "gltf" || sinModel || IsOutrageExtension(extension) || IMAGE_FILE_EXTENSIONS.contains(extension) || HasTextureExtension(request.FileName))
            {
                limit = _imageLimit.load();
            }
            else if (AUDIO_EXTENSIONS.contains(extension) || extension == "ogv")
            {
                limit = MAX_AUDIO_BYTES;
            }
            else if (extension == "dm2")
            {
                limit = Dud::Dm2ReportBytes;
            }
            else if (Dud::IsMilesPluginExtension(extension))
            {
                limit = Dud::MilesPluginMaxBytes;
            }
            else if (extension == "bsp" || extension == "pth" || extension == "spr" || extension == "psd")
            {
                limit = _imageLimit.load();
            }
            else if (extension == "pal" && previewInfo.Size == static_cast<std::int64_t>(SinMapPaletteSize))
            {
                limit = SinMapPaletteSize;
            }
            else if (FONT_EXTENSIONS.contains(extension))
            {
                limit = previewInfo.Size > static_cast<std::int64_t>(MAX_FONT_BYTES) ? HEX_BYTES : MAX_FONT_BYTES;
            }
            if (!mediaPath.empty())
                limit = FILE_TYPE_HEAD_BYTES;
            // read at most `limit` bytes: a sink that says no ends the extraction early
            std::vector<std::byte> bytes;
            archive->Extract(previewIndex, [&](std::span<const std::byte> piece) {
                const std::size_t room = limit > bytes.size() ? limit - bytes.size() : 0;
                const auto count = std::min(room, piece.size());
                bytes.insert(bytes.end(), piece.begin(), piece.begin() + static_cast<std::ptrdiff_t>(count));
                if (!text && limit == HEX_BYTES && HasStructuredPrefix(bytes) && LooksLikeText(bytes))
                {
                    limit = std::max(limit, _textLimit.load());
                    const auto rest = std::min(limit - bytes.size(), piece.size() - count);
                    const auto next = piece.begin() + static_cast<std::ptrdiff_t>(count);
                    bytes.insert(bytes.end(), next, next + static_cast<std::ptrdiff_t>(rest));
                }
                return bytes.size() < limit;
            });
            EntryContext context{info.DataX, info.DataY, nullptr};
            if (IsTextureEntry({request.FormatId, request.FileName, info.DataX, info.DataY}) && NeedsPalette({request.FormatId, request.FileName, info.DataX, info.DataY}))
            {
                std::optional<PaletteRgb> fallback;
                {
                    const std::scoped_lock lock(_paletteMutex);
                    fallback = _fallbackPalette;
                }
                context.Palette = palettes.Get(*archive, fallback);
            }
            // the palette the user chose for the colour mapped pictures (an entry of this archive)
            std::optional<PaletteRgb> chosen;
            if (request.PaletteEntry >= 0 && extension == "tga")
            {
                try
                {
                    std::vector<std::byte> paletteBytes;
                    archive->Extract(request.PaletteEntry, [&](std::span<const std::byte> piece) {
                        paletteBytes.insert(paletteBytes.end(), piece.begin(), piece.end());
                        return paletteBytes.size() < MAX_PALETTE_ENTRY_BYTES;
                    });
                    chosen = ParsePalette(paletteBytes);
                }
                catch (const std::exception &error)
                {
                    spdlog::warn("cannot read the palette entry {}: {}", request.PaletteEntry, error.what());
                }
                if (chosen && context.Palette == nullptr)
                {
                    context.Palette = &*chosen;
                }
            }
            if (extension == "oof")
            {
                context.Textures = MakeTextureResolver(*archive, names);
            }
            else if ((extension == "spr" && IsSinSprite(bytes)) || (extension == "bsp" && IsSinBsp(bytes)))
            {
                if (!sinImages)
                    sinImages = MakeSinImageResolver(*archive, request.Source.get());
                context.Textures = sinImages;
            }
            else if (extension == "gltf")
            {
                context.RigTexture = MakeRigTextureResolver(*request.Source, rigTextures);
            }
            if (!mediaPath.empty())
            {
                result.Kind = info.DataX == 1 ? PreviewKind::VIDEO : PreviewKind::AUDIO;
                result.Extension = extension;
                result.EntrySize = info.Size;
                result.MediaPath = mediaPath;
            }
            else
                result = Prepare(previewName, request.FormatId, bytes, previewInfo.Size, context);
            if (sinModel && bytes.size() >= 4 &&
                std::memcmp(bytes.data(), extension == "sam" ? "SAM " : "SBM ", 4) == 0)
            {
                if (!sinModels)
                    sinModels = std::make_unique<SinArchiveModels>(*archive, request.Source.get());
                if (auto scene = sinModels->Load(previewIndex, _imageLimit.load()))
                {
                    result.Kind = PreviewKind::RIG;
                    result.ModelName = previewName.substr(0, previewName.size() - 4);
                    result.RigTextures.push_back(scene->Parts.front().Texture);
                    result.Rig = std::make_shared<RigScene>(std::move(*scene));
                    result.Text.clear();
                    result.Message.clear();
                }
                else
                {
                    result.Message = "A compatible SiN model and animation are needed for the preview.";
                    if (auto report = DescribeSinModelPart(bytes); !report.empty())
                    {
                        result.Kind = PreviewKind::TEXT;
                        result.Extension = "json";
                        result.Text = report;
                        result.ResourceName = previewName.substr(0, previewName.size() - 4);
                        result.ResourceReport = std::move(report);
                    }
                }
            }
            if (decoded)
            {
                result.EntrySize = info.Size;
                result.Extension = "bin";
            }
            else
            {
                const auto headLimit = Dud::IsMilesPluginExtension(extension) ? Dud::MilesPluginMaxBytes : FILE_TYPE_HEAD_BYTES;
                result.Detected = IdentifyFile(std::span<const std::byte>(bytes).first(std::min(bytes.size(), headLimit)),
                                               bytes.size() < headLimit ? static_cast<std::int64_t>(bytes.size()) : info.Size, request.FileName);
            }
        }
        catch (const std::exception &error)
        {
            result.Kind = PreviewKind::ERROR_MESSAGE;
            result.Message = error.what();
            sinModels.reset();
            sinImages = nullptr;
            archive.reset();
        }
        result.Generation = request.Generation;
        try
        {
            _callback(std::move(result));
        }
        catch (const std::exception &error)
        {
            spdlog::error("preview callback failed: {}", error.what());
        }
    }
}
} // namespace Dup::Core
