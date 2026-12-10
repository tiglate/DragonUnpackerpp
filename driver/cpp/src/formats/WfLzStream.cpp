// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at http://mozilla.org/MPL/2.0/.

#include "PathUtil.h"
#include "Registry.h"
#include "codecs/WfLz.h"

#include <array>

namespace Dud
{
namespace
{
constexpr uint32_t MaxStreamSize = 64 * 1024 * 1024;

auto Probe(Reader &file) -> std::optional<WfLzHeader>
{
    std::array<uint8_t, WfLzHeaderSize> bytes{};
    file.Seek(0);
    if (file.Read(bytes.data(), bytes.size()) != bytes.size())
        return std::nullopt;
    const auto header = ReadWfLzHeader(bytes);
    if (!header || static_cast<int64_t>(WfLzHeaderSize) + header->PackedSize != file.Size())
        return std::nullopt;
    file.Seek(file.Size() - 4);
    return file.U32() == 0 ? header : std::nullopt;
}

class WfLzArchive : public Archive
{
  public:
    static auto Check(Reader &file) -> bool { return Probe(file).has_value(); }

    void Parse() override
    {
        const auto header = Probe(*_stream);
        if (!header)
            Fail(DUDI7_ERR_NOTFORMAT, "Invalid wfLZ stream");
        if (header->PackedSize > MaxStreamSize || header->UnpackedSize > MaxStreamSize)
            Fail(DUDI7_ERR_UNSUPPORTED, "wfLZ stream exceeds the decoder size limit");
        _formatId = "WFLZ";
        _dirSeparator = "";
        _extractInternal = true;
        Add(ChangeFileExt(FileNameOf(_stream->Path()), ".bin"), 0, header->UnpackedSize);
    }

    auto Extract(int64_t index, const Sink &sink) -> int32_t override
    {
        if (index != 0)
            return DUDI7_ERR_BADARG;
        std::vector<uint8_t> packed(static_cast<size_t>(_stream->Size()));
        _stream->Seek(0);
        _stream->ReadBuffer(packed.data(), packed.size());
        std::vector<uint8_t> unpacked(static_cast<size_t>(_entries[0].Size));
        if (!DecodeWfLz(packed, unpacked))
        {
            LastError = "Invalid or truncated wfLZ stream";
            return DUDI7_ERR_IO;
        }
        return ExtractBytes(unpacked.data(), static_cast<int64_t>(unpacked.size()), sink);
    }
};
} // namespace

void RegisterWfLzStream()
{
    Register<WfLzArchive>("*.WFLZ", "wfLZ compressed stream (*.WFLZ)");
}
} // namespace Dud
