// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at http://mozilla.org/MPL/2.0/.

#include "Registry.h"

#include <array>

namespace Dud
{
namespace
{
constexpr int64_t HeaderSize = 76;

void Require(bool valid)
{
    if (!valid)
        throw Error(DUDI7_ERR_NOTFORMAT, "Invalid Windows shortcut layout");
}

auto BoundedString(Reader &file, int64_t end, bool wide) -> std::string
{
    if (wide)
    {
        std::u16string value;
        while (end - file.Pos() >= 2)
        {
            const auto ch = file.U16();
            if (ch == 0)
                return Utf16ToUtf8(value);
            value += static_cast<char16_t>(ch);
        }
    }
    else
    {
        std::string value;
        while (file.Pos() < end)
        {
            const auto ch = file.U8();
            if (ch == 0)
                return EnsureUtf8(value);
            value += static_cast<char>(ch);
        }
    }
    throw Error(DUDI7_ERR_NOTFORMAT, "Unterminated Windows shortcut string");
}

class ShellLinkArchive : public Archive
{
  public:
    static auto Check(Reader &file) -> bool
    {
        file.Seek(0);
        if (file.Size() < HeaderSize + 4 || file.Size() > 16 * 1024 * 1024 || file.U32() != HeaderSize)
            return false;
        char clsid[16];
        file.ReadBuffer(clsid);
        constexpr char signature[]{1, 0x14, 2, 0, 0, 0, 0, 0, static_cast<char>(0xc0), 0, 0, 0, 0, 0, 0, 0x46};
        return Equals(clsid, std::string_view(signature, sizeof(signature)));
    }

    void Parse() override
    {
        Require(Check(*_stream));
        Reader &file = *_stream;
        const auto flags = file.U32();
        _report = "Windows shortcut\n\nLink flags\t" + std::to_string(flags) + '\n';
        constexpr std::array labels{"File attributes", "Creation FILETIME", "Access FILETIME", "Write FILETIME", "Target size",
                                    "Icon index", "Show command", "Hotkey"};
        for (size_t i = 0; i < labels.size(); ++i)
        {
            const auto value = i >= 1 && i <= 3 ? file.U64() : i == 7 ? file.U16() : file.U32();
            _report += std::string(labels[i]) + '\t' + std::to_string(value) + '\n';
        }
        _formatId = "SHELLLINK";
        _dirSeparator = "";
        _extractInternal = true;
        file.Seek(HeaderSize);
        Add("shortcut.txt", 0, 0);
        Add("header.bin", 0, HeaderSize, 1);
        if ((flags & 1) != 0)
        {
            const auto start = file.Pos();
            const int64_t bytes = file.U16();
            const auto end = file.Pos() + bytes;
            Require(end <= file.Size());
            _report += "\nShell target items\nOffset\tSize\tType byte\n";
            uint16_t size = 0;
            do
            {
                const auto item = file.Pos();
                Require(end - item >= 2);
                size = file.U16();
                if (size != 0)
                {
                    Require(size >= 3 && size <= end - item);
                    _report += std::to_string(item) + '\t' + std::to_string(size) + '\t' + std::to_string(file.U8()) + '\n';
                    file.Seek(item + size);
                }
            } while (size != 0);
            Require(file.Pos() == end);
            Add("target-items.bin", start, end - start, 1);
        }
        if ((flags & 2) != 0)
            ReadLinkInfo(file);

        constexpr std::array strings{"Description", "Relative path", "Working directory", "Arguments", "Icon location"};
        for (size_t i = 0; i < strings.size(); ++i)
        {
            if ((flags & (4U << i)) == 0)
                continue;
            const auto start = file.Pos();
            const auto count = file.U16();
            const bool wide = (flags & 0x80) != 0;
            const auto end = file.Pos() + count * (wide ? 2 : 1);
            Require(end <= file.Size());
            std::string value;
            if (wide)
            {
                std::u16string units;
                for (unsigned j = 0; j < count; ++j)
                    units += static_cast<char16_t>(file.U16());
                value = Utf16ToUtf8(units);
            }
            else if (count != 0)
            {
                value.resize(count);
                file.ReadBuffer(value.data(), value.size());
                value = EnsureUtf8(value);
            }
            _report += std::string(strings[i]) + '\t' + value + '\n';
            Add("string-" + std::to_string(i) + ".bin", start, end - start, 1);
        }

        const auto extraStart = file.Pos();
        while (true)
        {
            const auto offset = file.Pos();
            const int64_t length = file.U32();
            if (length == 0)
                break;
            Require(length >= 8 && length <= file.Size() - offset);
            _report += "Extra block\t" + std::to_string(file.U32()) + "\t" + std::to_string(length) + " bytes\n";
            file.Seek(offset + length);
        }
        Require(file.Pos() == file.Size());
        Add("extra-data.bin", extraStart, file.Size() - extraStart, 1);
        _entries.front().Size = static_cast<int64_t>(_report.size());
    }

