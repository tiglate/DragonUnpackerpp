// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at http://mozilla.org/MPL/2.0/.

// Windows programs and libraries (PE32 and PE32+): a report of the structure (sections, imports, exports, resources) and the
// embedded resources. The bitmaps, icons and cursors get the headers that their files have; the other resources are raw.
// Nothing is executed. Layout: "PE Format" of the Microsoft documentation.

#include "PathUtil.h"
#include "Registry.h"

#include <algorithm>
#include <array>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <tuple>

namespace Dud
{
namespace
{
constexpr uint32_t MaxSections = 96;
constexpr size_t MaxNames = 65536;    // of imports and of exports
constexpr size_t MaxResources = 65536;
constexpr int64_t MaxHeaderImage = 64 * 1024 * 1024; // a picture that gets a header
constexpr uint32_t Bitmap = 2, Icon = 3, Cursor = 1, GroupCursor = 12, GroupIcon = 14;

auto Quote(const std::string &text) -> std::string
{
    static const char hex[] = "0123456789abcdef";
    std::string out = "\"";
    for (const char c : EnsureUtf8(text))
    {
        const auto u = static_cast<unsigned char>(c);
        if (c == '"' || c == '\\')
            (out += '\\') += c;
        else if (u < 32 || u == 127)
            ((out += "\\u00") += hex[u >> 4]) += hex[u & 15];
        else
            out += c;
    }
    return out + '"';
}

class PeModuleArchive : public Archive
{
  public:
    static auto RequiresExtension() -> bool
    {
        return true;
    }

    static auto Check(Reader &file) -> bool
    {
        if (file.Size() < 0x100 || !StartsWith(file, "MZ"))
            return false;
        file.Seek(0x3C);
        const int64_t header = file.U32();
        if (header < 0x40 || header > file.Size() - 0x78)
            return false;
        file.Seek(header);
        if (file.U32() != 0x4550) // "PE", two zeros
            return false;
        file.Skip(2);
        const uint32_t sections = file.U16();
        file.Skip(12);
        const uint32_t optional = file.U16();
        file.Skip(2);
        const uint32_t magic = file.U16();
        return sections > 0 && sections <= MaxSections && ((magic == 0x10B && optional >= 96) || (magic == 0x20B && optional >= 112)) &&
               header + 24 + optional + int64_t{sections} * 40 <= file.Size();
    }

    void Parse() override
    {
        _formatId = "PEMODULE";
        _dirSeparator = "/";
        _extractInternal = true;
        ReadHeaders();
        Add("module.json", 0, 0); // its size is known at the end
        for (const auto &section : _sections)
            if (section.Size > 0)
                Add("sections/" + SafeName(section.Name), section.Offset, section.Size);
        std::ostringstream report;
        report << "{\n  \"format\": \"PE\",\n  \"machine\": " << _machine << ",\n  \"bits\": " << (_wide ? 64 : 32) << ",\n  \"library\": "
               << ((_characteristics & 0x2000) ? "true" : "false") << ",\n  \"timeStamp\": " << _time << ",\n  \"subsystem\": " << _subsystem
               << ",\n  \"entryPoint\": " << _entry << ",\n  \"sections\": [";
        for (size_t i = 0; i < _sections.size(); ++i)
        {
            const auto &s = _sections[i];
            report << (i ? "," : "") << "\n    {\"name\": " << Quote(s.Name) << ", \"address\": " << s.Address << ", \"virtualSize\": " << s.VirtualSize
                   << ", \"offset\": " << s.Offset << ", \"size\": " << s.Size << ", \"flags\": " << s.Flags << '}';
        }
        report << "\n  ],\n  \"exports\": [";
        ReadTable("exports", [&] { ReadExports(report); });
        report << "\n  ],\n  \"imports\": [";
        ReadTable("imports", [&] { ReadImports(report); });
        report << "\n  ],\n  \"resources\": [";
        ReadTable("resources", [&] { ReadResources(report); });
        report << "\n  ],\n  \"damagedTables\": [";
        for (size_t i = 0; i < _damaged.size(); ++i)
            report << (i ? ", " : "") << Quote(_damaged[i]);
        report << "]\n}\n";
        _report = std::move(report).str();
        _entries[0].Size = static_cast<int64_t>(_report.size());
    }

