// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at http://mozilla.org/MPL/2.0/.

#include "SilverScript.h"

#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <cstring>
#include <iterator>
#include <map>
#include <optional>
#include <string_view>

namespace Dud
{
namespace
{
constexpr unsigned MaxNesting = 48;
constexpr std::size_t MaxString = 120;
constexpr uint32_t DataSource = 0x80000000;
constexpr uint32_t DataTarget = 0x40000000;
constexpr uint32_t WordOffsetMask = 0x3fffffff;

auto Hex(uint32_t number) -> std::string
{
    std::array<char, 8> buffer;
    const auto result = std::to_chars(buffer.data(), buffer.data() + buffer.size(), number, 16);
    return "0x" + std::string(buffer.data(), result.ptr);
}

auto Signed(uint32_t number) -> std::string
{
    return std::to_string(std::bit_cast<int32_t>(number));
}

struct Address
{
    bool Data;
    uint64_t Offset;
};

auto Label(Address address) -> std::string
{
    return std::string(address.Data ? "data+" : "code+") +
           (address.Offset <= UINT32_MAX ? Hex(static_cast<uint32_t>(address.Offset)) : std::to_string(address.Offset));
}

struct InvalidInstruction
{
};

void Require(bool valid)
{
    if (!valid)
        throw InvalidInstruction{};
}

struct Cursor
{
    std::span<const uint32_t> Code;
    std::size_t Position;
    std::size_t End;

    auto Take() -> uint32_t
    {
        Require(Position < End);
        return Code[Position++];
    }

    void Skip(std::size_t words)
    {
        Require(words <= End - Position);
        Position += words;
    }
};

struct Expression
{
    std::string Text;
    std::optional<Address> Pointer;
};

class Decoder
{
  public:
    Decoder(std::span<const uint32_t> code, std::span<const uint8_t> data, std::span<const uint32_t> relocations)
        : _code(code), _data(data)
    {
        // The two high bits select the source and target sections (0x4cefc0).
        for (const auto word : relocations)
        {
            const uint32_t source = (word & WordOffsetMask) * 4;
            const bool fromData = (word & DataSource) != 0;
            const auto value = fromData ? DataWord(source)
                                        : (source / 4 < _code.size() ? std::optional<uint32_t>(_code[source / 4]) : std::nullopt);
            if (value)
            {
                auto &references = fromData ? _dataReferences : _codeReferences;
                references.emplace(source, Address{(word & DataTarget) != 0, *value * 4ULL});
            }
        }
    }

    auto Decode(std::span<const uint32_t> entries) -> SilverScriptText
    {
        std::string entryPoints = "Entry points (byte offsets in bytecode.bin)\n\n"
                                  "Entry\tOffset\n";
        for (std::size_t i = 0; i < entries.size(); ++i)
        {
            entryPoints += std::to_string(i) + "\t" + std::to_string(entries[i] * 4ULL) + "\n";
            auto &name = _entryLabels[entries[i]];
            if (!name.empty())
                name += ", ";
            name += "entry " + std::to_string(i);
        }
        _script = "Silver script disassembly\n\n" + entryPoints +
                  "\nInstructions\nNative calls are shown by their engine IDs.\n\n";
        std::size_t previous = 0;
        for (auto it = _entryLabels.begin(); it != _entryLabels.end(); ++it)
        {
            const auto [start, label] = *it;
            if (start >= _code.size())
                break;
            if (start < previous)
                continue; // This entry starts inside an earlier block (as in black_in.sct).
            if (previous < start)
            {
                Cursor gap{_code, previous, start};
                RawWords(gap, 1);
            }
            const auto next = std::next(it);
            std::size_t end = next == _entryLabels.end() ? _code.size() : next->first;
            if (_code[start] == 0xfffffffc && _code.size() - start >= 2)
            {
                const std::size_t length = _code[start + 1];
                if (length >= 2 && length <= _code.size() - start)
                    end = start + length;
            }
            _script += label + " (" + CodeLabel(start) + ")\n";
            Cursor cursor{_code, start, end};
            DecodeBlock(cursor, 1);
            if (cursor.Position < end)
                RawWords(cursor, 1);
            _script += "\n";
            previous = end;
        }
        if (previous < _code.size())
        {
            Cursor gap{_code, previous, _code.size()};
            RawWords(gap, 1);
        }

        auto relocations = DescribeRelocations();
        std::string data = "Silver script data\n";
        AppendDataWords(data);
        if (!_codeReferences.empty() || !_dataReferences.empty())
            data += "\n" + relocations;
        return {std::move(_script), std::move(data), DescribeAnimations(), std::move(entryPoints), std::move(relocations)};
    }

