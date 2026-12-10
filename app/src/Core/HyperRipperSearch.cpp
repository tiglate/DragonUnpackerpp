// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at http://mozilla.org/MPL/2.0/.

#include "Core/HyperRipper.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <fstream>
#include <optional>
#include <random>
#include <stdexcept>
#include <string_view>
#include <tuple>

#include <zlib.h>

namespace Dup::Core
{
namespace
{
class FileReader : public RipReader
{
  public:
    explicit FileReader(const std::filesystem::path &path) : _stream(path, std::ios::binary)
    {
        if (!_stream)
        {
            throw std::runtime_error("cannot open " + path.string());
        }
        _stream.seekg(0, std::ios::end);
        _size = static_cast<std::int64_t>(_stream.tellg());
        if (_size < 0)
        {
            throw std::runtime_error("cannot get the size of " + path.string());
        }
    }
    [[nodiscard]] auto Size() const -> std::int64_t override
    {
        return _size;
    }
    auto Read(std::int64_t offset, void *buffer, std::size_t length) const -> std::size_t override
    {
        const std::scoped_lock lock(_mutex);
        _stream.clear();
        _stream.seekg(offset);
        _stream.read(static_cast<char *>(buffer), static_cast<std::streamsize>(length));
        return static_cast<std::size_t>(_stream.gcount());
    }

  private:
    mutable std::ifstream _stream;
    mutable std::mutex _mutex;
    std::int64_t _size{0};
};

constexpr std::size_t MAX_DECODED_ITEM = 64 * 1024 * 1024;
constexpr std::size_t MAX_DECODED_TOTAL = 256 * 1024 * 1024;
constexpr std::uint32_t MAX_STREAM_ATTEMPTS = 8192;
constexpr int MAX_DEPTH = 3;
constexpr std::array<const char *, 5> EmbeddedTypes{"ZIP", "FSB5", "UNITYFS", "SHOVELANB", "WFLZ"};

class MemoryReader final : public RipReader
{
  public:
    explicit MemoryReader(std::span<const std::byte> data) : _data(data)
    {
    }
    [[nodiscard]] auto Size() const -> std::int64_t override
    {
        return static_cast<std::int64_t>(_data.size());
    }
    auto Read(std::int64_t offset, void *buffer, std::size_t length) const -> std::size_t override
    {
        if (offset < 0 || offset >= Size())
        {
            return 0;
        }
        const auto at = static_cast<std::size_t>(offset);
        length = std::min(length, _data.size() - at);
        std::memcpy(buffer, _data.data() + at, length);
        return length;
    }

  private:
    std::span<const std::byte> _data;
};

class EmbeddedArchiveSource final : public ArchiveSource
{
  public:
    EmbeddedArchiveSource(const Dudi7::Driver &driver, const std::string &extension) : _driver(driver)
    {
        const auto temp = std::filesystem::temp_directory_path();
        std::random_device random;
        for (int attempt = 0; attempt < 16; ++attempt)
        {
            const auto directory = temp / ("dup-rip-" + std::to_string(random()) + "-" + std::to_string(random()));
            const auto path = directory / ("container." + extension);
            if (std::filesystem::create_directory(directory))
            {
                _path = path;
                return;
            }
        }
        throw std::runtime_error("cannot create an embedded archive directory");
    }
    ~EmbeddedArchiveSource() override
    {
        std::error_code error;
        std::filesystem::remove_all(_path.parent_path(), error);
    }
    void Write(const RipReader &reader, std::int64_t offset, std::int64_t size, const std::stop_token &stop) const
    {
        std::ofstream stream(_path, std::ios::binary);
        std::array<char, 64 * 1024> buffer{};
        while (size > 0 && !stop.stop_requested())
        {
            const auto length = static_cast<std::size_t>(std::min<std::int64_t>(size, buffer.size()));
            if (reader.Read(offset, buffer.data(), length) != length || !stream.write(buffer.data(), static_cast<std::streamsize>(length)))
            {
                throw std::runtime_error("cannot stage embedded archive");
            }
            size -= static_cast<std::int64_t>(length);
            offset += static_cast<std::int64_t>(length);
        }
        stream.close();
        if (!stream)
        {
            throw std::runtime_error("cannot finish staging embedded archive");
        }
    }
    [[nodiscard]] auto Open() const -> std::unique_ptr<Dudi7::IArchive> override
    {
        return _driver.Open(_path);
    }
    [[nodiscard]] auto GetTitle() const -> std::string override
    {
        return _path.filename().string();
    }
    [[nodiscard]] auto GetPath() const -> std::filesystem::path override
    {
        return {};
    }