    auto Extract(int64_t index, const Sink &sink) -> int32_t override
    {
        if (index == 0)
            return ExtractBytes(_report.data(), static_cast<int64_t>(_report.size()), sink);
        const auto made = _made.find(index);
        if (made == _made.end())
            return Archive::Extract(index, sink);
        // the parts of the file after a header that is made here
        std::vector<uint8_t> data = made->second.Head;
        for (const auto &[offset, size] : made->second.Parts)
        {
            const auto at = data.size();
            data.resize(at + static_cast<size_t>(size));
            _stream->Seek(offset);
            _stream->ReadBuffer(data.data() + at, static_cast<size_t>(size));
        }
        return ExtractBytes(data.data(), static_cast<int64_t>(data.size()), sink);
    }

  private:
    struct Section
    {
        std::string Name;
        uint32_t Address, VirtualSize;
        int64_t Offset, Size; // in the file
        uint32_t Flags;
    };
    struct Made
    {
        std::vector<uint8_t> Head;
        std::vector<std::pair<int64_t, int64_t>> Parts; // offset and size
    };
    struct Resource
    {
        std::string Type, Name;
        uint32_t TypeId = 0, Id = 0, Language = 0; // the numbers: 0 for the ones that have a name
        int64_t Offset = 0, Size = 0;
    };
    using Pictures = std::map<std::tuple<uint32_t, uint32_t, uint32_t>, const Resource *>; // by type, number and language

    // The names of the sections and resources can hold anything
    static auto SafeName(const std::string &name) -> std::string
    {
        std::string out = name.empty() ? "unnamed" : name;
        for (auto &c : out)
            if (c == '/' || c == '\\' || static_cast<unsigned char>(c) < 32)
                c = '_';
        return out;
    }

    void ReadHeaders()
    {
        auto &f = *_stream;
        f.Seek(0x3C);
        const int64_t header = f.U32();
        f.Seek(header + 4);
        _machine = f.U16();
        const uint32_t count = f.U16();
        _time = f.U32();
        f.Skip(8);
        const uint32_t optional = f.U16();
        _characteristics = f.U16();
        _wide = f.U16() == 0x20B;
        f.Seek(header + 24 + 16);
        _entry = f.U32();
        f.Seek(header + 24 + 68);
        _subsystem = f.U16();
        const int64_t directories = header + 24 + (_wide ? 108 : 92);
        f.Seek(directories);
        const uint32_t available = std::min<uint32_t>(f.U32(), (optional - (_wide ? 112 : 96)) / 8);
        for (uint32_t i = 0; i < std::min<uint32_t>(available, 3); ++i)
            _directories[i] = f.U32(), f.Skip(4);
        f.Seek(header + 24 + optional);
        for (uint32_t i = 0; i < count; ++i)
        {
            char name[8];
            f.ReadBuffer(name);
            Section s{ZString(name), 0, 0, 0, 0, 0};
            s.VirtualSize = f.U32();
            s.Address = f.U32();
            s.Size = f.U32();
            s.Offset = f.U32();
            f.Skip(12);
            s.Flags = f.U32();
            // the part that is in the file: a truncated file is still listed
            s.Offset = std::min(s.Offset, f.Size());
            s.Size = std::min(s.Size, f.Size() - s.Offset);
            _sections.push_back(std::move(s));
        }
    }

    // The place in the file of an address; Error when it is not stored
    auto Place(uint32_t address, int64_t size = 1) const -> int64_t
    {
        for (const auto &s : _sections)
            if (address >= s.Address && address - s.Address < s.Size && size <= s.Size - (address - s.Address))
                return s.Offset + (address - s.Address);
        Fail(DUDI7_ERR_NOTFORMAT, "PE address outside the file");
    }

    auto Text(uint32_t address) -> std::string
    {
        _stream->Seek(Place(address));
        return _stream->CString(4096);
    }

