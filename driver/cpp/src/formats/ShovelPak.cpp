// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at http://mozilla.org/MPL/2.0/.

#include "Registry.h"

#include <algorithm>
#include <bit>
#include <cstddef>
#include <string_view>

namespace Dud
{
namespace
{
constexpr uint64_t HeaderSize = 24;
constexpr uint64_t RecordSize = 32;
constexpr uint32_t MaxEntries = 1000000;
constexpr uint64_t MaxNameBytes = 4096;

// Jenkins lookup3 hashlittle, seeded with the value used by the game.
auto PathHash(std::string_view name) -> uint32_t
{
    uint32_t a = 0xdeadbeefU + static_cast<uint32_t>(name.size()) + 123456789U;
    uint32_t b = a;
    uint32_t c = a;
    const auto word = [](std::string_view bytes) {
        uint32_t result = 0;
        for (size_t i = 0; i < bytes.size(); ++i)
            result |= static_cast<uint32_t>(static_cast<uint8_t>(bytes[i])) << (8 * i);
        return result;
    };
    while (name.size() > 12)
    {
        a += word(name.substr(0, 4));
        b += word(name.substr(4, 4));
        c += word(name.substr(8, 4));
        a = (a - c) ^ std::rotl(c, 4);
        c += b;
        b = (b - a) ^ std::rotl(a, 6);
        a += c;
        c = (c - b) ^ std::rotl(b, 8);
        b += a;
        a = (a - c) ^ std::rotl(c, 16);
        c += b;
        b = (b - a) ^ std::rotl(a, 19);
        a += c;
        c = (c - b) ^ std::rotl(b, 4);
        b += a;
        name.remove_prefix(12);
    }
    if (name.empty())
        return c;
    a += word(name.substr(0, 4));
    if (name.size() > 4)
        b += word(name.substr(4, 4));
    if (name.size() > 8)
        c += word(name.substr(8, 4));
    c = (c ^ b) - std::rotl(b, 14);
    a = (a ^ c) - std::rotl(c, 11);
    b = (b ^ a) - std::rotl(a, 25);
    c = (c ^ b) - std::rotl(b, 16);
    a = (a ^ c) - std::rotl(c, 4);
    b = (b ^ a) - std::rotl(a, 14);
    return (c ^ b) - std::rotl(b, 24);
}

auto ReadOffsets(Reader &file, uint64_t start, uint32_t count, uint64_t end) -> std::vector<uint64_t>
{
    std::vector<uint64_t> offsets(static_cast<size_t>(count) + 1);
    file.Seek(static_cast<int64_t>(start));
    file.ReadBuffer(offsets.data(), static_cast<size_t>(count) * sizeof(uint64_t));
    offsets.back() = end;
    return offsets;
}

auto ReadName(Reader &file, uint64_t start, uint64_t end) -> std::string
{
    if (start >= end || end - start > MaxNameBytes)
        return {};
    file.Seek(static_cast<int64_t>(start));
    std::string name(static_cast<size_t>(end - start), '\0');
    file.ReadBuffer(name.data(), name.size());
    const auto terminator = name.find('\0');
    if (terminator == 0 || terminator == std::string::npos || name.size() - terminator > 8 ||
        std::any_of(name.begin() + static_cast<std::ptrdiff_t>(terminator), name.end(), [](char ch) { return ch != '\0'; }))
        return {};
    name.resize(terminator);
    if (EnsureUtf8(name) != name ||
        std::any_of(name.begin(), name.end(), [](unsigned char ch) { return ch < 32 || ch == 127; }))
        return {};
    return name;
}

class ShovelPakArchive : public Archive
{
  public:
    static auto RequiresExtension() -> bool
    {
        return true;
    }

    static auto Check(Reader &file) -> bool
    {
        return ReadDirectory(file, nullptr);
    }

    void Parse() override
    {
        if (!ReadDirectory(*_stream, this))
            Fail(DUDI7_ERR_NOTFORMAT, "Invalid Shovel Knight PAK directory");
        _formatId = "SHOVELPAK";
        _dirSeparator = "/";
    }

  private:
    static auto ReadDirectory(Reader &file, ShovelPakArchive *archive) -> bool
    {
        const auto fileSize = static_cast<uint64_t>(file.Size());
        if (fileSize < HeaderSize || fileSize % 8 != 0)
            return false;

        file.Seek(0);
        const auto fixup = file.U32();
        const auto count = file.U32();
        const auto recordTable = file.U64();
        const auto nameTable = file.U64();
        if (fixup != 0 || count > MaxEntries || recordTable != HeaderSize)
            return false;
        if (count == 0)
            return nameTable == HeaderSize && fileSize == HeaderSize;

        const auto tableBytes = static_cast<uint64_t>(count) * sizeof(uint64_t);
        if (nameTable < HeaderSize + tableBytes + static_cast<uint64_t>(count) * RecordSize ||
            nameTable > fileSize || tableBytes > fileSize - nameTable || nameTable % 8 != 0)
            return false;

        const auto records = ReadOffsets(file, recordTable, count, nameTable);
        const auto names = ReadOffsets(file, nameTable, count, fileSize);
        if (records.front() != recordTable + tableBytes || names.front() != nameTable + tableBytes)
            return false;

        for (uint32_t i = 0; i < count; ++i)
        {
            const uint64_t record = records[i];
            const uint64_t nextRecord = records[i + 1];
            const uint64_t nameStart = names[i];
            const uint64_t nextName = names[i + 1];
            if (record > nextRecord || nextRecord > nameTable || nextRecord - record < RecordSize ||
                nextRecord % 8 != 0 || nextName > fileSize || nextName % 8 != 0)
                return false;

            file.Seek(static_cast<int64_t>(record));
            const auto length = file.U64();
            const auto reserved = file.U64();
            const auto hash = file.U32();
            const auto flags = file.U32();
            const auto preload = file.I32();
            const auto reservedTail = file.U32();
            const auto payload = record + RecordSize;
            if (reserved != 0 || reservedTail != 0 || flags > 1 || length > nextRecord - payload ||
                nextRecord - payload - length >= 8)
                return false;

            file.Seek(static_cast<int64_t>(payload + length));
            while (static_cast<uint64_t>(file.Pos()) < nextRecord)
            {
                if (file.U8() != 0)
                    return false;
            }
            auto name = ReadName(file, nameStart, nextName);
            if (name.empty() || PathHash(name) != hash)
                return false;

            if (archive != nullptr)
                archive->Add(name, static_cast<int64_t>(payload), static_cast<int64_t>(length), flags, preload);
        }
        return true;
    }
};
} // namespace

void RegisterShovelPak()
{
    Register<ShovelPakArchive>("*.PAK", "Shovel Knight (*.PAK)");
}
} // namespace Dud