  private:
    const Dudi7::Driver &_driver;
    std::filesystem::path _path;
};

struct Inflater
{
    z_stream Stream{};
    bool Initialized{inflateInit2(&Stream, 15 + 32) == Z_OK};
    ~Inflater()
    {
        if (Initialized)
        {
            inflateEnd(&Stream);
        }
    }
};

struct DecodedStream
{
    std::shared_ptr<const std::vector<std::byte>> Bytes;
    std::int64_t End{0};
};

auto HasExtension(std::string_view path, std::string_view extension) -> bool
{
    if (path.size() <= extension.size() || path[path.size() - extension.size() - 1] != '.')
    {
        return false;
    }
    const auto suffix = path.substr(path.size() - extension.size());
    return std::equal(suffix.begin(), suffix.end(), extension.begin(), [](char actual, char expected) {
        return (actual >= 'A' && actual <= 'Z' ? actual + ('a' - 'A') : actual) == expected;
    });
}

class RipSearch
{
  public:
    RipSearch(const HyperRipper::Options &options, const Dudi7::Driver *driver, const std::stop_token &stop)
        : _options(options), _driver(driver), _stop(stop)
    {
    }

    auto Run(const std::filesystem::path &path, const std::function<void(std::int64_t, std::int64_t)> &progress) -> RipReport
    {
        if (_driver != nullptr && !_stop.stop_requested())
        {
            ReadArchive(std::make_shared<DriverArchiveSource>(*_driver, path), {}, 0);
        }
        if (_options.ScanSignatures && !_stop.stop_requested())
        {
            try
            {
                const FileReader reader(path);
                if (progress)
                    progress(0, reader.Size());
                if (_report.Diagnostics.ArchiveFormat != "SHOVELANB" || _options.DeepScan || !_options.SkipInsideFound)
                    ScanSource(reader, {}, {}, 0, progress);
                else if (progress)
                    progress(reader.Size(), reader.Size());
            }
            catch (const std::runtime_error &error)
            {
                if (_report.Diagnostics.ArchiveFormat.empty())
                    throw;
                RecordArchiveError(std::string("Raw scan failed: ") + error.what());
            }
        }
        return std::move(_report);
    }

  private:
    auto ReadArchive(const std::shared_ptr<const ArchiveSource> &source, const std::string &parent, int depth,
                     std::optional<std::int64_t> physicalBase = {}) -> bool
    {
        try
        {
            const auto archive = source->Open();
            const auto &format = archive->GetFormatId();
            const bool soundBank = format == "FSB5";
            const bool animation = format == "SHOVELANB";
            if (depth == 0)
            {
                _report.Diagnostics.ArchiveFormat = archive->GetFormatId();
            }
            for (std::int64_t index = 0; index < archive->GetEntryCount() && !_stop.stop_requested(); ++index)
            {
                if (depth != 0 && _embeddedEntries == 100000)
                {
                    ++_report.Diagnostics.LimitsReached;
                    break;
                }
                if (depth != 0)
                    ++_embeddedEntries;
                const auto entry = archive->GetEntry(index);
                if (entry.Size < 0)
                {
                    ++_report.Diagnostics.DecodeFailures;
                    continue;
                }
                auto name = entry.Name;
                const auto &separator = archive->GetDirSeparator();
                if (separator.size() == 1 && separator[0] != '\\')
                {
                    std::replace(name.begin(), name.end(), separator[0], '\\');
                }
                // The FMOD driver can open an FSB5 inside the root bank directly.
                // Reopening that same byte range would list and decode the samples twice.
                if (soundBank && depth == 0)
                {
                    _rootSamples.emplace(entry.Offset, entry.Size, name);
                }
                if (soundBank && physicalBase && entry.Offset >= 0 &&
                    entry.Offset <= INT64_MAX - *physicalBase &&
                    _rootSamples.contains({*physicalBase + entry.Offset, entry.Size, name}))
                {
                    continue;
                }
                const auto entryPath = parent + name;
                const auto dot = name.find_last_of(".\\");
                const auto extension = dot != std::string::npos && name[dot] == '.' ? name.substr(dot + 1) : std::string{};
                // A nested ANB's source entry is already represented by the parent archive or the carved range.
                if (animation && depth != 0 && HasExtension(name, "anb"))
                    continue;
                RippedFile file(entry.Offset, entry.Size, format, extension);
                file.SourcePath = entryPath;
                file.Archive = source;
                file.EntryIndex = index;
                file.DataX = entry.DataX;
                file.DataY = entry.DataY;
                _report.Files.push_back(std::move(file));

                // The ANB driver lists its decoded textures directly. Searching those again spends the decoding
                // budget on known pixel data, and searching its source entry would reopen the same ANB.
                if (entry.Size == 0 || animation || !_options.ScanSignatures ||
                    (format == "UnityAssetsStream" && name.starts_with("source\\")))
                {
                    continue;
                }
                if (depth >= MAX_DEPTH || _entryScans == 4096 || static_cast<std::uint64_t>(entry.Size) > DecodeLimit())
                {
                    ++_report.Diagnostics.LimitsReached;
                    continue;
                }
                ++_entryScans;
                if (ReadEntry(*archive, index, entryPath, depth + 1) && depth == 0 && format == "SHOVELPAK")
                    _openedAnimations.emplace(entry.Offset, entry.Size);
            }
            return true;
        }
        catch (const Dudi7::Error &error)
        {
            if (depth == 0 && error.GetStatus() == DUDI7_ERR_NOTFORMAT)
                _report.Diagnostics.ArchiveUnrecognized = true;
            else
            {
                RecordArchiveError(error.what());
            }
        }
        return false;
    }

