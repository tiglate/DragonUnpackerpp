// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at http://mozilla.org/MPL/2.0/.

// Stand-alone Unity serialized files: the data files of a player (globalgamemanagers, levelN,
// sharedassetsN.assets, resources.assets...). Raw objects and supported conversions are listed
// under "objects/" (see UnitySerial and UnityExport),
// the data they keep in the companion files (.resS, .resource) is read from the files of the
// same folder. The files have no marker: the header must be consistent (size of the file,
// version 17 to 22) and the whole list of types and objects must be readable.

#include <filesystem>

#include "PathUtil.h"
#include "Registry.h"
#include "UnityObjects.h"
#include "codecs/UnitySerial.h"

namespace Dud
{
namespace
{
constexpr int SrcShift = 40; // positions: source number (0 = the file) and offset

auto SameText(const std::string &a, const std::string &b) -> bool
{
    return ToLower(a) == ToLower(b);
}

auto FindSibling(const std::string &own, const std::string &base) -> std::string
{
    const auto slash = own.find_last_of("/\\");
    const auto dir = slash == std::string::npos ? std::string{} : own.substr(0, slash + 1);
    if (FileExists(dir + base))
        return dir + base;
    std::error_code error;
    const auto folder = dir.empty() ? std::filesystem::path(".") : PathOf(dir);
    for (std::filesystem::directory_iterator it(folder, error), end; !error && it != end; it.increment(error))
    {
        const auto name = Utf8Of(it->path().filename());
        if (SameText(name, base) && it->is_regular_file(error))
            return dir + name;
    }
    return {};
}

auto IsSidecar(const std::string &path) -> bool
{
    const auto extension = ToLower(ExtensionOf(path));
    return extension == ".ress" || extension == ".resource";
}

class UnityAssetsArchive : public UnityObjectArchive
{
  public:
    static auto Check(Reader &stream) -> bool
    {
        return CheckSerialized(stream) || (IsSidecar(stream.Path()) && FindOwner(stream.Path()) != nullptr);
    }

    void Parse() override
    {
        if (IsSidecar(_stream->Path()) && !CheckSerialized(*_stream))
        {
            ParseSidecar();
            return;
        }
        _formatId = "UnityAssets";
        _dirSeparator = "/";
        AddObjects(0, _stream->Size(), "objects/");
        AddRawObjects();
        const std::string filename = FileNameOf(_stream->Path());
        Add("source/" + filename, 0, _stream->Size());
        const auto dot = filename.find_last_of('.');
        const std::string stem = filename.substr(0, dot);
        for (const std::string &base : {filename, stem})
            for (const char *ext : {".resS", ".resource"})
            {
                int64_t position;
                ResolveStream(base + ext, 0, 0, position, true);
            }
        for (size_t i = 0; i < _sources.size(); ++i)
        {
            const Source &source = _sources[i];
            if (source.Listed)
                AddSource(i);
        }
        UseStreamOffsets();
    }

    auto Extract(int64_t index, const Sink &sink) -> int32_t override
    {
        const Entry &entry = _entries[static_cast<size_t>(index)];
        if (entry.DataX > 0)
            return ExtractVirtual(_virt[static_cast<size_t>(entry.DataX) - 1], sink);
        return StreamRange(entry.Offset, entry.Size, sink);
    }

  protected:
    auto ReadAt(int64_t pos, int64_t len, void *dst) -> bool override
    {
        Reader *src = SourceAt(pos);
        pos &= (static_cast<int64_t>(1) << SrcShift) - 1;
        if (src == nullptr || len < 0 || len > src->Size() - pos)
            return false;
        if (len == 0)
            return true;
        src->Seek(pos);
        return src->Read(dst, static_cast<size_t>(len)) == static_cast<size_t>(len);
    }

    auto ResolveSerializedFile(const std::string &path, int64_t &pos, int64_t &size) -> bool override
    {
        if (!ResolveSibling(FileNameOf(path), 0, 0, pos, false))
            return false;
        size = SourceAt(pos)->Size();
        return true;
    }

    // The data streams are files of the folder of the archive (same name, case may differ)
    auto ResolveStream(const std::string &path, int64_t off, int64_t size, int64_t &pos, bool listSource) -> bool override
    {
        return ResolveSibling(FileNameOf(path), off, size, pos, listSource);
    }

  private:
    static auto CheckSerialized(Reader &stream) -> bool
    {
        if (stream.Size() < 48)
            return false;
        stream.Seek(0);
        uint8_t hdr[24];
        if (stream.Read(hdr, 24) != 24)
            return false;
        const uint32_t ver = (static_cast<uint32_t>(hdr[8]) << 24) | (static_cast<uint32_t>(hdr[9]) << 16) |
                             (static_cast<uint32_t>(hdr[10]) << 8) | hdr[11];
        if (ver < 17 || ver > 22)
            return false;
        int64_t size;
        if (ver < 22)
            size = (static_cast<int64_t>(hdr[4]) << 24) | (static_cast<int64_t>(hdr[5]) << 16) |
                   (static_cast<int64_t>(hdr[6]) << 8) | hdr[7];
        else
        {
            stream.Seek(24);
            if (stream.Read(hdr, 8) != 8)
                return false;
            size = static_cast<int64_t>((static_cast<uint64_t>(hdr[0]) << 56) | (static_cast<uint64_t>(hdr[1]) << 48) |
                                        (static_cast<uint64_t>(hdr[2]) << 40) | (static_cast<uint64_t>(hdr[3]) << 32) |
                                        (static_cast<uint64_t>(hdr[4]) << 24) | (static_cast<uint64_t>(hdr[5]) << 16) |
                                        (static_cast<uint64_t>(hdr[6]) << 8) | hdr[7]);
        }
        if (size != stream.Size())
            return false;
        UnitySerialized serialized(
            [&stream](int64_t pos, int64_t len, void *dst) -> bool {
                if (pos < 0 || pos > stream.Size() || len < 0 || len > stream.Size() - pos)
                    return false;
                if (len == 0)
                    return true;
                stream.Seek(pos);
                return stream.Read(dst, static_cast<size_t>(len)) == static_cast<size_t>(len);
            },
            0, stream.Size());
        return serialized.Load();
    }