  private:
    using References = std::map<uint32_t, Address>;

    auto DataWord(uint64_t offset) const -> std::optional<uint32_t>
    {
        if (offset > _data.size() || _data.size() - offset < 4)
            return std::nullopt;
        uint32_t word;
        std::memcpy(&word, _data.data() + offset, sizeof word);
        return word;
    }

    auto DataString(uint64_t offset) const -> std::string_view
    {
        if (offset >= _data.size())
            return {};
        const auto bytes = _data.subspan(static_cast<std::size_t>(offset));
        for (std::size_t i = 0; i < bytes.size() && i <= MaxString; ++i)
        {
            const auto c = bytes[i];
            if (c == 0)
                return {reinterpret_cast<const char *>(bytes.data()), i};
            if (c < 0x20 || c > 0x7e)
                break;
        }
        return {};
    }

    auto DescribeAddress(Address address) const -> std::string
    {
        std::string text = Label(address);
        if (address.Data)
        {
            if (const auto candidate = DataString(address.Offset); candidate.size() >= 3)
            {
                text += " (\"";
                for (char c : candidate)
                {
                    if (c == '\\' || c == '"')
                        text += '\\';
                    text += c;
                }
                text += "\")";
            }
        }
        return text;
    }

    auto ReadReference(Cursor &cursor) const -> Expression
    {
        const auto word = static_cast<uint32_t>(cursor.Position * 4);
        const uint32_t value = cursor.Take();
        const auto relocation = _codeReferences.find(word);
        if (relocation != _codeReferences.end())
            return {DescribeAddress(relocation->second), relocation->second};
        return {Hex(value), {}};
    }

    static auto CodeLabel(std::size_t position) -> std::string
    {
        return Label({false, position * 4ULL});
    }

    void Line(std::size_t position, unsigned indent, std::string_view text)
    {
        _script += CodeLabel(position) + "  " + std::string(indent * 2, ' ') + std::string(text) + "\n";
    }

    void RawWords(Cursor &cursor, unsigned indent)
    {
        while (cursor.Position < cursor.End)
        {
            const auto start = cursor.Position;
            std::string words = ".words";
            for (unsigned i = 0; i < 8 && cursor.Position < cursor.End; ++i)
                words += " " + ReadReference(cursor).Text;
            Line(start, indent, words);
        }
    }