    auto Extract(int64_t index, const Sink &sink) -> int32_t override
    {
        if (index == 0)
            return ExtractBytes(_report.data(), _report.size(), sink);
        return Archive::Extract(index, sink);
    }

  private:
    void ReadLinkInfo(Reader &file)
    {
        const auto start = file.Pos();
        const int64_t size = file.U32();
        const int64_t header = file.U32();
        Require(size <= file.Size() - start && header >= 28 && header <= size && (header == 28 || header >= 36));
        const auto end = start + size;
        const auto flags = file.U32();
        const auto volume = file.U32();
        const auto path = file.U32();
        const auto network = file.U32();
        const auto suffix = file.U32();
        const auto unicodePath = header >= 36 ? file.U32() : 0;
        const auto unicodeSuffix = header >= 36 ? file.U32() : 0;
        const auto describe = [this, &file](const char *label, int64_t base, int64_t limit, uint32_t offset, bool wide) {
            if (offset == 0)
                return;
            Require(offset < limit - base);
            file.Seek(base + offset);
            _report += std::string(label) + '\t' + BoundedString(file, limit, wide) + '\n';
        };
        _report += "\nLink information flags\t" + std::to_string(flags) + '\n';
        if (volume != 0)
        {
            Require(volume <= size - 16);
            file.Seek(start + volume);
            const int64_t volumeSize = file.U32();
            Require(volumeSize >= 16 && volumeSize <= size - volume);
            _report += "Drive type\t" + std::to_string(file.U32()) + '\n';
            _report += "Volume serial\t" + std::to_string(file.U32()) + '\n';
            const auto title = file.U32();
            if (title == 20)
            {
                Require(volumeSize >= 20);
                describe("Volume label", start + volume, start + volume + volumeSize, file.U32(), true);
            }
            else
                describe("Volume label", start + volume, start + volume + volumeSize, title, false);
        }
        describe("Local base path", start, end, unicodePath != 0 ? unicodePath : path, unicodePath != 0);
        if (network != 0)
        {
            Require(network <= size - 20);
            const auto base = start + network;
            file.Seek(base);
            const int64_t networkSize = file.U32();
            Require(networkSize >= 20 && networkSize <= end - base);
            _report += "Network flags\t" + std::to_string(file.U32()) + '\n';
            const auto share = file.U32();
            const auto device = file.U32();
            _report += "Network provider\t" + std::to_string(file.U32()) + '\n';
            Require(share <= 20 || networkSize >= 28);
            const auto unicodeShare = share > 20 ? file.U32() : 0;
            const auto unicodeDevice = share > 20 ? file.U32() : 0;
            describe("Network share", base, base + networkSize, unicodeShare != 0 ? unicodeShare : share, unicodeShare != 0);
            describe("Network device", base, base + networkSize, unicodeDevice != 0 ? unicodeDevice : device, unicodeDevice != 0);
        }
        describe("Path suffix", start, end, unicodeSuffix != 0 ? unicodeSuffix : suffix, unicodeSuffix != 0);
        file.Seek(end);
        Add("link-info.bin", start, size, 1);
    }

    std::string _report;
};
} // namespace

void RegisterShellLink()
{
    Register<ShellLinkArchive>("*.LNK", "Windows shortcut (*.LNK)");
}
} // namespace Dud
