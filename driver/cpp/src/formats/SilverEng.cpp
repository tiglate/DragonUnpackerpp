// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at http://mozilla.org/MPL/2.0/.

#include "Registry.h"

#include <array>

namespace Dud
{
namespace
{
constexpr int64_t HeaderSize = 32;
constexpr int64_t MaxDialogueSize = 16 * 1024 * 1024;

void Require(bool valid)
{
    if (!valid)
        throw Error(DUDI7_ERR_NOTFORMAT, "Invalid Silver dialogue data");
}

// Silver's dialogue loader (0x49fd80) XORs each byte with this repeating sequence.
void Decode(uint8_t *bytes, size_t size)
{
    uint8_t mask = 0x52;
    for (size_t i = 0; i < size; ++i)
    {
        bytes[i] ^= mask;
        mask = static_cast<uint8_t>(mask + 0x54);
    }
}

auto DisplayText(const std::string &text) -> std::string
{
    std::string result;
    for (unsigned char byte : text)
    {
        if (byte == '\r')
            result += '\n';
        else if (byte == '\f')
            result += "\n[Page break]\n";
        else if ((byte < 32 && byte != '\t' && byte != '\n') || byte == 127)
        {
            constexpr char hex[] = "0123456789abcdef";
            result += "\\x";
            result += hex[byte >> 4];
            result += hex[byte & 15];
        }
        else
            result += static_cast<char>(byte);
    }
    return EnsureUtf8(result);
}

auto ReadLabel(Reader &file) -> std::string
{
    return DisplayText(file.CString(static_cast<size_t>(file.Size() - file.Pos())));
}

// On disk, events and conversations precede the dialogue lines. The loader
// replaces several words with pointers and resolves the labels after reading
// the complete file. Preserve their original values and the stored order.
auto ReadGroups(Reader &file, uint32_t count, bool events) -> std::string
{
    const int headerWords = events ? 6 : 5;
    const int labels = events ? 2 : 1;
    Require(count <= (file.Size() - file.Pos()) / (4 * headerWords + labels));
    std::string text = events ? "Silver dialogue events\n" : "Silver dialogue conversations\n";
    for (uint32_t group = 0; group < count; ++group)
    {
        const auto offset = file.Pos();
        const auto references = file.U32();
        text += "\nRecord " + std::to_string(group) + " (offset " + std::to_string(offset) + ")\n";
        text += "References\t" + std::to_string(references) + "\nHeader words after count\t";
        for (int i = 1; i < headerWords; ++i)
        {
            if (i > 1)
                text += ", ";
            text += std::to_string(file.U32());
        }
        text += "\nName\t" + ReadLabel(file) + '\n';
        if (events)
            text += "Condition\t" + ReadLabel(file) + '\n';
        Require(references <= file.Size() - file.Pos());
        text += events ? "Conversation references\n" : "Line references\n";
        for (uint32_t i = 0; i < references; ++i)
            text += std::to_string(i) + '\t' + ReadLabel(file) + '\n';
    }
    return text;
}

class SilverEngArchive : public Archive
{
  public:
    static auto RequiresExtension() -> bool { return true; }

    static auto Check(Reader &file) -> bool
    {
        if (file.Size() < HeaderSize || file.Size() > MaxDialogueSize)
            return false;
        file.Seek(0);
        // The first decoded word gives the total file size, including the header.
        return (file.U32() ^ 0x4efaa652u) == file.Size();
    }

    void Parse() override
    {
        Require(Check(*_stream));
        _decoded.resize(static_cast<size_t>(_stream->Size()));
        _stream->Seek(0);
        _stream->ReadBuffer(_decoded.data(), _decoded.size());
        Decode(_decoded.data(), _decoded.size());

        Reader data(_decoded);
        const auto size = data.U32();
        const auto events = data.U32();
        const auto conversations = data.U32();
        const auto lines = data.U32();
        const auto font = data.U32();
        std::string header = "Silver dialogue file\n\nSize\t" + std::to_string(size) +
                             "\nEvents\t" + std::to_string(events) + "\nConversations\t" + std::to_string(conversations) +
                             "\nLines\t" + std::to_string(lines) + "\nSystem font flag\t" + std::to_string(font) +
                             "\nStored pointer words\t";
        const std::array pointers{data.U32(), data.U32(), data.U32()};
        header += std::to_string(pointers[0]) + ", " + std::to_string(pointers[1]) + ", " + std::to_string(pointers[2]) + '\n';

        const auto eventStart = data.Pos();
        auto eventText = ReadGroups(data, events, true);
        const auto conversationStart = data.Pos();
        auto conversationText = ReadGroups(data, conversations, false);
        const auto lineStart = data.Pos();
        Require(lines <= (data.Size() - lineStart) / 5);
        std::string lineText = "Silver dialogue lines\n";
        for (uint32_t line = 0; line < lines; ++line)
        {
            const auto offset = data.Pos();
            const auto token = ReadLabel(data);
            const auto speaker = ReadLabel(data);
            const auto colour = ReadLabel(data);
            const auto animation = ReadLabel(data);
            const auto text = ReadLabel(data);
            lineText += '\n' + token + " (offset " + std::to_string(offset) + ")\n";
            lineText += "Speaker\t" + speaker + "\nColour token\t" + colour + "\nAnimation\t" + animation + '\n';
            lineText += text + '\n';
        }
        Require(data.Pos() == data.Size());

        _formatId = "SILVERENG";
        _dirSeparator = "/";
        _extractInternal = true;
        _reports = {std::move(header), std::move(eventText), std::move(conversationText), std::move(lineText)};
        Add("header.txt", 0, _reports[0].size());
        Add("events.txt", 0, _reports[1].size());
        Add("conversations.txt", 0, _reports[2].size());
        Add("dialogue.txt", 0, _reports[3].size());
        Add("deobfuscated.bin", 0, size, 4);
        Add("chunks/header.bin", 0, eventStart, 1);
        Add("chunks/events.bin", eventStart, conversationStart - eventStart, 2);
        Add("chunks/conversations.bin", conversationStart, lineStart - conversationStart, 3);
        Add("chunks/lines.bin", lineStart, size - lineStart, 4);
    }

    auto Extract(int64_t index, const Sink &sink) -> int32_t override
    {
        if (index < static_cast<int64_t>(_reports.size()))
        {
            const auto &text = _reports[static_cast<size_t>(index)];
            return ExtractBytes(text.data(), text.size(), sink);
        }
        const auto &entry = _entries[static_cast<size_t>(index)];
        return ExtractBytes(_decoded.data() + entry.Offset, entry.Size, sink);
    }

  private:
    std::array<std::string, 4> _reports;
    std::vector<uint8_t> _decoded;
};
} // namespace

void RegisterSilverEng()
{
    Register<SilverEngArchive>("*.ENG", "Silver English dialogue (*.ENG)");
}
} // namespace Dud