    // Expression tokens and operators come from 0x4cf400, 0x4cf1f0 and 0x4cf260.
    auto ReadExpression(Cursor &cursor, unsigned depth) -> Expression
    {
        Require(depth < MaxNesting && cursor.Take() == 0xfffffffd);
        const uint32_t count = cursor.Take();
        Require(count <= (cursor.End - cursor.Position) / 2);
        Expression result;
        for (uint32_t i = 0; i < count; ++i)
        {
            const uint32_t type = cursor.Take();
            const uint32_t value = cursor.Take();
            Expression token;
            switch (type)
            {
            case 0:
                token = ReadOperand(cursor, value & 0xffff, depth + 1);
                if (const auto modifier = value & 0xffff0000; modifier != 0)
                {
                    const char *prefix = modifier == 0x80000000 ? "-" : modifier == 0x40000000 ? "~" :
                                         modifier == 0x20000000 ? "!" : "?";
                    token = {prefix + token.Text, {}};
                }
                break;
            case 1:
                token.Text = value == 14 ? "int" : "keyword[" + std::to_string(value) + "]";
                break;
            case 2:
                token.Text = Signed(value);
                break;
            case 3:
            {
                constexpr std::array operators{"op[0]", "+", "-", "*", "/", "%", "|", "&", "^", "<<", ">>"};
                Require(value < operators.size());
                token.Text = operators[value];
                break;
            }
            case 4:
            {
                constexpr std::array operators{"<=", ">=", "==", "!=", "<", ">"};
                Require(value < operators.size());
                token.Text = operators[value];
                break;
            }
            case 6:
            {
                constexpr std::array operators{"&& ", "|| ", "!"};
                Require(value < operators.size());
                token.Text = std::string(operators[value]) + "(" + ReadExpression(cursor, depth + 1).Text + ")";
                break;
            }
            default:
                throw InvalidInstruction{};
            }
            if (i != 0)
                result.Text += " ";
            result.Text += token.Text;
            if (count == 1)
                result.Pointer = token.Pointer;
        }
        return result;
    }

    auto ReadCall(Cursor &cursor, unsigned depth) -> std::string
    {
        const auto function = cursor.Take();
        const auto count = cursor.Take();
        Require(count <= 4);
        std::string text = "native[" + std::to_string(function) + "](";
        for (uint32_t i = 0; i < count; ++i)
        {
            if (i != 0)
                text += ", ";
            text += ReadExpression(cursor, depth + 1).Text;
        }
        return text + ")";
    }

    auto ReadOperand(Cursor &cursor, uint32_t kind, unsigned depth) -> Expression
    {
        switch (kind)
        {
        case 2:
        case 4:
        {
            const auto object = cursor.Take();
            const auto field = cursor.Take();
            const auto width = cursor.Take();
            if (kind == 2)
            {
                const std::string global = field == 15 ? "animation_list" : field == 69 ? "animation_slots" :
                                           "global[" + std::to_string(field) + "]";
                return {global + ":" + std::to_string(width), {}};
            }
            return {"object[" + std::to_string(object) + "].field[" + Hex(field) + "]:" + std::to_string(width), {}};
        }
        case 3:
            return {ReadCall(cursor, depth), {}};
        case 5:
        {
            const auto address = ReadReference(cursor);
            return {address.Text + "[" + ReadExpression(cursor, depth + 1).Text + "]", {}};
        }
        case 6:
            return {"*(" + ReadReference(cursor).Text + ")", {}};
        case 7:
            return ReadReference(cursor);
        case 8:
        {
            const auto function = cursor.Take();
            cursor.Skip(1);
            return {"&native[" + std::to_string(function) + "]", {}};
        }
        case 9:
        {
            const auto address = ReadReference(cursor);
            return {"(*(" + address.Text + "))[" + std::to_string(cursor.Take()) + "]", {}};
        }
        default:
            throw InvalidInstruction{};
        }
    }

    // Statement dispatch and block lengths come from 0x4cf990.
    void DecodeBlock(Cursor &outer, unsigned depth)
    {
        const auto start = outer.Position;
        Cursor block = outer;
        try
        {
            Require(depth < MaxNesting && block.Take() == 0xfffffffc);
            const auto length = block.Take();
            Require(length >= 2 && (length <= outer.End - start || depth == 1));
            block.End = start + std::min<std::size_t>(length, outer.End - start);
            if (length > outer.End - start)
                Line(start, depth, "Declared block extends past this entry. Listing stops at the entry boundary.");
            outer.Position = block.End;
        }
        catch (const InvalidInstruction &)
        {
            Line(start, depth, "Undecoded block");
            RawWords(outer, depth);
            return;
        }

        if (depth > 1)
        {
            if (const auto entry = _entryLabels.find(static_cast<uint32_t>(start)); entry != _entryLabels.end())
                Line(start, depth, entry->second);
        }
        Line(start, depth, "{");
        while (block.Position < block.End)
        {
            const auto current = block.Position;
            try
            {
                Statement(block, depth + 1);
            }
            catch (const InvalidInstruction &)
            {
                block.Position = current;
                Line(current, depth + 1, "Undecoded instruction or operand");
                RawWords(block, depth + 1);
            }
        }
        Line(block.End, depth, "}");
    }