    void RecordArchiveError(std::string error)
    {
        ++_report.Diagnostics.DecodeFailures;
        if (_report.Diagnostics.ArchiveError.empty())
        {
            _report.Diagnostics.ArchiveError = std::move(error);
        }
    }

    [[nodiscard]] auto DecodeLimit() const -> std::size_t
    {
        return std::min(MAX_DECODED_ITEM, _decodeBudget);
    }

    auto ReadEntry(const Dudi7::IArchive &archive, std::int64_t index, const std::string &path, int depth) -> bool
    {
        const auto limit = DecodeLimit();
        auto bytes = std::make_shared<std::vector<std::byte>>();
        const auto status = archive.Extract(index, [&](std::span<const std::byte> data) {
            if (_stop.stop_requested() || data.size() > limit - bytes->size())
            {
                return false;
            }
            bytes->insert(bytes->end(), data.begin(), data.end());
            _decodeBudget -= data.size();
            return true;
        });
        if (status == DUDI7_ERR_CANCELLED && !_stop.stop_requested())
        {
            ++_report.Diagnostics.LimitsReached;
        }
        else if (status == DUDI7_OK)
        {
            if (archive.GetFormatId() == "WFLZ")
                ++_report.Diagnostics.DecodedStreams;
            const MemoryReader reader(*bytes);
            if (_driver != nullptr && HasExtension(path, "anb") && bytes->size() >= 4 &&
                std::memcmp(bytes->data(), "YCSN", 4) == 0 &&
                ReadEmbedded(reader, RippedFile(0, reader.Size(), "SHOVELANB", "anb"), path, depth))
                return true;
            ScanSource(reader, bytes, path, depth);
        }
        else if (!_stop.stop_requested())
        {
            const char *reason = status == DUDI7_ERR_UNSUPPORTED ? "unsupported archive entry encoding" : "archive entry extraction failed";
            RecordArchiveError(path + " — " + reason + " (" + std::to_string(status) + ")");
        }
        return false;
    }

