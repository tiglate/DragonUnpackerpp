// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at http://mozilla.org/MPL/2.0/.

// Miles Sound System (RAD Game Tools) RIB plugins, as shipped by SiN Gold (miles/*.flt, *.asi; MSS 7.0b, 2005).
//
// Layout worked out from the SiN Gold binaries (no SDK header was used):
// - a PE32 i386 DLL (IMAGE_FILE_DLL) exporting _RIB_Main@8 (stdcall: provider handle, up/down);
// - _RIB_Main(handle, 1) calls the mss32.dll imports RIB_alloc_provider_handle(module) (one provider per extra filter,
//   e.g. the 14 DSP filters of mssdsp.flt) and RIB_register_interface(provider, interface name, count, entries), both stdcall;
// - each RIB_INTERFACE_ENTRY is 16 bytes: type (0 function, 1 attribute, 2 preference), name, token/function VA, subtype
//   (0 none, 1 custom, 2 decimal, 3 hex, 4 float, 5 percent, 6 bool, 7 string; bit 31 marks read-only);
// - PROVIDER_query_attribute(token) answers provider attributes (token -100 is provider name, -101 is version 0x700 -> 7.0);
// - FLT_startup() initializes provider defaults (e.g. Dolby Surround Rear Delay = 32 ms), and FLTSMP_open_sample(drv, smp) +
//   FLTSMP_sample_attribute(state, token) yield per-sample filter parameter defaults (cutoff frequencies, gains, delays, etc.).

#include "codecs/MilesPlugin.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <stdexcept>
#include <utility>
#include <vector>

