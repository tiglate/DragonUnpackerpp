// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at http://mozilla.org/MPL/2.0/.

// Vietcong .CBF support ("BIGF" 0x00 "ZBL"), ported from drv_default.dpr of Dragon UnPACKer 5. The encrypted form of
// Vietcong and Vietcong 2 ("BIGF" 0x01 "ZBL") is not supported: see TODO.md.
// Header (64 bytes): the 8 bytes of the id, size of the file (64 bits), number of entries, offset and size of the
// directory (64 bits each), 7 unknown integers. Entry (40 bytes): offset (64 bits), unknown, file time (64 bits),
// size (64 bits), packed size, compression type (1 = LZW of the game), unknown (0x24), then the name (null
// terminated). Compressed files are made of chunks "[..]", packed size, unpacked size, and the LZW data (see codecs/Unlzw).

#include <algorithm>
#include <cstring>

#include "Registry.h"
#include "codecs/Unlzw.h"

namespace Dud
{
namespace
{
constexpr size_t HeaderSize = 64;
constexpr size_t EntrySize = 40;

class CbfArchive : public Archive
{
  public:
    static auto Check(Reader &stream) -> bool
    {
        stream.Seek(0);
        char id[8];
        if (stream.Read(id, 8) != 8 || std::memcmp(id, "BIGF\0ZBL", 8) != 0)
            return false;
        return stream.I64() == stream.Size();
    }

    void Parse() override
    {
        _stream->Seek(8);
        const int64_t fileSize = _stream->I64();
        const int32_t dirNum = _stream->I32();
        const int64_t dirOffset = _stream->I64();
        if (fileSize != _stream->Size())
            Fail(DUDI7_ERR_NOTFORMAT, "Invalid file size");
        if (dirNum < 0 || dirOffset < static_cast<int64_t>(HeaderSize) || dirOffset > _stream->Size() ||
            dirNum > (_stream->Size() - dirOffset) / 41)
            Fail(DUDI7_ERR_NOTFORMAT, "Invalid directory");
        _formatId = "CBF0";
        _dirSeparator = "\\";
        _extractInternal = true;
        _stream->Seek(dirOffset);
        for (int32_t x = 1; x <= dirNum; ++x)
        {
            uint8_t record[EntrySize];
            _stream->ReadBuffer(record, EntrySize);
            std::string name;
            char c;
            for (;;)
            {
                _stream->ReadBuffer(&c, 1);
                if (c == '\0')
                    break;
                name += c;
                if (name.size() > 4096)
                    Fail(DUDI7_ERR_NOTFORMAT, "Invalid name");
            }
            int64_t offset, size;
            int32_t compSize, compType;
            std::memcpy(&offset, record, 8);
            std::memcpy(&size, record + 20, 8);
            std::memcpy(&compSize, record + 28, 4);
            std::memcpy(&compType, record + 32, 4);
            const int64_t stored = compType == 1 ? compSize : size;
            if (size < 0 || offset < 0 || (size > 0 && offset + stored > _stream->Size()) || stored < 0)
                Fail(DUDI7_ERR_NOTFORMAT, "A file is outside of the archive");
            Add(name, offset, size, compSize, compType);
        }
    }

    auto Extract(int64_t index, const Sink &sink) -> int32_t override
    {
        const Entry &entry = _entries[static_cast<size_t>(index)];
        if (entry.DataY == 1)
            return Decompress(entry, sink);
        return Archive::Extract(index, sink);
    }

  private:
    auto Decompress(const Entry &entry, const Sink &sink) -> int32_t
    {
        const int64_t end = entry.Offset + entry.DataX;
        int64_t outSize = 0;
        _stream->Seek(entry.Offset);
        while (outSize != entry.Size && _stream->Pos() < end)
        {
            char magic[4];
            _stream->ReadBuffer(magic, 4);
            const int32_t csize = _stream->I32();
            const int32_t osize = _stream->I32();
            // (the magic is not checked: the game's own routine does not either)
            if (csize < 0 || osize < 0 || _stream->Pos() + csize > _stream->Size() || osize > 1024 * 1024 * 1024)
            {
                LastError = "Invalid compressed chunk";
                return DUDI7_ERR_IO;
            }
            std::vector<uint8_t> packed(static_cast<size_t>(csize));
            if (csize > 0)
                _stream->ReadBuffer(packed.data(), packed.size());
            std::vector<uint8_t> unpacked(static_cast<size_t>(osize), 0);
            UnlzwDecode(packed.data(), packed.size(), unpacked.data(), unpacked.size());
            const int32_t result = ExtractBytes(unpacked.data(), osize, sink);
            if (result != DUDI7_OK)
                return result;
            outSize += osize;
        }
        return DUDI7_OK;
    }
};
} // namespace

void RegisterCbf()
{
    Register<CbfArchive>("*.CBF", "Vietcong Archive (*.CBF)");
}
} // namespace Dud
