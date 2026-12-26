// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at http://mozilla.org/MPL/2.0/.

#include "codecs/Dm2Demo.h"

#include <algorithm>
#include <bit>
#include <locale>
#include <map>
#include <sstream>
#include <string_view>

namespace Dud
{
namespace
{
constexpr std::size_t MaxPacket = 1024 * 1024;
constexpr std::size_t MaxPacketRows = 20000;
constexpr std::size_t MaxConfigStrings = 4096;
constexpr std::size_t MaxConfigBytes = 1024 * 1024;

struct Cursor
{
    std::span<const std::byte> Bytes;

    auto Take(std::size_t count) -> std::span<const std::byte>
    {
        if (count > Bytes.size())
            return {};
        const auto result = Bytes.first(count);
        Bytes = Bytes.subspan(count);
        return result;
    }

    auto Number(std::size_t width) -> std::optional<std::uint32_t>
    {
        const auto field = Take(width);
        if (field.empty())
            return std::nullopt;
        std::uint32_t value = 0;
        for (std::size_t i = 0; i < width; ++i)
            value |= std::to_integer<std::uint32_t>(field[i]) << (8 * i);
        return value;
    }

    auto String() -> std::optional<std::string_view>
    {
        const auto limit = Bytes.first(std::min<std::size_t>(Bytes.size(), 4096));
        const auto end = std::ranges::find(limit, std::byte{0});
        if (end == limit.end())
            return std::nullopt;
        const auto length = static_cast<std::size_t>(end - limit.begin());
        const auto *start = reinterpret_cast<const char *>(Bytes.data());
        Bytes = Bytes.subspan(length + 1);
        return std::string_view(start, length);
    }
};

struct ServerData
{
    int Protocol;
    std::uint32_t ServerCount;
    std::uint32_t Mode;
    int PlayerSlot;
    std::string_view GameDirectory;
    std::string_view Level;
};

auto Header(Cursor &packet) -> std::optional<ServerData>
{
    const auto command = packet.Number(1);
    const auto protocol = packet.Number(4);
    if (!protocol || ((*protocol != 4 || command != 13) && (*protocol != 34 || command != 12)))
        return std::nullopt;
    const auto serverCount = packet.Number(4);
    const auto mode = packet.Number(1);
    const auto game = packet.String();
    const auto player = game ? packet.Number(2) : std::nullopt;
    const auto level = player ? packet.String() : std::nullopt;
    if (!serverCount || !mode || *mode > 2 || !game || !player || !level)
        return std::nullopt;
    return ServerData{static_cast<int>(*protocol), *serverCount, *mode,
                      std::bit_cast<std::int16_t>(static_cast<std::uint16_t>(*player)), *game, *level};
}

auto ReadHeader(std::span<const std::byte> bytes, std::uint64_t fileSize) -> std::optional<ServerData>
{
    Cursor input{bytes};
    const auto length = input.Number(4);
    if (!length || *length < 14 || *length > MaxPacket ||
        std::uint64_t{*length} + 4 > fileSize)
        return std::nullopt;
    Cursor packet{input.Bytes.first(std::min<std::size_t>(*length, input.Bytes.size()))};
    return Header(packet);
}

struct Frame
{
    std::int32_t Number;
    std::int32_t Delta;
};

auto FrameHeader(Cursor packet, int playerCommand) -> std::optional<Frame>
{
    const auto frame = packet.Number(4);
    const auto delta = packet.Number(4);
    const auto suppressed = packet.Number(1);
    const auto area = packet.Number(1);
    if (!frame || *frame > INT32_MAX || !delta || (*delta != UINT32_MAX && *delta >= *frame) ||
        !suppressed || !area || *area > packet.Bytes.size())
        return std::nullopt;
    packet.Take(*area);
    if (packet.Number(1) != static_cast<std::uint32_t>(playerCommand))
        return std::nullopt;
    return Frame{static_cast<std::int32_t>(*frame), std::bit_cast<std::int32_t>(*delta)};
}

auto CommandName(std::uint32_t op, bool sin) -> std::string_view
{
    constexpr std::string_view q2[] = {"bad", "muzzleflash", "muzzleflash2", "temp_entity", "layout", "inventory", "nop",
        "disconnect", "reconnect", "sound", "print", "stufftext", "serverdata", "configstring", "spawnbaseline",
        "centerprint", "download", "playerinfo", "packetentities", "deltapacketentities", "frame"};
    constexpr std::string_view sinExtra[] = {"console_command", "consolestates", "surfacestates",
        "spawnconbaseline", "spawnsurfbaseline", "extradata"};
    if (sin && op == 6)
        return sinExtra[0];
    if (sin && op > 21 && op <= 26)
        return sinExtra[op - 21];
    if (sin && op > 6)
        --op;
    return op < std::size(q2) ? q2[op] : "unknown";
}

void Quote(std::ostream &out, std::string_view value)
{
    std::string text;
    AppendJsonLatin1(text, value);
    out << text;
}
} // namespace

auto ProbeDm2(std::span<const std::byte> head, std::uint64_t fileSize) -> std::optional<int>
{
    if (const auto header = ReadHeader(head, fileSize))
        return header->Protocol;
    return std::nullopt;
}

void AppendJsonLatin1(std::string &out, std::string_view text)
{
    constexpr char hex[] = "0123456789abcdef";
    out += '"';
    for (const char character : text)
    {
        const auto c = static_cast<unsigned char>(character);
        if (c == '\\' || c == '"')
            (out += '\\') += character;
        else if (c < 32 || c >= 127)
            ((out += "\\u00") += hex[c >> 4]) += hex[c & 15];
        else
            out += character;
    }
    out += '"';
}

auto DescribeDm2(std::span<const std::byte> bytes, std::uint64_t fileSize, std::string_view state) -> std::optional<std::string>
{
    const auto header = ReadHeader(bytes, fileSize);
    if (!header)
        return std::nullopt;
    const bool sin = header->Protocol == 4;
    const auto configCommand = sin ? 14U : 13U;
    const auto frameCommand = sin ? 21U : 20U;
    const auto nopCommand = sin ? 7U : 6U;
    const auto textCommand = sin ? 12U : 11U;
    const auto printCommand = sin ? 11U : 10U;
    const auto centerPrintCommand = sin ? 16U : 15U;
    const auto consoleCommand = sin ? 6U : UINT32_MAX;
    std::ostringstream packets;
    packets.imbue(std::locale::classic());
    std::string_view status = "missing end marker";
    Cursor input{bytes};
    std::size_t count = 0;
    std::size_t frames = 0;
    std::size_t clockResets = 0;
    std::size_t configBytes = 0;
    std::map<std::uint32_t, std::string_view> configs;
    std::optional<std::int32_t> firstFrame, lastFrame;
    bool sawFrame = false;
    while (!input.Bytes.empty())
    {
        const auto offset = bytes.size() - input.Bytes.size();
        const auto length = input.Number(4);
        if (!length)
        {
            status = "truncated packet length";
            break;
        }
        if (*length == UINT32_MAX)
        {
            status = offset + 4 == fileSize ? "complete" : "data after end marker";
            break;
        }
        if (*length == 0 || *length > MaxPacket)
        {
            status = "invalid packet length";
            break;
        }
        const auto payload = input.Take(*length);
        if (payload.empty())
        {
            status = bytes.size() < fileSize ? "input limit reached" : "truncated packet";
            break;
        }

        const auto firstCommand = std::to_integer<std::uint32_t>(payload.front());
        Cursor messages{payload};
        if (count == 0)
            Header(messages);
        std::optional<Frame> frame;
        // Walk only known message prefixes. Entity deltas and other variable messages
        // can contain any byte, so searching them for a command would invent frames.
        while (!messages.Bytes.empty())
        {
            const auto op = *messages.Number(1);
            if (op == frameCommand)
            {
                frame = FrameHeader(messages, sin ? 18 : 17);
                break;
            }
            if (op == nopCommand)
                continue;
            if (op == configCommand)
            {
                const auto key = messages.Number(2);
                const auto value = key ? messages.String() : std::nullopt;
                if (!value)
                    break;
                if (!sawFrame && configs.size() < MaxConfigStrings && value->size() <= MaxConfigBytes - configBytes)
                {
                    configs[*key] = *value;
                    configBytes += value->size();
                }
                continue;
            }
            if (op == printCommand && !messages.Number(1))
                break;
            if (op != textCommand && op != printCommand && op != centerPrintCommand && op != consoleCommand && op != 4)
                break;
            if (!messages.String())
                break;
        }

        if (frame)
        {
            sawFrame = true;
            if (!firstFrame)
                firstFrame = frame->Number;
            if (lastFrame && frame->Number < *lastFrame)
                ++clockResets;
            lastFrame = frame->Number;
            ++frames;
        }
        if (count++ < MaxPacketRows)
        {
            if (count > 1)
                packets << ",\n";
            packets << "    {\"offset\":" << offset << ",\"size\":" << *length << ",\"opcode\":" << firstCommand
                    << ",\"command\":";
            Quote(packets, CommandName(firstCommand, sin));
            if (frame)
                packets << ",\"frame\":" << frame->Number << ",\"deltaFrame\":" << frame->Delta;
            packets << '}';
        }
    }
    if (status == "missing end marker" && bytes.size() < fileSize)
        status = "input limit reached";

    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << "{\n  \"format\":\"" << (sin ? "SiN DM2" : "Quake II DM2") << "\",\n  \"protocol\":" << header->Protocol
        << ",\n  \"serverCount\":" << header->ServerCount << ",\n  \"recordingMode\":" << header->Mode
        << ",\n  \"playerSlot\":" << header->PlayerSlot << ",\n  \"gameDirectory\":";
    Quote(out, header->GameDirectory);
    out << ",\n  \"level\":";
    Quote(out, header->Level);
    if (const auto map = configs.find(33); map != configs.end() && map->second.starts_with("maps/"))
    {
        out << ",\n  \"map\":";
        Quote(out, map->second);
    }
    out << ",\n  \"status\":";
    Quote(out, status);
    if (!state.empty())
        out << ",\n  \"state\":" << state;
    out << ",\n  \"packetCount\":" << count << ",\n  \"packetIndexTruncated\":" << (count > MaxPacketRows ? "true" : "false")
        << ",\n  \"indexedFrames\":" << frames;
    if (firstFrame && lastFrame)
    {
        out << ",\n  \"firstIndexedFrame\":" << *firstFrame << ",\n  \"lastIndexedFrame\":" << *lastFrame;
        if (clockResets == 0)
            out << ",\n  \"indexedSpanSeconds\":" << (static_cast<double>(*lastFrame) - *firstFrame) / 10;
        else
            out << ",\n  \"frameClockResets\":" << clockResets;
    }
    out << ",\n  \"startupConfigStrings\":{";
    bool firstConfig = true;
    for (const auto &[key, value] : configs)
    {
        if (!firstConfig)
            out << ',';
        firstConfig = false;
        out << "\n    \"" << key << "\":";
        Quote(out, value);
    }
    out << (configs.empty() ? "" : "\n  ") << "},\n  \"packets\":[\n" << packets.str() << "\n  ]\n}\n";
    return out.str();
}
} // namespace Dud