namespace Dud
{
namespace
{
constexpr std::uint32_t MaxImageSize = 32U * 1024 * 1024;
constexpr std::uint32_t HeapSize = 4U * 1024 * 1024;
constexpr std::uint32_t StackSize = 256U * 1024;
constexpr std::uint32_t HookBase = 0xFE000000U;
constexpr std::uint32_t ReturnSentinel = 0xFD000000U;
constexpr int MaxSteps = 1'000'000;
constexpr std::size_t MaxEntries = 4096;
constexpr std::size_t MaxRegistrations = 512;

struct Fault : std::runtime_error
{
    using std::runtime_error::runtime_error;
};

struct FpuStop
{
};

auto Lower(std::string_view text) -> std::string
{
    std::string out(text);
    for (auto &c : out)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

auto ExtensionOf(std::string_view name) -> std::string
{
    const auto dot = name.rfind('.');
    if (dot == std::string_view::npos || dot + 1 >= name.size())
        return {};
    return Lower(name.substr(dot + 1));
}

auto RoleFromExtension(std::string_view name) -> std::optional<MilesPluginRole>
{
    const auto ext = ExtensionOf(name);
    if (ext == "flt")
        return MilesPluginRole::Filter;
    if (ext == "asi")
        return MilesPluginRole::Codec;
    if (ext == "m3d")
        return MilesPluginRole::Provider3d;
    return std::nullopt;
}

auto Hex(std::uint32_t value) -> std::string
{
    char text[16];
    const auto *end = std::to_chars(text, text + sizeof text, value, 16).ptr;
    return "0x" + std::string(text, static_cast<std::size_t>(end - text));
}

auto Escape(std::string_view text) -> std::string
{
    std::string out = "\"";
    for (const char c : text)
    {
        const auto u = static_cast<unsigned char>(c);
        if (c == '"' || c == '\\')
        {
            out += '\\';
            out += c;
        }
        else if (u < 0x20 || u >= 0x7f)
        {
            char buffer[8];
            std::snprintf(buffer, sizeof buffer, "\\u%04x", u);
            out += buffer;
        }
        else
            out += c;
    }
    return out + '"';
}

auto Number(float value) -> std::string
{
    if (value == 0.0F)
        value = 0.0F; // avoid "-0"
    char text[32];
    const auto *end = std::to_chars(text, text + sizeof text, value).ptr;
    return std::string(text, static_cast<std::size_t>(end - text));
}

// ---- PE32 loader & static metadata ---------------------------------------------------------------------------------

struct Section
{
    std::string Name;
    std::uint32_t VirtualAddress{0};
    std::uint32_t VirtualSize{0};
    std::uint32_t RawOffset{0};
    std::uint32_t RawSize{0};
};

struct ImportEntry
{
    std::string Dll;
    std::string Name;
    std::uint32_t Slot{0}; // RVA of the IAT entry
};

struct PeImage
{
    std::uint32_t ImageBase{0};
    std::uint32_t SizeOfImage{0};
    std::uint32_t TimeStamp{0};
    std::uint32_t LinkerMajor{0}, LinkerMinor{0};
    std::string DllName;
    std::vector<Section> Sections;
    std::vector<std::uint8_t> Memory;
    std::map<std::string, std::uint32_t> Exports;
    std::vector<ImportEntry> Imports;
    std::string Pdb;
    std::vector<std::pair<std::string, std::string>> VersionInfo;

    [[nodiscard]] auto Has(std::uint32_t rva, std::uint32_t length) const -> bool
    {
        return rva <= Memory.size() && length <= Memory.size() - rva;
    }
    [[nodiscard]] auto U16(std::uint32_t rva) const -> std::uint32_t
    {
        if (!Has(rva, 2))
            throw Fault("PE read out of range");
        return static_cast<std::uint32_t>(Memory[rva]) | (static_cast<std::uint32_t>(Memory[rva + 1]) << 8);
    }
    [[nodiscard]] auto U32(std::uint32_t rva) const -> std::uint32_t
    {
        if (!Has(rva, 4))
            throw Fault("PE read out of range");
        return static_cast<std::uint32_t>(Memory[rva]) | (static_cast<std::uint32_t>(Memory[rva + 1]) << 8) |
               (static_cast<std::uint32_t>(Memory[rva + 2]) << 16) | (static_cast<std::uint32_t>(Memory[rva + 3]) << 24);
    }
    [[nodiscard]] auto Text(std::uint32_t rva, std::size_t limit = 512) const -> std::string
    {
        std::string text;
        while (rva < Memory.size() && Memory[rva] != 0 && text.size() < limit)
            text += static_cast<char>(Memory[rva++]);
        return text;
    }
};

auto FileU16(std::span<const std::byte> b, std::size_t at) -> std::uint32_t
{
    if (at > b.size() || b.size() - at < 2)
        throw Fault("truncated PE header");
    return std::to_integer<std::uint32_t>(b[at]) | (std::to_integer<std::uint32_t>(b[at + 1]) << 8);
}

auto FileU32(std::span<const std::byte> b, std::size_t at) -> std::uint32_t
{
    return FileU16(b, at) | (FileU16(b, at + 2) << 16);
}

void ParseVersionBlock(const PeImage &image, std::uint32_t start, std::uint32_t limit, int depth, bool inStrings,
                       std::vector<std::pair<std::string, std::string>> &out)
{
    if (depth > 4 || start >= limit || limit - start < 6 || !image.Has(start, limit - start))
        return;
    const auto blockLen = image.U16(start);
    const auto valueLen = image.U16(start + 2);
    const auto valueType = image.U16(start + 4);
    if (blockLen < 6 || blockLen > limit - start)
        return;
    const std::uint32_t end = start + blockLen;
    std::uint32_t cursor = start + 6;
    std::string key;
    while (cursor + 2 <= end && key.size() < 128)
    {
        const auto ch = image.U16(cursor);
        cursor += 2;
        if (ch == 0)
            break;
        key += ch < 0x80 ? static_cast<char>(ch) : '?';
    }
    cursor = (cursor + 3U) & ~3U;
    if (inStrings && valueType == 1 && valueLen > 0 && cursor < end && out.size() < 64)
    {
        const std::uint32_t maxChars = std::min<std::uint32_t>(valueLen, (end - cursor) / 2);
        std::string value;
        for (std::uint32_t i = 0; i < maxChars; ++i)
        {
            const auto ch = image.U16(cursor + i * 2);
            if (ch == 0)
                break;
            value += ch < 0x80 ? static_cast<char>(ch) : '?';
        }
        if (!key.empty() && !value.empty())
            out.emplace_back(key, std::move(value));
    }
    const std::uint32_t valueBytes = valueType == 1 ? valueLen * 2U : valueLen;
    if (valueBytes > end - std::min(cursor, end))
        return;
    cursor = ((cursor + valueBytes) + 3U) & ~3U;
    const bool nextStrings = depth == 2 && inStrings;
    const bool enterStrings = key == "StringFileInfo" || (inStrings && depth == 1);
    while (cursor + 6 <= end)
    {
        const auto childLen = image.U16(cursor);
        if (childLen < 6 || childLen > end - cursor)
            break;
        ParseVersionBlock(image, cursor, cursor + childLen, depth + 1, enterStrings || nextStrings, out);
        cursor = ((cursor + childLen) + 3U) & ~3U;
    }
}

void ReadVersionResources(PeImage &image, std::uint32_t rsrcRva, std::uint32_t rsrcSize)
{
    if (rsrcRva == 0 || rsrcSize < 16 || !image.Has(rsrcRva, 16))
        return;
    const auto walk = [&](const auto &self, std::uint32_t offset, int depth) -> void {
        if (depth > 3 || offset > rsrcSize || rsrcSize - offset < 16 || !image.Has(rsrcRva + offset, 16))
            return;
        const auto named = image.U16(rsrcRva + offset + 12);
        const auto ids = image.U16(rsrcRva + offset + 14);
        const std::uint32_t total = std::min<std::uint32_t>(named + ids, 64);
        for (std::uint32_t i = 0; i < total; ++i)
        {
            const std::uint32_t entryOffset = offset + 16 + i * 8;
            if (entryOffset > rsrcSize || rsrcSize - entryOffset < 8 || !image.Has(rsrcRva + entryOffset, 8))
                break;
            const auto id = image.U32(rsrcRva + entryOffset);
            const auto child = image.U32(rsrcRva + entryOffset + 4);
            if (depth == 0 && id != 16) // RT_VERSION
                continue;
            if ((child & 0x80000000U) != 0)
            {
                self(self, child & 0x7fffffffU, depth + 1);
            }
            else if (child <= rsrcSize && rsrcSize - child >= 16 && image.Has(rsrcRva + child, 16))
            {
                const auto dataRva = image.U32(rsrcRva + child);
                const auto dataSize = std::min<std::uint32_t>(image.U32(rsrcRva + child + 4), 65536);
                if (dataSize >= 6 && image.Has(dataRva, dataSize))
                    ParseVersionBlock(image, dataRva, dataRva + dataSize, 0, false, image.VersionInfo);
            }
        }
    };
    walk(walk, 0, 0);
}

auto LoadPe(std::span<const std::byte> bytes, bool mapImage) -> std::optional<PeImage>
{
    try
    {
        if (bytes.size() < 0x40 || bytes.size() > MilesPluginMaxBytes || FileU16(bytes, 0) != 0x5a4d)
            return std::nullopt;
        const std::size_t pe = FileU32(bytes, 0x3c);
        if (pe < 0x40 || pe > bytes.size() - 24 || FileU32(bytes, pe) != 0x4550)
            return std::nullopt;
        const auto machine = FileU16(bytes, pe + 4);
        const auto sectionCount = FileU16(bytes, pe + 6);
        const auto optionalSize = FileU16(bytes, pe + 20);
        const auto characteristics = FileU16(bytes, pe + 22);
        const std::size_t opt = pe + 24;
        if (machine != 0x14c || (characteristics & 0x2000) == 0 || optionalSize < 0x60 || opt > bytes.size() - optionalSize ||
            FileU16(bytes, opt) != 0x10b || sectionCount == 0 || sectionCount > 96)
            return std::nullopt;

        PeImage image;
        image.TimeStamp = FileU32(bytes, pe + 8);
        image.LinkerMajor = std::to_integer<std::uint32_t>(bytes[opt + 2]);
        image.LinkerMinor = std::to_integer<std::uint32_t>(bytes[opt + 3]);
        image.ImageBase = FileU32(bytes, opt + 28);
        image.SizeOfImage = FileU32(bytes, opt + 56);
        const auto headerSize = FileU32(bytes, opt + 60);
        const auto directoryCount = FileU32(bytes, opt + 92);
        if (image.SizeOfImage == 0 || image.SizeOfImage > MaxImageSize || (image.ImageBase & 0xffffU) != 0 ||
            std::uint64_t{image.ImageBase} + image.SizeOfImage + HeapSize + StackSize + 0x40000ULL >= ReturnSentinel ||
            directoryCount < 2 || optionalSize < 96U + 8U * std::min<std::uint32_t>(directoryCount, 16))
            return std::nullopt;

        const std::size_t table = opt + optionalSize;
        if (std::uint64_t{sectionCount} * 40 > bytes.size() - table)
            return std::nullopt;

        image.Memory.assign(image.SizeOfImage, 0);
        const auto headerCopy = std::min<std::size_t>({headerSize, bytes.size(), image.SizeOfImage});
        std::memcpy(image.Memory.data(), bytes.data(), headerCopy);

        for (std::uint32_t i = 0; i < sectionCount; ++i)
        {
            const std::size_t at = table + static_cast<std::size_t>(i) * 40;
            Section section;
            for (std::size_t k = 0; k < 8 && bytes[at + k] != std::byte{0}; ++k)
                section.Name += static_cast<char>(bytes[at + k]);
            section.VirtualSize = FileU32(bytes, at + 8);
            section.VirtualAddress = FileU32(bytes, at + 12);
            section.RawSize = FileU32(bytes, at + 16);
            section.RawOffset = FileU32(bytes, at + 20);
            if (section.VirtualAddress >= image.SizeOfImage)
                return std::nullopt;
            if (section.RawOffset < bytes.size())
            {
                const auto available = bytes.size() - section.RawOffset;
                const auto room = static_cast<std::size_t>(image.SizeOfImage - section.VirtualAddress);
                const auto copy = std::min<std::size_t>({section.RawSize, available, room});
                if (copy != 0)
                    std::memcpy(image.Memory.data() + section.VirtualAddress, bytes.data() + section.RawOffset, copy);
            }
            image.Sections.push_back(std::move(section));
        }

        const auto directory = [&](std::uint32_t index) -> std::pair<std::uint32_t, std::uint32_t> {
            if (index >= directoryCount || index >= 16)
                return {0, 0};
            return {FileU32(bytes, opt + 96 + static_cast<std::size_t>(index) * 8),
                    FileU32(bytes, opt + 100 + static_cast<std::size_t>(index) * 8)};
        };

        // exports
        const auto [expRva, expSize] = directory(0);
        if (expRva == 0 || expSize < 40 || !image.Has(expRva, 40))
            return std::nullopt;
        const auto dllNameRva = image.U32(expRva + 12);
        if (dllNameRva != 0 && dllNameRva < image.SizeOfImage)
            image.DllName = image.Text(dllNameRva, 256);
        const auto functionCount = image.U32(expRva + 20);
        const auto nameCount = image.U32(expRva + 24);
        const auto functions = image.U32(expRva + 28);
        const auto names = image.U32(expRva + 32);
        const auto ordinals = image.U32(expRva + 36);
        for (std::uint32_t i = 0; i < std::min<std::uint32_t>(nameCount, MaxEntries); ++i)
        {
            const auto ordinal = image.U16(ordinals + i * 2);
            if (ordinal < functionCount)
                image.Exports[image.Text(image.U32(names + i * 4))] = image.U32(functions + ordinal * 4);
        }

        if (!mapImage)
        {
            image.Memory.clear();
            return image;
        }

        // imports
        if (const auto [rva, size] = directory(1); rva != 0 && size != 0)
        {
            for (std::uint32_t d = rva; image.Has(d, 20) && image.Imports.size() < MaxEntries; d += 20)
            {
                const auto lookup = image.U32(d);
                const auto nameRva = image.U32(d + 12);
                const auto iat = image.U32(d + 16);
                if (lookup == 0 && nameRva == 0 && iat == 0)
                    break;
                const auto dll = image.Text(nameRva);
                for (std::uint32_t k = 0; image.Imports.size() < MaxEntries; ++k)
                {
                    const auto thunkRva = (lookup != 0 ? lookup : iat) + k * 4;
                    if (!image.Has(thunkRva, 4))
                        break;
                    const auto thunk = image.U32(thunkRva);
                    if (thunk == 0)
                        break;
                    std::string name = (thunk & 0x80000000U) != 0 ? "#" + std::to_string(thunk & 0xffffU) : image.Text(thunk + 2);
                    image.Imports.push_back({dll, std::move(name), iat + k * 4});
                }
            }
        }

        // version resources (.rsrc RT_VERSION)
        if (const auto [rva, size] = directory(2); rva != 0 && size != 0)
            ReadVersionResources(image, rva, size);

        // CodeView RSDS PDB path
        if (const auto [rva, size] = directory(6); rva != 0 && size >= 28)
        {
            for (std::uint32_t d = 0; d + 28 <= std::min<std::uint32_t>(size, 28 * 16) && image.Has(rva + d, 28); d += 28)
            {
                const auto type = image.U32(rva + d + 12);
                const auto dataRva = image.U32(rva + d + 20);
                if (type == 2 && image.Has(dataRva, 24) && image.U32(dataRva) == 0x53445352U) // "RSDS"
                    image.Pdb = image.Text(dataRva + 24, 260);
            }
        }
        return image;
    }
    catch (const Fault &)
    {
        return std::nullopt;
    }
}

// ---- Sandboxed 32-bit x86 RIB evaluator ----------------------------------------------------------------------------

struct Entry
{
    std::uint32_t Type{0};
    std::string Name;
    std::uint32_t Token{0};
    std::uint32_t Subtype{0};
};

struct Registration
{
    std::uint32_t Provider{0};
    std::string Interface;
    std::vector<Entry> Entries;
};

class Machine
{
  public:
    explicit Machine(const PeImage &image) : _image(image), _base(image.ImageBase)
    {
        _heapBase = (_base + image.SizeOfImage + 0x1ffffU) & ~0xffffU;
        _stackBase = _heapBase + HeapSize + 0x10000U;
        _memory.assign(_stackBase + StackSize - _base, 0);
        std::copy(image.Memory.begin(), image.Memory.end(), _memory.begin());
        _heapNext = _heapBase;
        for (std::size_t i = 0; i < image.Imports.size(); ++i)
        {
            const auto address = HookBase + static_cast<std::uint32_t>(i) * 4;
            _hooks[address] = i;
            if (image.Has(image.Imports[i].Slot, 4))
                Write(_base + image.Imports[i].Slot, address, 4);
        }
    }

    auto Alloc(std::uint32_t bytes) -> std::uint32_t
    {
        const auto aligned = (std::max<std::uint32_t>(bytes, 16) + 15U) & ~15U;
        if (aligned > HeapSize || _heapNext > _heapBase + HeapSize - aligned)
            return 0;
        const auto address = _heapNext;
        _heapNext += aligned;
        return address;
    }

    void WriteU32(std::uint32_t address, std::uint32_t value)
    {
        Write(address, value, 4);
    }

    auto Call(std::uint32_t function, std::initializer_list<std::uint32_t> arguments, bool stopOnFpu = false) -> std::uint32_t
    {
        _r = {};
        _r[Esp] = _stackBase + StackSize - 64;
        _stopOnFpu = stopOnFpu;
        _firstAlloc = 0;
        const std::vector<std::uint32_t> args(arguments);
        for (auto it = args.rbegin(); it != args.rend(); ++it)
            Push(*it);
        Push(ReturnSentinel);
        _eip = function;
        try
        {
            for (int step = 0; step < MaxSteps; ++step)
            {
                if (_eip == ReturnSentinel)
                    return _r[Eax];
                if (const auto hook = _hooks.find(_eip); hook != _hooks.end())
                {
                    InvokeImport(_image.Imports[hook->second]);
                    continue;
                }
                Step();
            }
        }
        catch (const FpuStop &)
        {
            return _firstAlloc;
        }
        throw Fault("step limit reached");
    }

    [[nodiscard]] auto Text(std::uint32_t address, std::size_t limit = 1024) -> std::string
    {
        std::string text;
        while (text.size() < limit)
        {
            const auto c = static_cast<char>(Read(address++, 1));
            if (c == 0)
                break;
            text += c;
        }
        return text;
    }

    std::vector<Registration> Registrations;

  private:
    enum : int
    {
        Eax,
        Ecx,
        Edx,
        Ebx,
        Esp,
        Ebp,
        Esi,
        Edi
    };

    struct Operand
    {
        bool IsRegister;
        std::uint32_t Value;
    };

    auto Pointer(std::uint32_t address, std::uint32_t size) -> std::uint8_t *
    {
        const std::uint64_t offset = std::uint64_t{address} - _base;
        if (address < _base || offset + size > _memory.size())
            throw Fault("memory access out of range at " + Hex(address) + " (eip " + Hex(_eip) + ")");
        return _memory.data() + offset;
    }
    auto Read(std::uint32_t address, std::uint32_t size) -> std::uint32_t
    {
        const auto *p = Pointer(address, size);
        std::uint32_t value = 0;
        for (std::uint32_t i = 0; i < size; ++i)
            value |= static_cast<std::uint32_t>(p[i]) << (8 * i);
        return value;
    }
    void Write(std::uint32_t address, std::uint32_t value, std::uint32_t size)
    {
        auto *p = Pointer(address, size);
        for (std::uint32_t i = 0; i < size; ++i)
            p[i] = static_cast<std::uint8_t>(value >> (8 * i));
    }
    auto Fetch(std::uint32_t size) -> std::uint32_t
    {
        const auto value = Read(_eip, size);
        _eip += size;
        return value;
    }
    auto FetchSigned8() -> std::uint32_t
    {
        return static_cast<std::uint32_t>(static_cast<std::int32_t>(static_cast<std::int8_t>(Fetch(1))));
    }
    void Push(std::uint32_t value)
    {
        _r[Esp] -= 4;
        Write(_r[Esp], value, 4);
    }
    auto Pop() -> std::uint32_t
    {
        const auto value = Read(_r[Esp], 4);
        _r[Esp] += 4;
        return value;
    }

    auto ModRm(int &reg) -> Operand
    {
        const auto m = Fetch(1);
        const auto mod = m >> 6;
        reg = static_cast<int>((m >> 3) & 7);
        const auto rm = m & 7;
        if (mod == 3)
            return {true, rm};
        std::uint32_t address = 0;
        if (rm == 4)
        {
            const auto sib = Fetch(1);
            const auto scale = sib >> 6, index = (sib >> 3) & 7, base = sib & 7;
            if (base == 5 && mod == 0)
                address = Fetch(4);
            else
                address = _r[base];
            if (index != 4)
                address += _r[index] << scale;
        }
        else if (rm == 5 && mod == 0)
            return {false, Fetch(4)};
        else
            address = _r[rm];
        if (mod == 1)
            address += FetchSigned8();
        else if (mod == 2)
            address += Fetch(4);
        return {false, address};
    }

    auto Get(const Operand &op, std::uint32_t size) -> std::uint32_t
    {
        if (!op.IsRegister)
            return Read(op.Value, size);
        if (size == 4)
            return _r[op.Value];
        if (size == 2)
            return _r[op.Value] & 0xffffU;
        return op.Value < 4 ? _r[op.Value] & 0xffU : (_r[op.Value - 4] >> 8) & 0xffU;
    }
    void Set(const Operand &op, std::uint32_t value, std::uint32_t size)
    {
        if (!op.IsRegister)
            return Write(op.Value, value, size);
        if (size == 4)
            _r[op.Value] = value;
        else if (size == 2)
            _r[op.Value] = (_r[op.Value] & 0xffff0000U) | (value & 0xffffU);
        else if (op.Value < 4)
            _r[op.Value] = (_r[op.Value] & 0xffffff00U) | (value & 0xffU);
        else
            _r[op.Value - 4] = (_r[op.Value - 4] & 0xffff00ffU) | ((value & 0xffU) << 8);
    }

    static auto Mask(std::uint32_t size) -> std::uint32_t
    {
        return size == 4 ? 0xffffffffU : (1U << (8 * size)) - 1;
    }
    void Logic(std::uint32_t result, std::uint32_t size)
    {
        result &= Mask(size);
        _zf = result == 0;
        _sf = ((result >> (8 * size - 1)) & 1) != 0;
        _cf = _of = false;
        _pf = (std::popcount(result & 0xffU) & 1) == 0;
    }
    auto Alu(int operation, std::uint32_t a, std::uint32_t b, std::uint32_t size) -> std::uint32_t
    {
        const auto mask = Mask(size);
        const auto top = 8 * size - 1;
        a &= mask;
        b &= mask;
        std::uint64_t wide = 0;
        std::uint32_t result = 0;
        switch (operation)
        {
        case 0:
        case 2:
            wide = std::uint64_t{a} + b + (operation == 2 && _cf ? 1 : 0);
            result = static_cast<std::uint32_t>(wide) & mask;
            Logic(result, size);
            _cf = wide > mask;
            _of = (((~(a ^ b) & (a ^ result)) >> top) & 1) != 0;
            return result;
        case 3:
        case 5:
        case 7:
        {
            const std::uint64_t borrow = operation == 3 && _cf ? 1 : 0;
            result = static_cast<std::uint32_t>(std::uint64_t{a} - b - borrow) & mask;
            Logic(result, size);
            _cf = std::uint64_t{a} < std::uint64_t{b} + borrow;
            _of = ((((a ^ b) & (a ^ result)) >> top) & 1) != 0;
            return operation == 7 ? a : result;
        }
        case 1:
            result = a | b;
            break;
        case 4:
            result = a & b;
            break;
        default:
            result = a ^ b;
            break;
        }
        Logic(result, size);
        return result & mask;
    }
    auto Condition(std::uint32_t code) const -> bool
    {
        bool value = false;
        switch (code >> 1)
        {
        case 0: value = _of; break;
        case 1: value = _cf; break;
        case 2: value = _zf; break;
        case 3: value = _cf || _zf; break;
        case 4: value = _sf; break;
        case 5: value = _pf; break;
        case 6: value = _sf != _of; break;
        default: value = _zf || _sf != _of; break;
        }
        return (code & 1) != 0 ? !value : value;
    }
    auto Shift(int operation, std::uint32_t value, std::uint32_t count, std::uint32_t size) -> std::uint32_t
    {
        count &= 31;
        if (count == 0)
            return value;
        const auto bits = 8 * size;
        const auto mask = Mask(size);
        value &= mask;
        std::uint32_t result = value;
        switch (operation)
        {
        case 0:
            count %= bits;
            result = ((value << count) | (value >> ((bits - count) % bits))) & mask;
            _cf = (result & 1) != 0;
            return result;
        case 1:
            count %= bits;
            result = ((value >> count) | (value << ((bits - count) % bits))) & mask;
            _cf = ((result >> (bits - 1)) & 1) != 0;
            return result;
        case 4:
        case 6:
            result = static_cast<std::uint32_t>((std::uint64_t{value} << count) & mask);
            Logic(result, size);
            _cf = count <= bits && ((std::uint64_t{value} >> (bits - count)) & 1) != 0;
            return result;
        case 5:
            result = value >> count;
            Logic(result, size);
            _cf = ((value >> (count - 1)) & 1) != 0;
            return result;
        case 7:
        {
            const auto signedValue = static_cast<std::int32_t>(value << (32 - bits)) >> (32 - bits);
            result = static_cast<std::uint32_t>(signedValue >> std::min<std::uint32_t>(count, 31)) & mask;
            Logic(result, size);
            _cf = ((signedValue >> std::min<std::uint32_t>(count - 1, 31)) & 1) != 0;
            return result;
        }
        default:
            throw Fault("unsupported rotate through carry at " + Hex(_eip));
        }
    }

    void InvokeImport(const ImportEntry &function)
    {
        const auto returnAddress = Read(_r[Esp], 4);
        const auto argument = [&](std::uint32_t n) { return Read(_r[Esp] + 4 + 4 * n, 4); };
        const auto &name = function.Name;
        std::uint32_t argumentBytes = 0;
        std::uint32_t result = 0;
        if (name == "RIB_alloc_provider_handle")
        {
            argumentBytes = 4;
            result = _nextProvider++;
        }
        else if (name == "RIB_register_interface")
        {
            argumentBytes = 16;
            if (Registrations.size() >= MaxRegistrations)
                throw Fault("too many interfaces");
            Registration registration{argument(0), Text(argument(1), 256), {}};
            const auto count = argument(2);
            const auto list = argument(3);
            if (count > MaxEntries)
                throw Fault("too many interface entries");
            for (std::uint32_t i = 0; i < count; ++i)
            {
                const auto at = list + i * 16;
                registration.Entries.push_back({Read(at, 4), Text(Read(at + 4, 4), 256), Read(at + 8, 4), Read(at + 12, 4)});
            }
            Registrations.push_back(std::move(registration));
        }
        else if (name == "RIB_unregister_interface")
        {
            argumentBytes = 16;
        }
        else if (name == "_AIL_mem_alloc_lock@4")
        {
            argumentBytes = 4;
            result = Alloc(argument(0));
            if (_firstAlloc == 0 && result != 0)
                _firstAlloc = result;
        }
        else if (name == "_AIL_mem_free_lock@4")
        {
            argumentBytes = 4;
        }
        else if (name == "_AIL_digital_configuration@16")
        {
            argumentBytes = 16;
            if (const auto ratePtr = argument(0); ratePtr != 0)
                Write(ratePtr, 44100, 4);
            result = 1;
        }
        else if (name == "_AIL_MMX_available@0")
        {
            result = 1;
        }
        else if (const auto at = name.rfind('@'); name.starts_with("_AIL_") && at != std::string::npos)
        {
            std::from_chars(name.data() + at + 1, name.data() + name.size(), argumentBytes);
            if (argumentBytes > 64)
                throw Fault("unexpected import " + name);
        }
        else
            throw Fault("the registration calls " + function.Dll + "!" + name);
        _r[Eax] = result;
        _r[Esp] += 4 + argumentBytes;
        _eip = returnAddress;
    }

    void Step()
    {
        bool operand16 = false;
        bool repeat = false;
        auto opcode = Fetch(1);
        for (int prefixes = 0; prefixes < 4; ++prefixes)
        {
            if (opcode == 0x66)
                operand16 = true;
            else if (opcode == 0xf3 || opcode == 0xf2)
                repeat = true;
            else
                break;
            opcode = Fetch(1);
        }
        const std::uint32_t size = operand16 ? 2 : 4;
        int reg = 0;
        if (opcode < 0x40 && (opcode & 7) <= 5)
        {
            const int operation = static_cast<int>(opcode >> 3);
            switch (opcode & 7)
            {
            case 0:
            case 1:
            {
                const auto width = (opcode & 1) != 0 ? size : 1;
                const auto op = ModRm(reg);
                const auto result = Alu(operation, Get(op, width), Get({true, static_cast<std::uint32_t>(reg)}, width), width);
                if (operation != 7)
                    Set(op, result, width);
                return;
            }
            case 2:
            case 3:
            {
                const auto width = (opcode & 1) != 0 ? size : 1;
                const auto op = ModRm(reg);
                const Operand target{true, static_cast<std::uint32_t>(reg)};
                const auto result = Alu(operation, Get(target, width), Get(op, width), width);
                if (operation != 7)
                    Set(target, result, width);
                return;
            }
            case 4:
            {
                const auto result = Alu(operation, _r[Eax], Fetch(1), 1);
                if (operation != 7)
                    Set({true, Eax}, result, 1);
                return;
            }
            default:
            {
                const auto result = Alu(operation, _r[Eax], Fetch(size), size);
                if (operation != 7)
                    Set({true, Eax}, result, size);
                return;
            }
            }
        }
        if (opcode >= 0x40 && opcode <= 0x4f)
        {
            const auto index = opcode & 7;
            const bool carry = _cf;
            _r[index] = Alu(opcode < 0x48 ? 0 : 5, _r[index], 1, 4);
            _cf = carry;
            return;
        }
        if (opcode >= 0x50 && opcode <= 0x57)
            return Push(_r[opcode - 0x50]);
        if (opcode >= 0x58 && opcode <= 0x5f)
        {
            _r[opcode - 0x58] = Pop();
            return;
        }
        if (opcode >= 0x70 && opcode <= 0x7f)
        {
            const auto offset = FetchSigned8();
            if (Condition(opcode & 15))
                _eip += offset;
            return;
        }
        if (opcode >= 0x91 && opcode <= 0x97)
        {
            std::swap(_r[Eax], _r[opcode - 0x90]);
            return;
        }
        if (opcode >= 0xb0 && opcode <= 0xb7)
            return Set({true, opcode - 0xb0}, Fetch(1), 1);
        if (opcode >= 0xb8 && opcode <= 0xbf)
            return Set({true, opcode - 0xb8}, Fetch(size), size);
        if (opcode >= 0xd8 && opcode <= 0xdf)
        {
            if (_stopOnFpu)
                throw FpuStop{};
            throw Fault("floating point code at " + Hex(_eip - 1));
        }
        switch (opcode)
        {
        case 0x0f:
            return TwoByte(size);
        case 0x68:
            return Push(Fetch(4));
        case 0x6a:
            return Push(FetchSigned8());
        case 0x69:
        case 0x6b:
        {
            const auto op = ModRm(reg);
            const auto a = static_cast<std::int64_t>(static_cast<std::int32_t>(Get(op, 4)));
            const auto b = static_cast<std::int64_t>(static_cast<std::int32_t>(opcode == 0x6b ? FetchSigned8() : Fetch(4)));
            const auto product = a * b;
            _r[reg] = static_cast<std::uint32_t>(product);
            _cf = _of = product != static_cast<std::int32_t>(product);
            return;
        }
        case 0x80:
        case 0x81:
        case 0x83:
        {
            const auto width = opcode == 0x80 ? 1 : size;
            const auto op = ModRm(reg);
            const auto immediate = opcode == 0x81 ? Fetch(width) : opcode == 0x83 ? FetchSigned8() : Fetch(1);
            const auto result = Alu(reg, Get(op, width), immediate, width);
            if (reg != 7)
                Set(op, result, width);
            return;
        }
        case 0x84:
        case 0x85:
        {
            const auto width = opcode == 0x84 ? 1 : size;
            const auto op = ModRm(reg);
            Logic(Get(op, width) & Get({true, static_cast<std::uint32_t>(reg)}, width), width);
            return;
        }
        case 0x86:
        case 0x87:
        {
            const auto width = opcode == 0x86 ? 1 : size;
            const auto op = ModRm(reg);
            const Operand other{true, static_cast<std::uint32_t>(reg)};
            const auto a = Get(op, width), b = Get(other, width);
            Set(op, b, width);
            Set(other, a, width);
            return;
        }
        case 0x88:
        case 0x89:
        {
            const auto width = opcode == 0x88 ? 1 : size;
            const auto op = ModRm(reg);
            return Set(op, Get({true, static_cast<std::uint32_t>(reg)}, width), width);
        }
        case 0x8a:
        case 0x8b:
        {
            const auto width = opcode == 0x8a ? 1 : size;
            const auto op = ModRm(reg);
            return Set({true, static_cast<std::uint32_t>(reg)}, Get(op, width), width);
        }
        case 0x8d:
        {
            const auto op = ModRm(reg);
            if (op.IsRegister)
                throw Fault("invalid lea at " + Hex(_eip));
            _r[reg] = op.Value;
            return;
        }
        case 0x8f:
        {
            const auto value = Pop();
            const auto op = ModRm(reg);
            return Set(op, value, 4);
        }
        case 0x90:
            return;
        case 0x98:
            _r[Eax] = static_cast<std::uint32_t>(static_cast<std::int32_t>(static_cast<std::int16_t>(_r[Eax] & 0xffffU)));
            return;
        case 0x99:
            _r[Edx] = (_r[Eax] & 0x80000000U) != 0 ? 0xffffffffU : 0;
            return;
        case 0xa0:
            return Set({true, Eax}, Read(Fetch(4), 1), 1);
        case 0xa1:
            return Set({true, Eax}, Read(Fetch(4), size), size);
        case 0xa2:
            return Write(Fetch(4), _r[Eax], 1);
        case 0xa3:
            return Write(Fetch(4), _r[Eax], size);
        case 0xa8:
            return Logic(_r[Eax] & Fetch(1), 1);
        case 0xa9:
            return Logic(_r[Eax] & Fetch(size), size);
        case 0xa4:
        case 0xa5:
        case 0xaa:
        case 0xab:
        {
            const auto width = (opcode & 1) != 0 ? size : 1;
            const bool store = opcode >= 0xaa;
            std::uint32_t count = repeat ? _r[Ecx] : 1;
            if (count > HeapSize)
                throw Fault("string operation too long at " + Hex(_eip));
            for (; count != 0; --count)
            {
                if (store)
                    Write(_r[Edi], _r[Eax], width);
                else
                {
                    Write(_r[Edi], Read(_r[Esi], width), width);
                    _r[Esi] += width;
                }
                _r[Edi] += width;
            }
            if (repeat)
                _r[Ecx] = 0;
            return;
        }
        case 0xc0:
        case 0xc1:
        case 0xd0:
        case 0xd1:
        case 0xd2:
        case 0xd3:
        {
            const auto width = (opcode & 1) != 0 ? size : 1;
            const auto op = ModRm(reg);
            const auto count = opcode <= 0xc1 ? Fetch(1) : opcode <= 0xd1 ? 1 : _r[Ecx] & 0xffU;
            return Set(op, Shift(reg, Get(op, width), count, width), width);
        }
        case 0xc2:
        {
            const auto bytes = Fetch(2);
            _eip = Pop();
            _r[Esp] += bytes;
            return;
        }
        case 0xc3:
            _eip = Pop();
            return;
        case 0xc6:
        case 0xc7:
        {
            const auto width = opcode == 0xc6 ? 1 : size;
            const auto op = ModRm(reg);
            return Set(op, Fetch(width), width);
        }
        case 0xc9:
            _r[Esp] = _r[Ebp];
            _r[Ebp] = Pop();
            return;
        case 0xe8:
        {
            const auto offset = Fetch(4);
            Push(_eip);
            _eip += offset;
            return;
        }
        case 0xe9:
            _eip += Fetch(4);
            return;
        case 0xeb:
            _eip += FetchSigned8();
            return;
        case 0xf6:
        case 0xf7:
            return Unary(opcode == 0xf6 ? 1 : size);
        case 0xfe:
        case 0xff:
        {
            const auto width = opcode == 0xfe ? 1 : size;
            const auto op = ModRm(reg);
            switch (reg)
            {
            case 0:
            case 1:
            {
                const bool carry = _cf;
                Set(op, Alu(reg == 0 ? 0 : 5, Get(op, width), 1, width), width);
                _cf = carry;
                return;
            }
            case 2:
            {
                const auto target = Get(op, 4);
                Push(_eip);
                _eip = target;
                return;
            }
            case 4:
                _eip = Get(op, 4);
                return;
            case 6:
                return Push(Get(op, 4));
            default:
                break;
            }
            break;
        }
        default:
            break;
        }
        throw Fault("unsupported instruction " + Hex(opcode) + " at " + Hex(_eip - 1));
    }

    void TwoByte(std::uint32_t size)
    {
        const auto opcode = Fetch(1);
        int reg = 0;
        if (opcode >= 0x80 && opcode <= 0x8f)
        {
            const auto offset = Fetch(4);
            if (Condition(opcode & 15))
                _eip += offset;
            return;
        }
        if (opcode >= 0x90 && opcode <= 0x9f)
        {
            const auto op = ModRm(reg);
            return Set(op, Condition(opcode & 15) ? 1 : 0, 1);
        }
        switch (opcode)
        {
        case 0xb6:
        case 0xb7:
        case 0xbe:
        case 0xbf:
        {
            const auto width = (opcode & 1) != 0 ? 2U : 1U;
            const auto op = ModRm(reg);
            auto value = Get(op, width);
            if (opcode >= 0xbe)
                value = width == 1 ? static_cast<std::uint32_t>(static_cast<std::int32_t>(static_cast<std::int8_t>(value)))
                                   : static_cast<std::uint32_t>(static_cast<std::int32_t>(static_cast<std::int16_t>(value)));
            return Set({true, static_cast<std::uint32_t>(reg)}, value, size);
        }
        case 0xaf:
        {
            const auto op = ModRm(reg);
            const auto product =
                static_cast<std::int64_t>(static_cast<std::int32_t>(_r[reg])) * static_cast<std::int32_t>(Get(op, 4));
            _r[reg] = static_cast<std::uint32_t>(product);
            _cf = _of = product != static_cast<std::int32_t>(product);
            return;
        }
        default:
            throw Fault("unsupported instruction 0x0f " + Hex(opcode) + " at " + Hex(_eip - 2));
        }
    }

    void Unary(std::uint32_t size)
    {
        int reg = 0;
        const auto op = ModRm(reg);
        const auto value = Get(op, size);
        switch (reg)
        {
        case 0:
        case 1:
            return Logic(value & Fetch(size), size);
        case 2:
            return Set(op, ~value, size);
        case 3:
        {
            const auto result = Alu(5, 0, value, size);
            Set(op, result, size);
            _cf = value != 0;
            return;
        }
        case 4:
        case 5:
        {
            if (size != 4)
                break;
            if (reg == 4)
            {
                const auto product = std::uint64_t{_r[Eax]} * value;
                _r[Eax] = static_cast<std::uint32_t>(product);
                _r[Edx] = static_cast<std::uint32_t>(product >> 32);
                _cf = _of = _r[Edx] != 0;
            }
            else
            {
                const auto product =
                    static_cast<std::int64_t>(static_cast<std::int32_t>(_r[Eax])) * static_cast<std::int32_t>(value);
                _r[Eax] = static_cast<std::uint32_t>(product);
                _r[Edx] = static_cast<std::uint32_t>(static_cast<std::uint64_t>(product) >> 32);
                _cf = _of = product != static_cast<std::int32_t>(product);
            }
            return;
        }
        case 6:
        case 7:
        {
            if (size != 4 || value == 0)
                break;
            const auto dividend = (std::uint64_t{_r[Edx]} << 32) | _r[Eax];
            if (reg == 6)
            {
                const auto quotient = dividend / value;
                if (quotient > 0xffffffffULL)
                    break;
                _r[Eax] = static_cast<std::uint32_t>(quotient);
                _r[Edx] = static_cast<std::uint32_t>(dividend % value);
            }
            else
            {
                const auto signedDividend = static_cast<std::int64_t>(dividend);
                const auto divisor = static_cast<std::int64_t>(static_cast<std::int32_t>(value));
                if (signedDividend == INT64_MIN && divisor == -1)
                    break;
                const auto quotient = signedDividend / divisor;
                if (quotient != static_cast<std::int32_t>(quotient))
                    break;
                _r[Eax] = static_cast<std::uint32_t>(quotient);
                _r[Edx] = static_cast<std::uint32_t>(signedDividend % divisor);
            }
            return;
        }
        default:
            break;
        }
        throw Fault("unsupported or faulting arithmetic at " + Hex(_eip));
    }

    const PeImage &_image;
    std::uint32_t _base;
    std::uint32_t _heapBase{0}, _heapNext{0}, _stackBase{0}, _firstAlloc{0};
    std::vector<std::uint8_t> _memory;
    std::map<std::uint32_t, std::size_t> _hooks;
    std::array<std::uint32_t, 8> _r{};
    std::uint32_t _eip{0};
    bool _zf{false}, _sf{false}, _cf{false}, _of{false}, _pf{false};
    bool _stopOnFpu{false};
    std::uint32_t _nextProvider{2};
};

// ---- JSON report formatting ----------------------------------------------------------------------------------------

auto EntryKind(std::uint32_t type) -> std::string
{
    switch (type)
    {
    case 0: return "function";
    case 1: return "attribute";
    case 2: return "preference";
    default: return "type " + std::to_string(type);
    }
}

auto SubtypeName(std::uint32_t subtype) -> std::string
{
    static constexpr std::array names{"none", "custom", "decimal", "hex", "float", "percent", "bool", "string"};
    const auto base = subtype & 0xffU;
    return base < names.size() ? names[base] : "subtype " + std::to_string(base);
}

auto FormatValue(Machine &machine, std::uint32_t value, std::uint32_t subtype) -> std::string
{
    switch (subtype & 0xffU)
    {
    case 2:
        return std::to_string(static_cast<std::int32_t>(value));
    case 4:
    case 5:
    {
        const auto number = std::bit_cast<float>(value);
        return std::isfinite(number) ? Number(number) : Escape(Hex(value));
    }
    case 6:
        return value != 0 ? "true" : "false";
    case 7:
        return value == 0 ? "null" : Escape(machine.Text(value));
    default:
        return Escape(Hex(value));
    }
}

auto PluginKind(const std::vector<Registration> &registrations) -> std::string
{
    for (const auto &registration : registrations)
    {
        if (registration.Interface == "MSS pipeline filter")
            return "Miles pipeline filter (FLT)";
        if (registration.Interface == "MSS voice filter")
            return "Miles voice filter, 3D audio (FLT)";
        if (registration.Interface == "ASI codec")
            return "Miles audio codec (ASI)";
    }
    return registrations.empty() ? "Miles RIB plugin" : "Miles RIB plugin (" + registrations.front().Interface + ")";
}

auto FindRibMain(const PeImage &image) -> std::optional<std::uint32_t>
{
    auto main = image.Exports.find("_RIB_Main@8");
    if (main == image.Exports.end())
        main = image.Exports.find("RIB_Main");
    if (main == image.Exports.end() || main->second == 0 || main->second >= image.SizeOfImage)
        return std::nullopt;
    return main->second;
}
} // namespace

auto IsMilesPluginExtension(std::string_view extension) -> bool
{
    const auto lower = Lower(extension);
    return lower == "flt" || lower == "asi" || lower == "m3d";
}

auto ProbeMilesPlugin(std::span<const std::byte> bytes, std::string_view fileName) -> std::optional<MilesPluginRole>
{
    const auto image = LoadPe(bytes, false);
    if (!image || !FindRibMain(*image))
        return std::nullopt;
    if (const auto fromModule = RoleFromExtension(image->DllName))
        return fromModule;
    if (const auto fromFile = RoleFromExtension(fileName))
        return fromFile;
    return MilesPluginRole::Plugin;
}

auto DescribeMilesPlugin(std::span<const std::byte> bytes) -> std::optional<std::string>
{
    auto image = LoadPe(bytes, true);
    if (!image)
        return std::nullopt;
    const auto ribMain = FindRibMain(*image);
    if (!ribMain)
        return std::nullopt;

    std::string error;
    std::optional<Machine> machine;
    std::uint32_t mainResult = 0;
    try
    {
        machine.emplace(*image);
        mainResult = machine->Call(image->ImageBase + *ribMain, {1, 1});
    }
    catch (const Fault &fault)
    {
        error = fault.what();
    }
    const std::vector<Registration> empty;
    const auto &registrations = machine ? machine->Registrations : empty;

    std::string json = "{\n  \"format\": \"Miles Sound System plugin\",\n";
    json += "  \"kind\": " + Escape(PluginKind(registrations)) + ",\n";
    if (!image->DllName.empty())
        json += "  \"module\": " + Escape(image->DllName) + ",\n";
    json += "  \"machine\": \"i386\",\n  \"imageBase\": " + Escape(Hex(image->ImageBase)) + ",\n";
    json += "  \"imageSize\": " + std::to_string(image->SizeOfImage) + ",\n";
    json += "  \"timeStamp\": " + std::to_string(image->TimeStamp) + ",\n";
    json += "  \"linker\": \"" + std::to_string(image->LinkerMajor) + "." + std::to_string(image->LinkerMinor) + "\",\n";
    if (!image->Pdb.empty())
        json += "  \"pdb\": " + Escape(image->Pdb) + ",\n";
    if (!image->VersionInfo.empty())
    {
        json += "  \"versionInfo\": {";
        for (std::size_t i = 0; i < image->VersionInfo.size(); ++i)
        {
            const auto &[key, value] = image->VersionInfo[i];
            json += std::string(i == 0 ? "\n    " : ",\n    ") + Escape(key) + ": " + Escape(value);
        }
        json += "\n  },\n";
    }
    json += "  \"sections\": [";
    for (std::size_t i = 0; i < image->Sections.size(); ++i)
    {
        const auto &s = image->Sections[i];
        json += std::string(i == 0 ? "\n" : ",\n") + "    {\"name\": " + Escape(s.Name) + ", \"rva\": " +
                Escape(Hex(s.VirtualAddress)) + ", \"virtualSize\": " + std::to_string(s.VirtualSize) +
                ", \"rawSize\": " + std::to_string(s.RawSize) + "}";
    }
    json += "\n  ],\n  \"exports\": [";
    bool first = true;
    for (const auto &[name, rva] : image->Exports)
    {
        json += std::string(first ? "" : ", ") + Escape(name);
        first = false;
    }
    json += "],\n  \"imports\": {";
    std::map<std::string, std::vector<std::string>> byDll;
    std::vector<std::string> dllOrder;
    for (const auto &import : image->Imports)
    {
        if (!byDll.contains(import.Dll))
            dllOrder.push_back(import.Dll);
        byDll[import.Dll].push_back(import.Name);
    }
    for (std::size_t i = 0; i < dllOrder.size(); ++i)
    {
        json += std::string(i == 0 ? "\n" : ",\n") + "    " + Escape(dllOrder[i]) + ": [";
        const auto &names = byDll[dllOrder[i]];
        for (std::size_t k = 0; k < names.size(); ++k)
            json += std::string(k == 0 ? "" : ", ") + Escape(names[k]);
        json += "]";
    }
    json += "\n  },\n";
    json += "  \"registration\": " +
            Escape(error.empty() ? (mainResult != 0 ? "complete" : "RIB_Main returned 0") : "failed: " + error) + ",\n";

    std::uint32_t fakeDriver = 0;
    std::uint32_t fakeSample = 0;
    if (machine)
    {
        const auto fakeDig = machine->Alloc(64);
        fakeDriver = machine->Alloc(64);
        fakeSample = machine->Alloc(64);
        if (fakeDig != 0 && fakeDriver != 0)
        {
            machine->WriteU32(fakeDig + 0xc, 44100);
            machine->WriteU32(fakeDriver, fakeDig);
        }
    }

    std::vector<std::uint32_t> providers;
    for (const auto &registration : registrations)
        if (std::find(providers.begin(), providers.end(), registration.Provider) == providers.end())
            providers.push_back(registration.Provider);
    json += "  \"providers\": [";
    for (std::size_t p = 0; p < providers.size(); ++p)
    {
        std::uint32_t providerQuery = 0;
        std::uint32_t fltStartup = 0;
        std::uint32_t openSample = 0;
        std::uint32_t sampleQuery = 0;
        for (const auto &registration : registrations)
        {
            if (registration.Provider != providers[p])
                continue;
            for (const auto &entry : registration.Entries)
            {
                if (entry.Type != 0)
                    continue;
                if (entry.Name == "PROVIDER_query_attribute")
                    providerQuery = entry.Token;
                else if (entry.Name == "FLT_startup")
                    fltStartup = entry.Token;
                else if (entry.Name == "FLTSMP_open_sample")
                    openSample = entry.Token;
                else if (entry.Name == "FLTSMP_sample_attribute")
                    sampleQuery = entry.Token;
            }
        }

        if (machine && fltStartup != 0)
        {
            try
            {
                machine->Call(fltStartup, {}, true);
            }
            catch (const Fault &)
            {
            }
        }

        std::uint32_t sampleState = 0;
        if (machine && openSample != 0 && sampleQuery != 0 && fakeDriver != 0 && fakeSample != 0)
        {
            try
            {
                sampleState = machine->Call(openSample, {fakeDriver, fakeSample}, true);
            }
            catch (const Fault &)
            {
                sampleState = 0;
            }
        }

        std::string providerName;
        std::string providerVersion;
        std::vector<std::map<std::uint32_t, std::string>> interfaceValues(registrations.size());
        for (std::size_t r = 0; r < registrations.size(); ++r)
        {
            const auto &registration = registrations[r];
            if (registration.Provider != providers[p] || !machine)
                continue;
            const bool isProviderInterface =
                providerQuery != 0 && std::any_of(registration.Entries.begin(), registration.Entries.end(),
                                                  [&](const Entry &e) { return e.Type == 0 && e.Token == providerQuery; });
            const bool isSampleInterface =
                sampleState != 0 && sampleQuery != 0 &&
                std::any_of(registration.Entries.begin(), registration.Entries.end(),
                            [&](const Entry &e) { return e.Type == 0 && e.Token == sampleQuery; });
            if (!isProviderInterface && !isSampleInterface)
                continue;
            for (const auto &entry : registration.Entries)
            {
                if (entry.Type != 1 || interfaceValues[r].contains(entry.Token))
                    continue;
                try
                {
                    const auto value = isProviderInterface ? machine->Call(providerQuery, {entry.Token})
                                                           : machine->Call(sampleQuery, {sampleState, entry.Token});
                    interfaceValues[r][entry.Token] = FormatValue(*machine, value, entry.Subtype);
                    if (isProviderInterface && entry.Token == 0xffffff9cU && (entry.Subtype & 0xffU) == 7 && value != 0)
                        providerName = machine->Text(value);
                    if (isProviderInterface && entry.Token == 0xffffff9bU)
                        providerVersion = std::to_string(value >> 8) + "." + std::to_string(value & 0xffU);
                }
                catch (const Fault &)
                {
                }
            }
        }

        json += std::string(p == 0 ? "\n" : ",\n") + "    {\n";
        if (!providerName.empty())
            json += "      \"name\": " + Escape(providerName) + ",\n";
        if (!providerVersion.empty())
            json += "      \"version\": " + Escape(providerVersion) + ",\n";
        json += "      \"interfaces\": [";
        bool firstInterface = true;
        for (std::size_t r = 0; r < registrations.size(); ++r)
        {
            const auto &registration = registrations[r];
            if (registration.Provider != providers[p])
                continue;
            json += std::string(firstInterface ? "\n" : ",\n") + "        {\n          \"name\": " +
                    Escape(registration.Interface) + ",\n";
            firstInterface = false;
            std::string functions;
            std::string properties;
            for (const auto &entry : registration.Entries)
            {
                if (entry.Type == 0)
                {
                    functions += std::string(functions.empty() ? "" : ", ") + Escape(entry.Name);
                    continue;
                }
                properties += std::string(properties.empty() ? "\n" : ",\n") +
                              "            {\"name\": " + Escape(entry.Name) + ", \"kind\": " + Escape(EntryKind(entry.Type)) +
                              ", \"type\": " + Escape(SubtypeName(entry.Subtype));
                if ((entry.Subtype & 0x80000000U) != 0)
                    properties += ", \"readOnly\": true";
                properties += ", \"token\": " + Escape(Hex(entry.Token));
                if (entry.Type == 1)
                    if (const auto value = interfaceValues[r].find(entry.Token); value != interfaceValues[r].end())
                        properties += ", \"value\": " + value->second;
                properties += "}";
            }
            json += "          \"functions\": [" + functions + "],\n";
            json += "          \"properties\": [" + properties + (properties.empty() ? "" : "\n          ") + "]\n        }";
        }
        json += "\n      ]\n    }";
    }
    json += providers.empty() ? "]\n}\n" : "\n  ]\n}\n";
    return json;
}
} // namespace Dud