    // A damaged table does not hide the others
    template <typename Read> void ReadTable(const char *name, const Read &read)
    {
        try
        {
            read();
        }
        catch (const Error &)
        {
            _damaged.emplace_back(name);
        }
        catch (const ReadError &)
        {
            _damaged.emplace_back(name);
        }
    }

    void ReadExports(std::ostringstream &report)
    {
        if (_directories[0] == 0)
            return;
        _stream->Seek(Place(_directories[0], 40) + 16);
        const uint32_t base = _stream->U32();
        _stream->Skip(4);
        const uint32_t names = _stream->U32();
        _stream->Skip(4);
        const uint32_t nameTable = _stream->U32(), ordinalTable = _stream->U32();
        if (names == 0)
            return;
        if (names > MaxNames)
            Fail(DUDI7_ERR_NOTFORMAT, "Too many exports");
        const auto nameAt = Place(nameTable, int64_t{names} * 4), ordinalAt = Place(ordinalTable, int64_t{names} * 2);
        for (uint32_t i = 0; i < names; ++i)
        {
            _stream->Seek(nameAt + int64_t{i} * 4);
            const auto address = _stream->U32();
            _stream->Seek(ordinalAt + int64_t{i} * 2);
            const auto ordinal = uint64_t{base} + _stream->U16();
            const auto name = Text(address);
            report << (i ? "," : "") << "\n    {\"ordinal\": " << ordinal << ", \"name\": " << Quote(name) << '}';
        }
    }

    void ReadImports(std::ostringstream &report)
    {
        if (_directories[1] == 0)
            return;
        size_t total = 0;
        for (uint32_t i = 0; i < 4096; ++i)
        {
            const uint64_t record = uint64_t{_directories[1]} + i * 20U;
            if (record > UINT32_MAX)
                Fail(DUDI7_ERR_NOTFORMAT, "Invalid import table");
            _stream->Seek(Place(static_cast<uint32_t>(record), 20));
            uint32_t lookup = _stream->U32();
            _stream->Skip(8);
            const uint32_t name = _stream->U32(), bound = _stream->U32();
            if (name == 0)
                return;
            if (lookup == 0)
                lookup = bound; // old linkers have only the second table
            const auto library = Text(name);
            std::string functions;
            for (uint32_t at = lookup; at >= lookup; at += _wide ? 8 : 4)
            {
                if (++total > MaxNames)
                    Fail(DUDI7_ERR_NOTFORMAT, "Too many imports");
                _stream->Seek(Place(at, _wide ? 8 : 4));
                const uint64_t value = _wide ? _stream->U64() : _stream->U32();
                if (value == 0)
                    break;
                functions += functions.empty() ? "" : ", ";
                if (value >> (_wide ? 63 : 31))
                    functions += std::to_string(value & 0xFFFF);
                else
                    functions += Quote(Text(static_cast<uint32_t>(value) + 2));
            }
            report << (i ? "," : "") << "\n    {\"library\": " << Quote(library) << ", \"functions\": [" << functions << "]}";
        }
    }

    // The tree has three levels: type, name and language. path: what the levels above say.
    void ReadDirectory(int64_t root, uint32_t offset, int level, const Resource &path, std::vector<Resource> &out)
    {
        _stream->Seek(root + offset + 12);
        const uint32_t named = _stream->U16(), numbered = _stream->U16();
        for (uint32_t i = 0; i < named + numbered; ++i)
        {
            // the visits are bounded: a damaged tree can list the same tables again and again
            if (++_visited > MaxResources)
                Fail(DUDI7_ERR_NOTFORMAT, "Too many resources");
            _stream->Seek(root + offset + 16 + int64_t{i} * 8);
            const uint32_t id = _stream->U32(), child = _stream->U32();
            std::string text = std::to_string(id);
            uint32_t number = id;
            if (id & 0x80000000U)
            {
                number = 0;
                _stream->Seek(root + (id & 0x7FFFFFFFU));
                const uint32_t length = std::min<uint32_t>(_stream->U16(), 1024);
                std::u16string wide;
                for (uint32_t c = 0; c < length; ++c)
                    wide += static_cast<char16_t>(_stream->U16());
                text = Utf16ToUtf8(wide);
            }
            Resource next = path;
            if (level == 0)
                next.Type = text, next.TypeId = number;
            else if (level == 1)
                next.Name = text, next.Id = number;
            else
                next.Language = number;
            if (child & 0x80000000U)
            {
                if (level == 2)
                    Fail(DUDI7_ERR_NOTFORMAT, "Invalid resource tree");
                ReadDirectory(root, child & 0x7FFFFFFFU, level + 1, next, out);
                continue;
            }
            _stream->Seek(root + child);
            const uint32_t address = _stream->U32(), size = _stream->U32();
            if (size == 0)
                continue;
            next.Offset = Place(address, size);
            next.Size = size;
            out.push_back(std::move(next));
        }
    }

