// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at http://mozilla.org/MPL/2.0/.

#include "Core/SinSprite.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstring>
#include <locale>
#include <sstream>

namespace Dup::Core
{
namespace
{
constexpr std::size_t MaxDescriptorBytes = 64 * 1024;
constexpr std::size_t MaxFrames = 32;
constexpr std::uint64_t MaxSheetPixels = 16 * 1024 * 1024;

auto Lower(std::string_view token) -> std::string
{
    std::string result(token);
    for (auto &c : result)
    {
        if (c >= 'A' && c <= 'Z')
            c = static_cast<char>(c - 'A' + 'a');
    }
    return result;
}

auto NormalizePath(std::string_view path) -> std::optional<std::string>
{
    auto result = Lower(path);
    std::replace(result.begin(), result.end(), '\\', '/');
    if (result.starts_with('/') || result.find(':') != std::string::npos)
        return std::nullopt;
    std::string normalized;
    std::string_view components(result);
    while (!components.empty())
    {
        const auto slash = components.find('/');
        const auto component = components.substr(0, slash);
        if (component == "..")
            return std::nullopt;
        if (!component.empty() && component != ".")
        {
            if (!normalized.empty())
                normalized += '/';
            normalized += component;
        }
        components.remove_prefix(slash == std::string_view::npos ? components.size() : slash + 1);
    }
    return normalized;
}

/// The renderer reads commands one line at a time, with optional numeric arguments
/// and // comments. Quoted paths are also accepted by its token reader.
auto Tokenize(std::string_view line) -> std::optional<std::vector<std::string_view>>
{
    std::vector<std::string_view> fields;
    while (!line.empty())
    {
        const auto first = line.find_first_not_of(" \t\r");
        if (first == std::string_view::npos)
            break;
        line.remove_prefix(first);
        if (line.starts_with("//"))
            break;
        if (line.starts_with('"'))
        {
            line.remove_prefix(1);
            const auto last = line.find('"');
            if (last == std::string_view::npos)
                return std::nullopt;
            fields.push_back(line.substr(0, last));
            line.remove_prefix(last + 1);
        }
        else
        {
            const auto last = line.find_first_of(" \t\r");
            fields.push_back(line.substr(0, last));
            line.remove_prefix(last == std::string_view::npos ? line.size() : last);
        }
    }
    return fields;
}

auto Number(std::string_view token) -> std::optional<double>
{
    if (token.starts_with('+'))
        token.remove_prefix(1);
    double value = 0;
    const auto parsed = std::from_chars(token.data(), token.data() + token.size(), value);
    if (parsed.ec != std::errc{} || parsed.ptr != token.data() + token.size() || !std::isfinite(value))
        return std::nullopt;
    return value;
}

struct Frame
{
    std::string FileName;
    double Multiplier{1};
    std::shared_ptr<const DecodedImage> Picture;
};

struct Definition
{
    std::string Path;
    std::string Type{"parallel_upright"};
    double OriginX{0.5};
    double OriginY{0.5};
    double Scale{1};
    bool SingleSided{false};
    bool WorldLit{false};
    bool Luminance{false};
    bool Modulate{false};
    bool Overbright{false};
    std::vector<std::string> Warnings;
    std::vector<Frame> Frames;
    std::optional<Frame> Base;
};

auto ReadFrame(std::span<const std::string_view> fields) -> std::optional<Frame>
{
    if (fields.empty() || fields.size() > 2)
        return std::nullopt;
    auto path = NormalizePath(fields.front());
    if (!path || path->empty())
        return std::nullopt;
    Frame frame;
    frame.FileName = std::move(*path);
    if (fields.size() == 2)
    {
        const auto value = Number(fields[1]);
        if (!value)
            return std::nullopt;
        // Ref_gl's sprite loader stores 1 - the optional argument.
        frame.Multiplier = 1 - *value;
    }
    return frame;
}

auto Parse(std::string_view source, std::string_view fileName) -> std::optional<Definition>
{
    Definition definition;
    if (const auto slash = fileName.find_last_of("/\\"); slash != std::string_view::npos)
    {
        if (auto path = NormalizePath(fileName.substr(0, slash)))
            definition.Path = std::move(*path);
    }
    while (!source.empty())
    {
        const auto newline = source.find('\n');
        const auto line = source.substr(0, newline);
        source.remove_prefix(newline == std::string_view::npos ? source.size() : newline + 1);
        const auto fields = Tokenize(line);
        if (!fields)
            return std::nullopt;
        if (fields->empty())
            continue;
        const auto key = Lower(fields->front());
        if (key == "path")
        {
            if (fields->size() != 2)
                return std::nullopt;
            const auto path = NormalizePath((*fields)[1]);
            if (!path)
                return std::nullopt;
            definition.Path = *path;
        }
        else if (key == "type")
        {
            if (fields->size() != 2)
                return std::nullopt;
            definition.Type = Lower((*fields)[1]);
            constexpr std::array<std::string_view, 7> types{"parallel_upright", "facing_upright", "parallel_oriented", "parallel",
                                                           "oriented", "oriented_cross", "oriented_star"};
            if (std::find(types.begin(), types.end(), definition.Type) == types.end())
            {
                definition.Warnings.push_back("Unknown sprite type: " + definition.Type + "; renderer uses parallel_oriented.");
                definition.Type = "parallel_oriented";
            }
        }
        else if (key == "origin")
        {
            if (fields->size() != 3)
                return std::nullopt;
            const auto x = Number((*fields)[1]);
            const auto y = Number((*fields)[2]);
            if (!x || !y)
                return std::nullopt;
            definition.OriginX = *x;
            definition.OriginY = *y;
            if (*x < 0 || *x > 1)
            {
                definition.OriginX = 0.5;
                definition.Warnings.emplace_back("Origin X outside [0,1]; renderer uses 0.5.");
            }
            if (*y < 0 || *y > 1)
            {
                definition.OriginY = 0.5;
                definition.Warnings.emplace_back("Origin Y outside [0,1]; renderer uses 0.5.");
            }
        }
        else if (key == "scale")
        {
            if (fields->size() != 2)
                return std::nullopt;
            const auto value = Number((*fields)[1]);
            if (!value)
                return std::nullopt;
            definition.Scale = *value;
        }
        else if (key == "base")
        {
            definition.Base = ReadFrame(std::span{*fields}.subspan(1));
            if (!definition.Base)
                return std::nullopt;
        }
        else if (key == "singlesided" || key == "worldlit" || key == "luminance" || key == "modulate" || key == "overbright")
        {
            if (fields->size() != 1)
                return std::nullopt;
            definition.SingleSided |= key == "singlesided";
            definition.WorldLit |= key == "worldlit";
            definition.Luminance |= key == "luminance";
            definition.Modulate |= key == "modulate";
            definition.Overbright |= key == "overbright";
        }
        else if (key == "twosided")
        {
            // One Wages descriptor uses this spelling. The installed renderer only
            // recognizes singlesided; preserve and flag the source directive.
            definition.Warnings.emplace_back("Source contains twosided; installed renderer recognizes singlesided only.");
        }
        else
        {
            auto frame = ReadFrame(*fields);
            if (!frame || definition.Frames.size() >= MaxFrames)
                return std::nullopt;
            definition.Frames.push_back(std::move(*frame));
        }
    }
    if (definition.Frames.empty())
        return std::nullopt;
    return definition;
}

void Quote(std::ostream &out, std::string_view value)
{
    constexpr char Hex[] = "0123456789abcdef";
    out << '"';
    for (const unsigned char c : value)
    {
        if (c == '"' || c == '\\')
            out << '\\' << static_cast<char>(c);
        else if (c < 32 || c >= 127)
            out << "\\u00" << Hex[c / 16] << Hex[c % 16];
        else
            out << static_cast<char>(c);
    }
    out << '"';
}

void Resolve(Frame &frame, const std::string &path, const SinSpriteResolver &resolver, SinSpritePreview &result)
{
    if (!path.empty())
        frame.FileName = path + '/' + frame.FileName;
    if (resolver)
        frame.Picture = resolver(frame.FileName);
    if (frame.Picture)
    {
        const auto pixels = static_cast<std::uint64_t>(frame.Picture->Width) * frame.Picture->Height;
        if (pixels == 0 || pixels > MaxSheetPixels || frame.Picture->Rgba.size() != pixels * 4)
            frame.Picture.reset();
    }
    if (!frame.Picture)
        result.MissingImages.push_back(frame.FileName);
}

auto MakeSheet(const Definition &definition, std::uint32_t &columns, std::uint32_t &cellWidth, std::uint32_t &cellHeight)
    -> DecodedImage
{
    std::vector<const Frame *> frames;
    for (const auto &frame : definition.Frames)
        frames.push_back(&frame);
    if (definition.Base)
        frames.push_back(&*definition.Base);
    for (const auto *frame : frames)
    {
        if (frame->Picture)
        {
            cellWidth = std::max(cellWidth, frame->Picture->Width);
            cellHeight = std::max(cellHeight, frame->Picture->Height);
        }
    }
    if (cellWidth == 0 || cellHeight == 0)
        return {};
    const auto count = static_cast<std::uint32_t>(frames.size());
    columns = 1;
    while (columns * columns < count)
        ++columns;
    const auto rows = (count + columns - 1) / columns;
    const auto width = static_cast<std::uint64_t>(columns) * cellWidth;
    const auto height = static_cast<std::uint64_t>(rows) * cellHeight;
    if (width * height > MaxSheetPixels || width > 16384 || height > 16384)
        return {};

    DecodedImage image;
    image.Width = static_cast<std::uint32_t>(width);
    image.Height = static_cast<std::uint32_t>(height);
    image.Rgba.resize(static_cast<std::size_t>(width * height * 4), 0);
    for (std::uint32_t i = 0; i < count; ++i)
    {
        const auto &picture = frames[i]->Picture;
        if (!picture)
            continue;
        const auto x = (i % columns) * cellWidth;
        const auto y = (i / columns) * cellHeight;
        const auto rowBytes = static_cast<std::size_t>(picture->Width) * 4;
        for (std::uint32_t row = 0; row < picture->Height; ++row)
        {
            const auto offset = (static_cast<std::size_t>(y + row) * image.Width + x) * 4;
            std::memcpy(image.Rgba.data() + offset, picture->Rgba.data() + row * rowBytes, rowBytes);
        }
    }
    return image;
}

void FrameReport(std::ostream &out, const Frame &frame, std::size_t index)
{
    out << "{\"path\":";
    Quote(out, frame.FileName);
    out << ",\"rendererMultiplier\":" << frame.Multiplier << ",\"sheetIndex\":" << index
        << ",\"resolved\":" << static_cast<bool>(frame.Picture);
    if (frame.Picture)
        out << ",\"width\":" << frame.Picture->Width << ",\"height\":" << frame.Picture->Height;
    out << '}';
}
} // namespace

auto IsSinSprite(std::span<const std::byte> bytes) -> bool
{
    return bytes.size() >= 5 && std::memcmp(bytes.data(), "SPRT", 4) == 0 &&
           (bytes[4] == std::byte{'\n'} || bytes[4] == std::byte{'\r'} || bytes[4] == std::byte{' '} || bytes[4] == std::byte{'\t'});
}

auto DecodeSinSprite(std::span<const std::byte> bytes, const SinSpriteResolver &resolver, std::string_view fileName)
    -> std::optional<SinSpritePreview>
{
    if (!IsSinSprite(bytes) || bytes.size() > MaxDescriptorBytes)
        return std::nullopt;
    const std::string_view source(reinterpret_cast<const char *>(bytes.data() + 4), bytes.size() - 4);
    if (std::any_of(source.begin(), source.end(), [](unsigned char c) { return c < 32 && c != '\n' && c != '\r' && c != '\t'; }))
        return std::nullopt;
    auto definition = Parse(source, fileName);
    if (!definition)
        return std::nullopt;

    SinSpritePreview result;
    for (auto &frame : definition->Frames)
        Resolve(frame, definition->Path, resolver, result);
    if (definition->Base)
        Resolve(*definition->Base, definition->Path, resolver, result);
    std::uint32_t columns = 0, cellWidth = 0, cellHeight = 0;
    result.Image = MakeSheet(*definition, columns, cellWidth, cellHeight);
    if (result.Image.Width == 0 && cellWidth)
        definition->Warnings.emplace_back("Frame sheet exceeds the preview size limit.");

    std::ostringstream report;
    report.imbue(std::locale::classic());
    report << std::boolalpha << "{\"format\":\"SiN SPRT\",\"path\":";
    Quote(report, definition->Path);
    report << ",\"type\":";
    Quote(report, definition->Type);
    report << ",\"scale\":" << definition->Scale << ",\"origin\":[" << definition->OriginX << ',' << definition->OriginY
           << "],\"singleSided\":" << definition->SingleSided << ",\"worldLit\":" << definition->WorldLit
           << ",\"luminance\":" << definition->Luminance << ",\"modulate\":" << definition->Modulate
           << ",\"overbright\":" << definition->Overbright << ",\"frameCount\":" << definition->Frames.size()
           << ",\"sheet\":{\"columns\":" << columns << ",\"cellWidth\":" << cellWidth << ",\"cellHeight\":" << cellHeight
           << "},\"frames\":[";
    for (std::size_t i = 0; i < definition->Frames.size(); ++i)
    {
        if (i)
            report << ',';
        FrameReport(report, definition->Frames[i], i);
    }
    report << ']';
    if (definition->Base)
    {
        report << ",\"base\":";
        FrameReport(report, *definition->Base, definition->Frames.size());
    }
    report << ",\"missingImages\":[";
    for (std::size_t i = 0; i < result.MissingImages.size(); ++i)
    {
        if (i)
            report << ',';
        Quote(report, result.MissingImages[i]);
    }
    report << "],\"warnings\":[";
    for (std::size_t i = 0; i < definition->Warnings.size(); ++i)
    {
        if (i)
            report << ',';
        Quote(report, definition->Warnings[i]);
    }
    report << "]}";
    result.Report = report.str();
    return result;
}
} // namespace Dup::Core
