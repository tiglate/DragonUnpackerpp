// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at http://mozilla.org/MPL/2.0/.

#include "PathUtil.h"
#include "Registry.h"
#include "codecs/PngWriter.h"
#include "codecs/SinWallTexture.h"

namespace Dud
{
namespace
{
class SinWallArchive : public Archive
{
  public:
    static auto RequiresExtension() -> bool { return true; }

    static auto Check(Reader &stream) -> bool
    {
        std::array<std::byte, SinWallHeaderSize> header{};
        stream.Seek(0);
        return stream.Read(header.data(), header.size()) == header.size() &&
               ReadSinWallTexture(header, static_cast<std::uint64_t>(stream.Size())).has_value();
    }

    void Parse() override
    {
        std::array<std::byte, SinWallHeaderSize> header{};
        _stream->Seek(0);
        _stream->ReadBuffer(header.data(), header.size());
        const auto texture = ReadSinWallTexture(header, static_cast<std::uint64_t>(_stream->Size()));
        if (!texture)
            Fail(DUDI7_ERR_NOTFORMAT, "Invalid SiN SWL texture header");

        std::vector<std::byte> bytes(static_cast<std::size_t>(_stream->Size()));
        _stream->Seek(0);
        _stream->ReadBuffer(bytes.data(), bytes.size());
        _formatId = "SINWALL";
        _dirSeparator = "/";
        _extractInternal = true;
        for (std::size_t i = 0; i < texture->Mips.size(); ++i)
        {
            const auto &mip = texture->Mips[i];
            _generated.push_back(EncodeRgbaPng(DecodeSinWallMip(bytes, *texture, i), mip.Width, mip.Height));
            if (_generated.back().empty())
                Fail(DUDI7_ERR_NOTFORMAT, "Cannot decode SiN SWL mipmap");
            Add("mipmaps/mip" + std::to_string(i) + ".png", 0,
                static_cast<std::int64_t>(_generated.back().size()));
        }
        _generated.emplace_back(texture->Report.begin(), texture->Report.end());
        Add("texture.json", 0, static_cast<std::int64_t>(_generated.back().size()));
        Add("source/" + FileNameOf(_stream->Path()), 0, _stream->Size());
    }

    auto Extract(int64_t index, const Sink &sink) -> int32_t override
    {
        if (index >= 0 && static_cast<std::size_t>(index) < _generated.size())
        {
            const auto &data = _generated[static_cast<std::size_t>(index)];
            return ExtractBytes(data.data(), static_cast<std::int64_t>(data.size()), sink);
        }
        return Archive::Extract(index, sink);
    }

  private:
    std::vector<std::vector<std::uint8_t>> _generated;
};
} // namespace

void RegisterSinWall()
{
    Register<SinWallArchive>("*.SWL", "SiN wall texture (*.SWL)");
}
} // namespace Dud
