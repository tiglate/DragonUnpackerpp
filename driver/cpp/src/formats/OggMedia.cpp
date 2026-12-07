// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at http://mozilla.org/MPL/2.0/.

#include "PathUtil.h"
#include "Registry.h"

#include <array>
#include <cstring>
#include <map>
#include <numeric>

namespace Dud
{
namespace
{
constexpr int64_t PageHeaderSize = 27;

void Require(bool valid)
{
    if (!valid)
        throw Error(DUDI7_ERR_NOTFORMAT, "Invalid Ogg page layout");
}

struct Stream
{
    uint64_t Pages = 0;
    uint64_t Packets = 0;
    int64_t LastGranule = -1;
    std::array<std::vector<uint8_t>, 2> HeaderPackets;
};

auto HasPrefix(const std::vector<uint8_t> &data, std::string_view prefix) -> bool
{
    return data.size() >= prefix.size() && std::memcmp(data.data(), prefix.data(), prefix.size()) == 0;
}

void DescribeComments(Reader &packet, std::string &description)
{
    const auto field = [&packet]() {
        const int64_t length = packet.U32();
        Require(length <= packet.Size() - packet.Pos());
        std::string value(static_cast<size_t>(length), '\0');
        if (length != 0)
            packet.ReadBuffer(value.data(), value.size());
        return EnsureUtf8(value);
    };
    const auto vendor = field();
    const auto count = packet.U32();
    Require(count <= (packet.Size() - packet.Pos()) / 4);
    std::string comments = "Vendor\t" + vendor + '\n';
    for (uint32_t i = 0; i < count; ++i)
        comments += "Comment\t" + field() + '\n';
    description += comments;
}

class OggMediaArchive : public Archive
{
  public:
    static auto Check(Reader &file) -> bool
    {
        file.Seek(0);
        return file.Size() >= PageHeaderSize && StartsWith(file, "OggS") && file.U8() == 0 && file.U8() == 2;
    }

    void Parse() override
    {
        _stream->Seek(0);
        std::map<uint32_t, Stream> streams;
        _pages = "offset,serial,sequence,flags,granule_position,checksum,lacing_entries,payload_size\n";
        while (_stream->Pos() < _stream->Size())
        {
            const auto offset = _stream->Pos();
            Require(_stream->Size() - offset >= PageHeaderSize);
            char capture[4];
            _stream->ReadBuffer(capture);
            Require(Equals(capture, "OggS") && _stream->U8() == 0);
            const unsigned flags = _stream->U8();
            const auto granule = _stream->I64();
            const auto serial = _stream->U32();
            const auto sequence = _stream->U32();
            const auto checksum = _stream->U32();
            const unsigned segments = _stream->U8();
            std::array<uint8_t, 255> lacing;
            _stream->ReadBuffer(lacing.data(), segments);
            const int64_t payload = std::accumulate(lacing.begin(), lacing.begin() + segments, int64_t{0});
            Require(payload <= _stream->Size() - _stream->Pos());
            const auto end = _stream->Pos() + payload;
            auto &stream = streams[serial];
            Require(streams.size() <= 64);
            ++stream.Pages;
            if (granule >= 0)
                stream.LastGranule = granule;
            for (unsigned i = 0; i < segments; ++i)
            {
                const auto size = lacing[i];
                if (stream.Packets < stream.HeaderPackets.size())
                {
                    auto &packet = stream.HeaderPackets[stream.Packets];
                    const auto bytes = std::min<size_t>(size, 1024 * 1024 - packet.size());
                    const auto start = packet.size();
                    packet.resize(start + bytes);
                    if (bytes != 0)
                        _stream->ReadBuffer(packet.data() + start, bytes);
                    _stream->Skip(size - bytes);
                }
                if (size < 255)
                    ++stream.Packets;
            }
            _stream->Seek(end);
            _pages += std::to_string(offset) + ',' + std::to_string(serial) + ',' + std::to_string(sequence) + ',' +
                      std::to_string(flags) + ',' + std::to_string(granule) + ',' + std::to_string(checksum) + ',' +
                      std::to_string(segments) + ',' + std::to_string(payload) + '\n';
        }

        _description = "Ogg media\n\nLogical streams\t" + std::to_string(streams.size()) + '\n';
        bool video = false;
        bool audio = false;
        for (const auto &[serial, stream] : streams)
        {
            _description += "\nStream serial\t" + std::to_string(serial) + "\nPages\t" + std::to_string(stream.Pages) +
                            "\nPackets\t" + std::to_string(stream.Packets) + "\nLast granule position\t" + std::to_string(stream.LastGranule) + '\n';
            const auto &identification = stream.HeaderPackets[0];
            const auto &comments = stream.HeaderPackets[1];
            if (HasPrefix(identification, "\x01vorbis") && identification.size() >= 30)
            {
                audio = true;
                Reader packet(identification);
                packet.Seek(11);
                _description += "Codec\tVorbis\nChannels\t" + std::to_string(packet.U8()) + '\n';
                _description += "Sample rate\t" + std::to_string(packet.U32()) + " Hz\n";
                packet.Skip(4);
                _description += "Nominal bitrate\t" + std::to_string(packet.I32()) + " bits/s\n";
            }
            else if (HasPrefix(identification, "\x80theora") && identification.size() >= 42)
            {
                video = true;
                Reader packet(identification);
                packet.Seek(14);
                const auto width = packet.BE32() >> 8;
                packet.Seek(17);
                const auto height = packet.BE32() >> 8;
                packet.Seek(22);
                const auto numerator = packet.BE32();
                const auto denominator = packet.BE32();
                _description += "Codec\tTheora\nPicture\t" + std::to_string(width) + " x " + std::to_string(height) +
                                "\nFrame rate\t" + std::to_string(numerator) + '/' + std::to_string(denominator) + '\n';
            }
            else
                _description += "Codec\tUnidentified\n";

            if (HasPrefix(comments, "\x03vorbis") || HasPrefix(comments, "\x81theora"))
            {
                Reader packet(comments);
                packet.Seek(7);
                try
                {
                    DescribeComments(packet, _description);
                }
                catch (const Error &)
                {
                    _description += "Comments\tIncomplete packet\n";
                }
                catch (const ReadError &)
                {
                    _description += "Comments\tIncomplete packet\n";
                }
            }
        }
        _formatId = "OGGMEDIA";
        _dirSeparator = "";
        _extractInternal = true;
        Add(FileNameOf(_stream->Path()), 0, _stream->Size(), video ? 1 : audio ? 2 : 0);
        Add("streams.txt", 0, _description.size());
        Add("pages.csv", 0, _pages.size());
    }

    auto Extract(int64_t index, const Sink &sink) -> int32_t override
    {
        if (index == 1)
            return ExtractBytes(_description.data(), _description.size(), sink);
        if (index == 2)
            return ExtractBytes(_pages.data(), _pages.size(), sink);
        return Archive::Extract(index, sink);
    }

  private:
    std::string _description;
    std::string _pages;
};
} // namespace

void RegisterOggMedia()
{
    Register<OggMediaArchive>("*.OGG;*.OGV;*.OGA;*.OPUS", "Ogg media (*.OGG, *.OGV, *.OGA, *.OPUS)");
}
} // namespace Dud