    void Statement(Cursor &cursor, unsigned depth)
    {
        const auto start = cursor.Position;
        if (cursor.Code[start] == 0xfffffffc)
        {
            DecodeBlock(cursor, depth);
            return;
        }
        const auto type = cursor.Take();
        const auto operation = cursor.Take();
        if (type == 0)
        {
            if (operation == 1)
            {
                Line(start, depth, "call entry " + std::to_string(cursor.Take()));
                return;
            }
            if (operation == 3)
            {
                Line(start, depth, ReadCall(cursor, depth));
                return;
            }
            Require(operation == 2 || operation == 4 || operation == 5 || operation == 6 || operation == 9);
            const auto target = ReadOperand(cursor, operation, depth);
            Require(cursor.Take() == 7);
            const auto assignment = cursor.Take();
            // Assignment operations come from 0x4cf8d0.
            constexpr std::array operators{"++", "--", " = ", " += ", " -= ", " |= ", " &= "};
            Require(assignment < operators.size());
            const auto value = assignment >= 2 ? ReadExpression(cursor, depth) : Expression{};
            Line(start, depth, target.Text + operators[assignment] + value.Text);
            if (depth == 2 && value.Pointer && value.Pointer->Data && assignment == 2)
            {
                if (target.Text == "animation_list:4")
                    _animationList = value.Pointer->Offset;
                if (target.Text == "animation_slots:4")
                    _animationSlots = value.Pointer->Offset;
            }
            return;
        }

        Require(type == 1);
        switch (operation)
        {
        case 0:
        case 7:
            Line(start, depth, std::string(operation == 0 ? "if (" : "while (") + ReadExpression(cursor, depth).Text + ")");
            DecodeBlock(cursor, depth);
            break;
        case 1:
            Line(start, depth, "else");
            DecodeBlock(cursor, depth);
            break;
        case 2:
            Line(start, depth, "return");
            break;
        case 8:
            Line(start, depth, "break");
            break;
        case 9:
        {
            const auto cases = cursor.Take();
            const auto fallback = cursor.Take();
            Require(cases <= 64 && cursor.End - cursor.Position >= 128);
            const auto values = cursor.Position;
            cursor.Skip(128);
            Line(start, depth, "switch (" + ReadExpression(cursor, depth).Text + ")");
            for (uint32_t i = 0; i < cases; ++i)
                Line(start, depth + 1, "case " + Signed(cursor.Code[values + i]) + " -> " +
                                     Label({false, start * 4ULL + cursor.Code[values + 64 + i]}));
            if (fallback != UINT32_MAX)
                Line(start, depth + 1, "default -> " + Label({false, start * 4ULL + fallback}));
            DecodeBlock(cursor, depth);
            break;
        }
        default:
            throw InvalidInstruction{};
        }
    }

    auto DescribeRelocations() const -> std::string
    {
        std::string text = "Silver script relocations\n\n";
        if (_codeReferences.empty() && _dataReferences.empty())
            return text + "No relocations.\n";

        text += "Source    Byte offset  Target    Resolved address\n";
        const auto row = [this, &text](std::string_view source, uint32_t offset, Address target) {
            const auto number = std::to_string(offset);
            const std::string_view section = target.Data ? "data" : "bytecode";
            text.append(source).append(10 - source.size(), ' ');
            text.append(number).append(13 - number.size(), ' ');
            text.append(section).append(10 - section.size(), ' ');
            text += DescribeAddress(target) + "\n";
        };
        for (const auto &[offset, target] : _codeReferences)
            row("bytecode", offset, target);
        for (const auto &[offset, target] : _dataReferences)
            row("data", offset, target);

        return text;
    }

