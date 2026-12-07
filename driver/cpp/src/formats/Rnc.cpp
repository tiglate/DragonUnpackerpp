// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at http://mozilla.org/MPL/2.0/.

// RNC ProPack compressed files, including Silver's compressed level packages.

#include "PathUtil.h"
#include "Registry.h"
#include "codecs/Rnc.h"
#include "codecs/SilverLevel.h"

namespace Dud
{
namespace
{
class RncArchive : public Archive
{
  public:
    static auto Check(Reader &stream) -> bool
    {
        stream.Seek(0);
        uint8_t buffer[RncHeaderSize];
        RncHeader header;
        return stream.Read(buffer, sizeof buffer) == sizeof buffer && RncReadHeader(buffer, sizeof buffer, header);
    }

    void Parse() override
    {
        _stream->Seek(0);
        uint8_t buffer[RncHeaderSize];
        _stream->ReadBuffer(buffer, sizeof buffer);
        if (!RncReadHeader(buffer, sizeof buffer, _header))
            Fail(DUDI7_ERR_NOTFORMAT, "Not an RNC file");
        if (static_cast<int64_t>(_header.PackedSize) + static_cast<int64_t>(RncHeaderSize) > _stream->Size())
            Fail(DUDI7_ERR_NOTFORMAT, "RNC packed data is truncated");
        if (_header.UnpackedSize > RncMaxUnpackedSize)
            Fail(DUDI7_ERR_UNSUPPORTED, "RNC unpacked size is too large");

        if (_header.Method == 1 && _header.UnpackedSize <= 16 * 1024 * 1024 &&
            ExtensionMatches("*.PAK;*.BAK;*.NEW;*.OLD", _stream->Path()))
        {
            if (OpenSilverLevel())
                return;
        }
        _formatId = "RNC" + std::to_string(_header.Method);
        _dirSeparator = "";
        _extractInternal = true;
        // Offset/Size describe the packed data; the entry size is the unpacked one
        Add(ChangeFileExt(FileNameOf(_stream->Path()), "") + ".bin", RncHeaderSize, _header.UnpackedSize,
            _header.Method, _header.PackedSize);
    }

    auto Extract(int64_t index, const Sink &sink) -> int32_t override
    {
        if (!_previews.empty())
        {
            if (static_cast<size_t>(index) < _previews.size())
            {
                const auto &data = _previews[index].second;
                return ExtractBytes(data.data(), data.size(), sink);
            }
            return Archive::Extract(index, sink);
        }
        std::vector<uint8_t> unpacked;
        try
        {
            unpacked = ReadUnpacked();
        }
        catch (const RncError &e)
        {
            LastError = e.what();
            return DUDI7_ERR_IO;
        }
        return ExtractBytes(unpacked.data(), static_cast<int64_t>(unpacked.size()), sink);
    }

  private:
    auto ReadUnpacked() -> std::vector<uint8_t>
    {
        std::vector<uint8_t> packed(static_cast<size_t>(_header.PackedSize) + RncHeaderSize);
        _stream->Seek(0);
        _stream->ReadBuffer(packed.data(), packed.size());
        return RncUnpack(packed, _header);
    }

    auto OpenSilverLevel() -> bool
    {
        std::unique_ptr<Reader> unpacked;
        SilverLevel level;
        try
        {
            unpacked = std::make_unique<Reader>(ReadUnpacked());
            level = ReadSilverLevel(*unpacked);
        }
        catch (const RncError &)
        {
            return false;
        }
        catch (const Error &)
        {
            return false;
        }
        catch (const ReadError &)
        {
            return false;
        }
        const auto name = ChangeFileExt(FileNameOf(_stream->Path()), ".bin");
        _stream = std::move(unpacked);
        _previews = std::move(level.Previews);
        _formatId = "SILVERPAK";
        _dirSeparator = "/";
        _extractInternal = true;
        for (const auto &[filename, data] : _previews)
            Add(filename, 0, data.size());
        Add(name, 0, _stream->Size(), level.Sections[0].Preview);
        for (const auto &section : level.Sections)
            Add(std::string("chunks/") + section.Name + ".bin", section.Offset, section.Size, section.Preview);
        return true;
    }

    RncHeader _header;
    std::vector<std::pair<std::string, std::vector<uint8_t>>> _previews;
};
} // namespace

void RegisterRnc()
{
    Register<RncArchive>("*.PAK;*.RNC;*.BAK;*.NEW;*.OLD", "Silver (*.PAK, *.BAK, *.NEW, *.OLD)|RNC ProPack compressed file (*.RNC)");
}
} // namespace Dud