    void ScanSource(const RipReader &reader, const std::shared_ptr<const std::vector<std::byte>> &bytes, const std::string &parent,
                    int depth, const std::function<void(std::int64_t, std::int64_t)> &progress = {})
    {
        if (_stop.stop_requested() || reader.Size() == 0)
        {
            return;
        }
        auto options = _options;
        if (_driver != nullptr && !options.Types.empty())
        {
            options.Types.insert(EmbeddedTypes.begin(), EmbeddedTypes.end());
        }
        auto files = HyperRipper::Scan(reader, options, progress, _stop, &_report.Diagnostics);
        std::vector<std::pair<std::int64_t, std::int64_t>> ranges;
        for (auto &file : files)
        {
            if (_stop.stop_requested())
            {
                return;
            }
            if (_options.DeepScan && _options.SkipInsideFound && file.CandidateEvidence.empty())
            {
                ranges.emplace_back(file.Offset, file.Offset + file.Size);
            }
            if (depth == 0 && file.Type == "SHOVELANB" && _openedAnimations.contains({file.Offset, file.Size}))
                continue;
            const bool container = std::ranges::find(EmbeddedTypes, file.Type) != EmbeddedTypes.end();
            const bool isRootArchive = container && depth == 0 && file.Offset == 0 && file.Size == reader.Size() &&
                                       !_report.Diagnostics.ArchiveFormat.empty();
            const auto position = file.Type + "@" + std::to_string(file.Offset);
            const auto path = parent.empty() ? position : parent + "\\" + position;
            if (_driver != nullptr && container && !isRootArchive)
            {
                ReadEmbedded(reader, file, path, depth + 1);
            }
            const bool selected = _options.Types.empty() || _options.Types.contains(file.Type);
            const bool alreadyListed = bytes && file.Offset == 0 && file.Size == reader.Size() && !container &&
                                       HasExtension(parent, file.Extension);
            if (selected && !isRootArchive && !alreadyListed)
            {
                file.Decoded = bytes;
                if (bytes)
                {
                    file.SourcePath = path + "." + file.Extension;
                }
                _report.Files.push_back(std::move(file));
            }
        }
        if (_options.DeepScan && depth < MAX_DEPTH)
        {
            std::sort(ranges.begin(), ranges.end());
            ScanCompression(reader, parent, depth, ranges);
        }
    }

    auto ReadEmbedded(const RipReader &reader, const RippedFile &file, const std::string &path, int depth) -> bool
    {
        if (depth > MAX_DEPTH || _embeddedAttempts == 256 ||
            static_cast<std::uint64_t>(file.Size) > std::min(MAX_DECODED_ITEM, _embeddedBudget))
        {
            ++_report.Diagnostics.LimitsReached;
            return false;
        }
        ++_embeddedAttempts;
        _embeddedBudget -= static_cast<std::size_t>(file.Size);
        try
        {
            const auto source = std::make_shared<EmbeddedArchiveSource>(*_driver, file.Extension);
            source->Write(reader, file.Offset, file.Size, _stop);
            if (!_stop.stop_requested())
            {
                return ReadArchive(source, path + "\\", depth, depth == 1 ? std::optional(file.Offset) : std::nullopt);
            }
        }
        catch (const std::exception &error)
        {
            RecordArchiveError(error.what());
        }
        return false;
    }

    auto Inflate(const RipReader &reader, std::int64_t start, bool gzip) -> DecodedStream
    {
        Inflater inflater;
        if (!inflater.Initialized)
        {
            throw std::runtime_error("cannot initialize decompression");
        }
        auto &stream = inflater.Stream;
        auto bytes = std::make_shared<std::vector<std::byte>>();
        std::array<unsigned char, 4096> input{};
        std::array<std::byte, 32 * 1024> output{};
        const auto limit = DecodeLimit();
        auto position = start;
        while (!_stop.stop_requested())
        {
            if (stream.avail_in == 0)
            {
                if (position - start >= static_cast<std::int64_t>(MAX_DECODED_ITEM) || _compressedBudget == 0)
                {
                    ++_report.Diagnostics.LimitsReached;
                    return {};
                }
                const auto length = std::min({input.size(), _compressedBudget, MAX_DECODED_ITEM - static_cast<std::size_t>(position - start)});
                const auto got = reader.Read(position, input.data(), length);
                if (got == 0)
                {
                    break;
                }
                position += static_cast<std::int64_t>(got);
                _compressedBudget -= got;
                stream.next_in = input.data();
                stream.avail_in = static_cast<uInt>(got);
            }
            stream.next_out = reinterpret_cast<Bytef *>(output.data());
            stream.avail_out = static_cast<uInt>(output.size());
            const int status = inflate(&stream, Z_NO_FLUSH);
            const auto produced = output.size() - stream.avail_out;
            if (produced > limit - bytes->size())
            {
                ++_report.Diagnostics.LimitsReached;
                return {};
            }
            bytes->insert(bytes->end(), output.begin(), output.begin() + static_cast<std::ptrdiff_t>(produced));
            _decodeBudget -= produced;
            if (status == Z_STREAM_END)
            {
                return {std::move(bytes), position - stream.avail_in};
            }
            if (status != Z_OK)
            {
                break;
            }
        }
        if (!_stop.stop_requested())
        {
            if (gzip)
            {
                ++_report.Diagnostics.DecodeFailures;
            }
            else
            {
                // A two-byte zlib header is only a guess until the stream and its checksum validate.
                ++_report.Diagnostics.Rejected;
            }
        }
        return {};
    }