    static auto TypeName(uint32_t id, const std::string &text) -> std::string
    {
        static const std::map<uint32_t, std::string> names{{1, "cursor"}, {2, "bitmap"}, {3, "icon"}, {4, "menu"}, {5, "dialog"}, {6, "string"}, {7, "fontdir"},
            {8, "font"}, {9, "accelerator"}, {10, "rcdata"}, {11, "messagetable"}, {12, "group_cursor"}, {14, "group_icon"}, {16, "version"},
            {17, "dlginclude"}, {19, "plugplay"}, {20, "vxd"}, {21, "anicursor"}, {22, "aniicon"}, {23, "html"}, {24, "manifest"}};
        const auto found = names.find(id);
        return found != names.end() ? found->second : SafeName(text);
    }

    // A DIB resource with the 14 bytes that a .bmp file has before it
    auto MakeBitmap(const Resource &r) -> std::optional<Made>
    {
        if (r.Size < 40 || r.Size > MaxHeaderImage)
            return std::nullopt;
        _stream->Seek(r.Offset);
        const uint32_t header = _stream->U32();
        _stream->Skip(10);
        const uint32_t bits = _stream->U16(), compression = _stream->U32();
        _stream->Skip(12);
        const uint32_t used = _stream->U32();
        if (header < 40 || header > r.Size || used > 256)
            return std::nullopt;
        const uint32_t colors = bits <= 8 ? (used ? used : 1U << bits) : used;
        const int64_t pixels = 14 + int64_t{header} + int64_t{colors} * 4 + (compression == 3 && header == 40 ? 12 : 0);
        if (pixels > r.Size + 14)
            return std::nullopt;
        Made made;
        made.Head = {'B', 'M'};
        for (const uint32_t value : {static_cast<uint32_t>(r.Size + 14), 0U, static_cast<uint32_t>(pixels)})
            Put(made.Head, value, 4);
        made.Parts.emplace_back(r.Offset, r.Size);
        return made;
    }

