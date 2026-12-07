// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at http://mozilla.org/MPL/2.0/.

#include "Registry.h"
#include "codecs/SilverScript.h"

#include <optional>
#include <string_view>

namespace Dud
{
namespace
{
struct ScriptLayout
{
    int64_t Base;
    int64_t EntryCount;
    int64_t Code;
    int64_t Entries;
    int64_t DataSize;
    int64_t Data;
    int64_t RelocationCount;
    int64_t Relocations;
};

// The Steam executable's loader (0x4cf810) skips a leading word. Its relocator
// (0x4cefc0) uses offsets relative to the remaining image. The installed
// bigswamp/swampy.sct contains the same image without that leading word.
auto ReadLayout(Reader &file, int64_t base) -> std::optional<ScriptLayout>
{
    if (file.Size() < base + 32 || (file.Size() % 4) != 0)
        return std::nullopt;

    file.Seek(base);
    const int64_t count = file.U32();
    const int64_t code = file.U32();
    const int64_t entries = file.U32();
    const int64_t dataSize = file.U32();
    const int64_t data = file.U32();
    const int64_t relocCount = file.U32();
    const int64_t relocations = file.U32();
    const int64_t imageSize = file.U32();

    if (imageSize != file.Size() - base || code != 32 || count == 0 || entries <= code ||
        entries % 4 != 0 || dataSize % 4 != 0 || entries + count * 4 != data ||
        data + dataSize != relocations || relocations + relocCount * 4 != imageSize)
        return std::nullopt;

    file.Seek(base + entries);
    for (int64_t i = 0; i < count; ++i)
        if (file.U32() >= (entries - code) / 4)
            return std::nullopt;

    file.Seek(base + relocations);
    for (int64_t i = 0; i < relocCount; ++i)
    {
        const uint32_t relocation = file.U32();
        const int64_t segmentSize = (relocation & 0x80000000) ? dataSize : entries - code;
        if ((relocation & 0x3fffffff) >= segmentSize / 4)
            return std::nullopt;
    }
    return ScriptLayout{base, count, base + code, base + entries, dataSize, base + data,
                        relocCount, base + relocations};
}

auto FindLayout(Reader &file) -> std::optional<ScriptLayout>
{
    if (auto layout = ReadLayout(file, 4))
        return layout;
    return ReadLayout(file, 0);
}

template <typename T> auto ReadSection(Reader &file, int64_t offset, int64_t size) -> std::vector<T>
{
    std::vector<T> bytes(static_cast<std::size_t>(size) / sizeof(T));
    file.Seek(offset);
    if (!bytes.empty())
        file.ReadBuffer(bytes.data(), static_cast<std::size_t>(size));
    return bytes;
}

auto DescribeHeader(Reader &file, const ScriptLayout &layout) -> std::string
{
    std::string text = "Silver script header\n\n";
    if (layout.Base != 0)
    {
        file.Seek(0);
        text += "Leading word\t" + std::to_string(file.U32()) + "\n";
    }
    text += "Script image offset\t" + std::to_string(layout.Base) + " bytes\n";
    text += "Script image size\t" + std::to_string(file.Size() - layout.Base) + " bytes\n";
    text += "Entry points\t" + std::to_string(layout.EntryCount) + "\n";
    text += "Relocations\t" + std::to_string(layout.RelocationCount) + "\n";
    text += "\nSection        File offset  Size in bytes\n";
    const auto row = [&text](std::string_view name, int64_t offset, int64_t size) {
        const auto number = std::to_string(offset);
        text.append(name).append(15 - name.size(), ' ');
        text.append(number).append(13 - number.size(), ' ');
        text += std::to_string(size) + "\n";
    };
    row("Header", 0, layout.Code);
    row("Bytecode", layout.Code, layout.Entries - layout.Code);
    row("Entry points", layout.Entries, layout.EntryCount * 4);
    row("Data", layout.Data, layout.DataSize);
    row("Relocations", layout.Relocations, layout.RelocationCount * 4);
    return text;
}

class SilverSctArchive : public Archive
{
  public:
    static auto RequiresExtension() -> bool { return true; }
    static auto Check(Reader &file) -> bool { return FindLayout(file).has_value(); }

    void Parse() override
    {
        const auto layout = FindLayout(*_stream);
        if (!layout)
            Fail(DUDI7_ERR_NOTFORMAT, "Invalid Silver SCT layout");

        _formatId = "SILVERSCT";
        _dirSeparator = "/";
        _extractInternal = true;
        int64_t scriptView = 0, dataView = 0, entriesView = 0, relocationsView = 0;
        if (_stream->Size() <= 1024 * 1024)
        {
            const auto code = ReadSection<uint32_t>(*_stream, layout->Code, layout->Entries - layout->Code);
            const auto data = ReadSection<uint8_t>(*_stream, layout->Data, layout->DataSize);
            const auto entries = ReadSection<uint32_t>(*_stream, layout->Entries, layout->EntryCount * 4);
            const auto relocations = ReadSection<uint32_t>(*_stream, layout->Relocations, layout->RelocationCount * 4);
            auto decoded = DecodeSilverScript(code, data, entries, relocations);
            if (!decoded.Animations.empty())
                AddText("animations.txt", std::move(decoded.Animations));
            scriptView = AddText("script.txt", std::move(decoded.Script));
            dataView = AddText("data.txt", std::move(decoded.Data));
            entriesView = AddText("decoded/entry-points.txt", std::move(decoded.EntryPoints));
            relocationsView = AddText("decoded/relocations.txt", std::move(decoded.Relocations));
        }
        else
        {
            AddText("script.txt", "Silver compiled script\n\nThis file exceeds the disassembly size limit.\n"
                                  "The original sections are available for extraction.\n");
        }

        const auto headerView = AddText("decoded/header.txt", DescribeHeader(*_stream, *layout));
        // DataX stores the one-based index of the text preview (0 for raw preview).
        Add("header.bin", 0, layout->Base + 32, headerView);
        Add("bytecode.bin", layout->Code, layout->Entries - layout->Code, scriptView);
        Add("entry-points.bin", layout->Entries, layout->EntryCount * 4, entriesView);
        Add("data.bin", layout->Data, layout->DataSize, dataView);
        Add("relocations.bin", layout->Relocations, layout->RelocationCount * 4, relocationsView);
    }

    auto Extract(int64_t index, const Sink &sink) -> int32_t override
    {
        if (static_cast<std::size_t>(index) < _text.size())
        {
            const auto &text = _text[static_cast<std::size_t>(index)];
            return ExtractBytes(text.data(), text.size(), sink);
        }
        return Archive::Extract(index, sink);
    }

  private:
    auto AddText(const std::string &name, std::string text) -> int64_t
    {
        Add(name, 0, text.size());
        _text.push_back(std::move(text));
        return static_cast<int64_t>(_text.size());
    }

    std::vector<std::string> _text;
};
} // namespace

void RegisterSilverSct()
{
    Register<SilverSctArchive>("*.SCT", "Silver compiled script (*.SCT)");
}
} // namespace Dud