    void ScanCompression(const RipReader &reader, const std::string &parent, int depth,
                         const std::vector<std::pair<std::int64_t, std::int64_t>> &ranges)
    {
        if (reader.Size() < 3)
        {
            return;
        }
        std::vector<unsigned char> block(static_cast<std::size_t>(std::min<std::int64_t>(reader.Size(), 256 * 1024 + 2)));
        auto range = ranges.begin();
        std::int64_t skipUntil = 0;
        for (std::int64_t position = 0; position <= reader.Size() - 3 && !_stop.stop_requested();)
        {
            const auto got = reader.Read(position, block.data(), block.size());
            if (got < 3)
            {
                break;
            }
            for (std::int64_t offset = position; offset <= position + static_cast<std::int64_t>(got) - 3 && !_stop.stop_requested();)
            {
                while (range != ranges.end() && range->first <= offset)
                {
                    skipUntil = std::max(skipUntil, range->second);
                    ++range;
                }
                if (offset < skipUntil)
                {
                    offset = skipUntil;
                    continue;
                }
                const auto i = static_cast<std::size_t>(offset - position);
                const auto candidate = offset++;
                const bool gzip = block[i] == 0x1f && block[i + 1] == 0x8b && block[i + 2] == 8;
                const bool zlib = (block[i] & 15) == 8 && block[i] <= 0x78 && (block[i + 1] & 32) == 0 &&
                                  ((block[i] << 8) | block[i + 1]) % 31 == 0 && (block[i + 2] & 6) != 6;
                if (!gzip && !zlib)
                {
                    continue;
                }
                if (_streamAttempts == MAX_STREAM_ATTEMPTS || _compressedBudget == 0 || _decodeBudget == 0)
                {
                    ++_report.Diagnostics.LimitsReached;
                    return;
                }
                ++_streamAttempts;
                ++_report.Diagnostics.Candidates;
                auto stream = Inflate(reader, candidate, gzip);
                if (stream.Bytes)
                {
                    if (_options.SkipInsideFound)
                    {
                        skipUntil = stream.End;
                    }
                    ++_report.Diagnostics.DecodedStreams;
                    const auto name = std::string(gzip ? "gzip@" : "zlib@") + std::to_string(candidate);
                    ScanSource(MemoryReader(*stream.Bytes), stream.Bytes, parent.empty() ? name : parent + "\\" + name, depth + 1);
                }
            }
            position = std::max(position + static_cast<std::int64_t>(got - 2), skipUntil);
        }
    }

    const HyperRipper::Options &_options;
    const Dudi7::Driver *_driver;
    const std::stop_token &_stop;
    RipReport _report;
    std::set<std::tuple<std::int64_t, std::int64_t, std::string>> _rootSamples;
    std::set<std::pair<std::int64_t, std::int64_t>> _openedAnimations;
    std::size_t _decodeBudget{MAX_DECODED_TOTAL};
    std::size_t _compressedBudget{MAX_DECODED_TOTAL};
    std::size_t _embeddedBudget{MAX_DECODED_TOTAL};
    std::uint32_t _streamAttempts{0};
    std::uint32_t _embeddedAttempts{0};
    std::uint32_t _entryScans{0};
    std::uint32_t _embeddedEntries{0};
};
} // namespace

auto HyperRipper::Scan(const std::filesystem::path &file) -> std::vector<RippedFile>
{
    return Scan(file, Options{});
}

auto HyperRipper::Scan(const std::filesystem::path &file, const Options &options) -> std::vector<RippedFile>
{
    const FileReader reader(file);
    return Scan(reader, options, {}, std::stop_token{});
}

auto HyperRipper::Search(const std::filesystem::path &file, const Options &options, const Dudi7::Driver *driver,
                         const std::function<void(std::int64_t, std::int64_t)> &progress, const std::stop_token &stop) -> RipReport
{
    return RipSearch(options, driver, stop).Run(file, progress);
}

} // namespace Dup::Core