    // An .ico or .cur file from a group and the pictures that it lists
    auto MakeGroup(const Resource &group, const Pictures &pictures) -> std::optional<Made>
    {
        const bool cursor = group.TypeId == GroupCursor;
        if (group.Size < 6)
            return std::nullopt;
        _stream->Seek(group.Offset + 4);
        const uint32_t count = _stream->U16();
        if (count == 0 || count > 256 || group.Size < 6 + int64_t{count} * 14)
            return std::nullopt;
        Made made;
        Put(made.Head, 0, 2);
        Put(made.Head, cursor ? 2 : 1, 2);
        Put(made.Head, count, 2);
        int64_t at = 6 + int64_t{count} * 16;
        for (uint32_t i = 0; i < count; ++i)
        {
            std::array<uint8_t, 14> record;
            _stream->Seek(group.Offset + 6 + int64_t{i} * 14);
            _stream->ReadBuffer(record.data(), record.size());
            const uint32_t id = record[12] | record[13] << 8;
            // the one of the language of the group, or else of any
            const auto type = cursor ? Cursor : Icon;
            auto found = pictures.find({type, id, group.Language});
            if (found == pictures.end())
                found = pictures.lower_bound({type, id, 0});
            if (found == pictures.end() || std::get<0>(found->first) != type || std::get<1>(found->first) != id)
                return std::nullopt;
            const Resource *picture = found->second;
            if ( picture->Size > MaxHeaderImage || at > MaxHeaderImage)
                return std::nullopt;
            int64_t offset = picture->Offset, size = picture->Size;
            if (cursor) // the hot spot is before the picture; the height of the group counts the mask
            {
                if (size < 4)
                    return std::nullopt;
                _stream->Seek(offset);
                const uint32_t x = _stream->U16(), y = _stream->U16();
                offset += 4;
                size -= 4;
                Put(made.Head, record[0], 1);
                Put(made.Head, (record[2] | record[3] << 8) / 2, 1);
                Put(made.Head, 0, 2);
                Put(made.Head, x, 2);
                Put(made.Head, y, 2);
            }
            else
                made.Head.insert(made.Head.end(), record.begin(), record.begin() + 8);
            Put(made.Head, static_cast<uint32_t>(size), 4);
            Put(made.Head, static_cast<uint32_t>(at), 4);
            made.Parts.emplace_back(offset, size);
            at += size;
        }
        return made;
    }

    static void Put(std::vector<uint8_t> &out, uint32_t value, int bytes)
    {
        for (int i = 0; i < bytes; ++i)
            out.push_back(static_cast<uint8_t>(value >> (8 * i)));
    }

    void ReadResources(std::ostringstream &report)
    {
        if (_directories[2] == 0)
            return;
        std::vector<Resource> found;
        const auto root = Place(_directories[2], 16);
        ReadTable("resources", [&] { ReadDirectory(root, 0, 0, {}, found); }); // keeps the ones before the damage
        Pictures pictures;
        for (const auto &r : found)
            if (r.TypeId == Icon || r.TypeId == Cursor)
                pictures.try_emplace({r.TypeId, r.Id, r.Language}, &r);
        std::set<std::string> names;
        for (size_t i = 0; i < found.size(); ++i)
        {
            const auto &r = found[i];
            const auto type = TypeName(r.TypeId, r.Type);
            std::optional<Made> made;
            const char *extension = ".bin";
            if (r.TypeId == Bitmap && (made = MakeBitmap(r)))
                extension = ".bmp";
            else if ((r.TypeId == GroupIcon || r.TypeId == GroupCursor) && (made = MakeGroup(r, pictures)))
                extension = r.TypeId == GroupIcon ? ".ico" : ".cur";
            else if (r.TypeId == 24)
                extension = ".xml";
            else if (r.TypeId == 23)
                extension = ".html";
            auto name = "resources/" + type + '/' + SafeName(r.Name) + '_' + std::to_string(r.Language);
            if (!names.insert(name + extension).second)
                name += '_' + std::to_string(i);
            int64_t size = r.Size;
            if (made)
            {
                size = static_cast<int64_t>(made->Head.size());
                for (const auto &part : made->Parts)
                    size += part.second;
                _made.emplace(Count(), std::move(*made));
            }
            Add(name + extension, r.Offset, size);
            report << (i ? "," : "") << "\n    {\"type\": " << Quote(type) << ", \"name\": " << Quote(r.Name) << ", \"language\": " << r.Language
                   << ", \"offset\": " << r.Offset << ", \"size\": " << r.Size << '}';
        }
    }

    uint32_t _machine = 0, _time = 0, _characteristics = 0, _entry = 0, _subsystem = 0;
    bool _wide = false;
    size_t _visited = 0;
    std::array<uint32_t, 3> _directories{}; // exports, imports, resources
    std::vector<Section> _sections;
    std::vector<std::string> _damaged;
    std::map<int64_t, Made> _made;
    std::string _report;
};
} // namespace

void RegisterPeModule()
{
    Register<PeModuleArchive>("*.EXE;*.DLL;*.DLE;*.OCX", "Windows programs and libraries (*.EXE;*.DLL;*.DLE;*.OCX)");
}
} // namespace Dud