    static auto FindOwner(const std::string &path) -> std::unique_ptr<Reader>
    {
        const auto stem = ChangeFileExt(FileNameOf(path), "");
        for (const auto &name : {stem, stem + ".assets"})
        {
            if (name.empty() || name == "." || name == "..")
                continue;
            if (const auto sibling = FindSibling(path, name); !sibling.empty())
            {
                try
                {
                    auto file = std::make_unique<Reader>(sibling);
                    if (CheckSerialized(*file))
                        return file;
                }
                catch (const Error &)
                {
                    // A missing or unreadable sibling is not the owner.
                }
            }
        }
        return {};
    }

    void ParseSidecar()
    {
        auto owner = FindOwner(_stream->Path());
        if (owner == nullptr)
            Fail(DUDI7_ERR_NOTFORMAT, "Unity resource stream has no readable serialized companion");
        constexpr int64_t sidecarSource = 1;
        const auto name = FileNameOf(_stream->Path());
        _sources.push_back({name, std::move(_stream), true});
        _stream = std::move(owner);
        _formatId = "UnityAssetsStream";
        _dirSeparator = "/";
        AddObjects(0, _stream->Size(), "objects/", false);
        std::erase_if(_entries, [this](const Entry &entry) {
            return entry.DataX <= 0 || (_virt[static_cast<size_t>(entry.DataX) - 1].Pos >> SrcShift) != sidecarSource;
        });
        AddSource(0);
        UseStreamOffsets();
    }

    void AddSource(size_t index)
    {
        const auto &source = _sources[index];
        UfsVirt v;
        v.Pos = static_cast<int64_t>(index + 1) << SrcShift;
        v.Plan.PayloadLen = source.File->Size();
        AddVirt(v);
        Add("source/" + source.Name, v.Pos, v.Plan.PayloadLen, static_cast<int64_t>(_virt.size()));
    }

    void UseStreamOffsets()
    {
        // (the positions of the data streams carry the number of their file, not wanted in the listing)
        for (Entry &entry : _entries)
            entry.Offset &= (static_cast<int64_t>(1) << SrcShift) - 1;
    }

    struct Source
    {
        std::string Name;
        std::unique_ptr<Reader> File;
        bool Listed = false;
    };

    auto ResolveSibling(const std::string &base, int64_t off, int64_t size, int64_t &pos, bool listed) -> bool
    {
        if (base.empty() || base == "." || base == ".." || base.find(':') != std::string::npos || off < 0 || size < 0)
            return false;
        const std::string &own = _stream->Path();
        if (SameText(base, FileNameOf(own)))
        {
            if (size > _stream->Size() - off)
                return false;
            pos = off;
            return true;
        }
        for (size_t i = 0; i < _sources.size(); ++i)
            if (_sources[i].Name == base)
            {
                if (size > _sources[i].File->Size() - off)
                    return false;
                _sources[i].Listed |= listed;
                pos = (static_cast<int64_t>(i + 1) << SrcShift) + off;
                return true;
            }
        const auto found = FindSibling(own, base);
        if (found.empty())
            return false;
        for (size_t i = 0; i < _sources.size(); ++i)
        {
            auto &source = _sources[i];
            std::error_code error;
            const auto &sourcePath = source.File->Path();
            if (sourcePath == found || (SameText(source.Name, base) &&
                                        std::filesystem::equivalent(PathOf(sourcePath), PathOf(found), error)))
            {
                if (size > source.File->Size() - off)
                    return false;
                source.Listed |= listed;
                pos = (static_cast<int64_t>(i + 1) << SrcShift) + off;
                return true;
            }
        }
        std::unique_ptr<Reader> file;
        try
        {
            file = std::make_unique<Reader>(found);
        }
        catch (const Error &)
        {
            return false;
        }
        if (size > file->Size() - off)
            return false;
        _sources.push_back({base, std::move(file), listed});
        pos = (static_cast<int64_t>(_sources.size()) << SrcShift) + off;
        return true;
    }

    auto SourceAt(int64_t pos) -> Reader *
    {
        const auto source = static_cast<size_t>(pos >> SrcShift);
        if (source == 0)
            return _stream.get();
        return source <= _sources.size() ? _sources[source - 1].File.get() : nullptr;
    }

    std::vector<Source> _sources;
};
} // namespace

void RegisterUnityAssets()
{
    Register<UnityAssetsArchive>("*.ASSETS;*.resS;*.RESS;*.RESOURCE",
                                 "Unity serialized file and resource streams (*.ASSETS, *.RESS, *.RESOURCE, levelN, globalgamemanagers)");
}
} // namespace Dud