    void AppendDataWords(std::string &text) const
    {
        if (_data.empty())
        {
            text += "\nData section is empty.\n";
            return;
        }

        text += "\nData words (signed decimal or relocated reference)\n";
        for (uint32_t offset = 0; offset + 4 <= _data.size(); offset += 4)
        {
            const auto reference = _dataReferences.find(offset);
            const auto value = *DataWord(offset);
            text += Label({true, offset}) + "  " +
                    (reference != _dataReferences.end() ? DescribeAddress(reference->second) : Signed(value)) + "\n";
        }
    }

    auto AnimationName(uint32_t offset) const -> std::string_view
    {
        const auto it = _dataReferences.find(offset);
        if (it == _dataReferences.end() || !it->second.Data)
            return {};
        const auto name = DataString(it->second.Offset);
        if (!std::ranges::all_of(name, [](char c) {
                return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
            }))
            return {};
        return name;
    }

    auto DescribeAnimations() const -> std::string
    {
        if (!_animationList || !_animationSlots || *_animationList >= _data.size() ||
            *_animationSlots > _data.size() || _data.size() - *_animationSlots < 140 * 4)
            return {};

        // The native loader at 0x48e2e0 walks 20-byte records terminated by a
        // null name, then a 140-entry table of pointers to alternate records.
        std::string animations = "Silver animation catalog\n\n"
                                 "Number  Animation        Event frame  Turn duration  Sound ID\n";
        unsigned index = 0;
        uint32_t offset = static_cast<uint32_t>(*_animationList);
        for (;; ++index, offset += 20)
        {
            const auto name = AnimationName(offset);
            if (name.empty())
                break;
            if (!DataWord(offset + 16))
                return {};
            const auto number = std::to_string(index);
            animations += number + std::string(8 - number.size(), ' ') +
                          std::string(name) + ".anm" + std::string(17 - std::min<std::size_t>(17, name.size() + 4), ' ') +
                          Signed(*DataWord(offset + 8)) + "            " +
                          Signed(*DataWord(offset + 12)) + "              " + Signed(*DataWord(offset + 16)) + "\n";
        }
        if (index == 0 || DataWord(offset) != 0 || _dataReferences.contains(offset))
            return {};

        animations += "\nAlternate animation slots\n\nSlot  Animation        Record\n";
        for (unsigned slot = 0; slot < 140; ++slot)
        {
            const uint32_t field = static_cast<uint32_t>(*_animationSlots) + slot * 4;
            const auto record = _dataReferences.find(field);
            if (record == _dataReferences.end())
            {
                if (DataWord(field) != 0)
                    return {};
                continue;
            }
            if (!record->second.Data || record->second.Offset > _data.size() ||
                _data.size() - record->second.Offset < 12)
                return {};
            const auto name = AnimationName(static_cast<uint32_t>(record->second.Offset) + 4);
            if (name.empty())
                return {};
            const auto number = std::to_string(slot);
            animations += number + std::string(6 - number.size(), ' ') + std::string(name) + ".anm" +
                          std::string(17 - std::min<std::size_t>(17, name.size() + 4), ' ') + Label(record->second) + "\n";
        }
        return animations;
    }

    std::span<const uint32_t> _code;
    std::span<const uint8_t> _data;
    References _codeReferences;
    References _dataReferences;
    std::map<uint32_t, std::string> _entryLabels;
    std::optional<uint64_t> _animationList;
    std::optional<uint64_t> _animationSlots;
    std::string _script;
};
} // namespace

auto DecodeSilverScript(std::span<const uint32_t> code, std::span<const uint8_t> data,
                        std::span<const uint32_t> entries, std::span<const uint32_t> relocations) -> SilverScriptText
{
    return Decoder(code, data, relocations).Decode(entries);
}
} // namespace Dud
