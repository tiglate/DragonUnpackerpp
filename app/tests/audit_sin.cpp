// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at http://mozilla.org/MPL/2.0/.

// Opt-in corpus audit, invoked by tools/audit_sin.py. No game files are
// installed with the tests or written by this program.
#include "Core/ArchiveSource.h"
#include "Core/PreviewWorker.h"

#include <QBuffer>
#include <QCoreApplication>
#include <QImage>
#include <QImageReader>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

#include <algorithm>
#include <condition_variable>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <mutex>
#include <optional>

namespace
{
using namespace Dup::Core;

auto String(std::string_view value) -> QString
{
    return QString::fromUtf8(value.data(), static_cast<qsizetype>(value.size()));
}

void Write(QJsonObject record)
{
    std::cout << QJsonDocument(record).toJson(QJsonDocument::Compact).constData() << '\n';
}

auto Describe(const PreviewResult &result) -> QJsonObject
{
    QString status = "partial";
    QString reason;
    QJsonArray outputs;
    QJsonObject extent;
    const auto &extension = result.Extension;
    switch (result.Kind)
    {
    case PreviewKind::IMAGE:
        outputs.append("rgba");
        extent["width"] = static_cast<qint64>(result.Image.Width);
        extent["height"] = static_cast<qint64>(result.Image.Height);
        if (extension == "tga")
        {
            status = "complete";
            reason = "TGA pixels decoded";
        }
        else
            reason = "Image preview decoded; remaining format fields and related resources need validation";
        break;
    case PreviewKind::IMAGE_FILE: {
        QImage image;
        if (image.loadFromData(reinterpret_cast<const uchar *>(result.Bytes.data()),
                               static_cast<int>(result.Bytes.size()), extension.c_str()))
        {
            outputs.append("rgba");
            extent["width"] = image.width();
            extent["height"] = image.height();
            status = "complete";
            reason = "Qt image pixels decoded";
            if (extension == "gif")
            {
                // every picture up to the end of the file, against the count that the reader finds in the blocks
                QBuffer buffer;
                buffer.setData(reinterpret_cast<const char *>(result.Bytes.data()), static_cast<qsizetype>(result.Bytes.size()));
                buffer.open(QIODevice::ReadOnly);
                QImageReader reader(&buffer, "gif");
                const int expected = reader.imageCount();
                int frames = 0;
                while (frames < expected && !reader.read().isNull())
                    ++frames;
                extent["frames"] = frames;
                if (frames == expected && frames > 0)
                    reason = "All the GIF frames decoded";
                else
                {
                    status = "partial";
                    reason = String("GIF frames decoded: " + std::to_string(frames) + " of " + std::to_string(expected));
                }
            }
        }
        else
        {
            status = "unsupported";
            reason = "Qt image decoder rejected the bytes";
        }
        break;
    }
    case PreviewKind::MESH:
        outputs.append("mesh");
        if (result.Geometry)
        {
            extent["vertices"] = static_cast<qint64>(result.Geometry->Positions.size() / 3);
            extent["triangles"] = static_cast<qint64>(result.Geometry->Triangles.size() / 3);
        }
        reason = "Geometry decoded; scene attributes and dependencies need validation";
        break;
    case PreviewKind::MODEL:
        outputs.append("model");
        reason = "Model preview decoded; complete scene and animation export need validation";
        break;
    case PreviewKind::RIG:
        outputs.append("rig");
        if (result.Rig)
            extent["parts"] = static_cast<qint64>(result.Rig->Parts.size());
        reason = "Model or animation preview decoded; complete scene attributes and dependencies need validation";
        break;
    case PreviewKind::TEXT:
        outputs.append("text");
        extent["text_bytes"] = static_cast<qint64>(result.Text.size());
        if (result.Message.find("compatible SiN model and animation") != std::string::npos)
        {
            status = "dependency-missing";
            reason = "The file is decoded alone; the game has no matching part for it";
            break;
        }
        reason = result.TextTruncated ? "Text preview truncated" : "Text/report decoded; format semantics and references need validation";
        break;
    case PreviewKind::AUDIO:
    case PreviewKind::VIDEO:
        outputs.append(result.Kind == PreviewKind::AUDIO ? "audio-route" : "video-route");
        reason = "Routed to the media backend; codec decoding and playback not verified";
        break;
    case PreviewKind::FONT:
        outputs.append("font-route");
        reason = "Routed to the font backend; font rendering not verified";
        break;
    case PreviewKind::HEX:
        outputs.append("hex");
        status = "unsupported";
        reason = "Hexadecimal preview only";
        if (result.Message.find("compatible SiN model and animation") != std::string::npos ||
            result.Message.find("needs a palette") != std::string::npos)
        {
            status = "dependency-missing";
            reason = String(result.Message);
        }
        break;
    case PreviewKind::NONE:
        status = result.EntrySize == 0 ? "complete" : "unsupported";
        reason = result.EntrySize == 0 ? "Empty entry" : "No decoded preview";
        break;
    case PreviewKind::ERROR_MESSAGE:
        status = "error";
        reason = "Preview operation failed";
        break;
    }
    if (!result.ResourceReport.empty() || !result.DemoName.empty())
        outputs.append("json-report");
    if (!result.MapEntities.empty())
        outputs.append("entities");

    QJsonObject record{
        {"status", status},
        {"reason", reason},
        {"decoded_outputs", outputs},
        {"extent", extent},
        {"dependency_resolution", status == "dependency-missing" ? "missing" : "unverified"},
        {"preview_message", String(result.Message)}
    };
    if (result.Detected)
    {
        record["detected_format"] = String(result.Detected->Id);
        record["format_description"] = String(result.Detected->Description);
        record["confidence"] = result.Detected->Confidence;
    }
    return record;
}

class PreviewProbe
{
  public:
    PreviewProbe() : _worker([this](PreviewResult result) {
        {
            std::scoped_lock lock(_mutex);
            _result = std::move(result);
        }
        _ready.notify_one();
    })
    {
    }

    auto Get(const std::shared_ptr<const ArchiveSource> &source, const Dup::Dudi7::EntryInfo &entry,
             const std::string &format, std::int64_t index) -> QJsonObject
    {
        _worker.Submit({++_generation, source, index, entry.Name, format});
        std::unique_lock lock(_mutex);
        _ready.wait(lock, [&] { return _result && _result->Generation == _generation; });
        auto result = std::move(*_result);
        _result.reset();
        lock.unlock();
        return Describe(result);
    }

  private:
    std::mutex _mutex;
    std::condition_variable _ready;
    std::optional<PreviewResult> _result;
    std::uint64_t _generation{0};
    PreviewWorker _worker;
};

void AuditArchive(const Dup::Dudi7::Driver &driver, const std::filesystem::path &file)
{
    auto source = std::make_shared<DriverArchiveSource>(driver, file);
    auto archive = source->Open();
    PreviewProbe probe;
    for (std::int64_t index = 0; index < archive->GetEntryCount(); ++index)
    {
        const auto entry = archive->GetEntry(index);
        auto record = probe.Get(source, entry, archive->GetFormatId(), index);
        record["container"] = String(file.string());
        record["name"] = String(entry.Name);
        record["size"] = static_cast<qint64>(entry.Size);
        record["driver_index"] = static_cast<qint64>(index);
        record["driver_format"] = String(archive->GetFormatId());
        record["route"] = "archive-preview";
        Write(record);
    }
}

void AuditLoose(const Dup::Dudi7::Driver &driver, const std::filesystem::path &file)
{
    const auto size = std::filesystem::file_size(file);
    std::ifstream stream(file, std::ios::binary);
    if (!stream)
        throw std::runtime_error("Cannot open loose file");
    const auto count = std::min<std::uintmax_t>(size, PreviewWorker::MAX_IMAGE_BYTES);
    std::vector<std::byte> bytes(static_cast<std::size_t>(count));
    if (count != 0 && !stream.read(reinterpret_cast<char *>(bytes.data()), static_cast<std::streamsize>(count)))
        throw std::runtime_error("Cannot read loose file");
    auto result = PreviewWorker::Prepare(file.filename().string(), "", bytes, static_cast<std::int64_t>(size));
    result.Detected = IdentifyFile(std::span<const std::byte>(bytes).first(std::min(bytes.size(), FILE_TYPE_HEAD_BYTES)),
                                  static_cast<std::int64_t>(size), file.filename().string());
    auto record = Describe(result);
    record["route"] = "standalone-core-preview";
    record["name"] = String(file.string());
    record["size"] = static_cast<qint64>(size);
    try
    {
        auto source = std::make_shared<DriverArchiveSource>(driver, file);
        auto archive = source->Open();
        if (archive->GetEntryCount() == 1)
        {
            PreviewProbe probe;
            auto actual = probe.Get(source, archive->GetEntry(0), archive->GetFormatId(), 0);
            actual["name"] = String(file.string());
            actual["size"] = static_cast<qint64>(size);
            actual["route"] = "standalone-driver-preview";
            record = std::move(actual);
        }
        else if (archive->GetFormatId() == "PEMODULE")
        {
            // the report of the structure; the sections and resources are its other entries
            PreviewProbe probe;
            auto actual = probe.Get(source, archive->GetEntry(0), archive->GetFormatId(), 0);
            actual["name"] = String(file.string());
            actual["size"] = static_cast<qint64>(size);
            actual["route"] = "standalone-driver-report";
            actual["standalone_driver_entries"] = static_cast<qint64>(archive->GetEntryCount());
            record = std::move(actual);
        }
        else
        {
            record["standalone_driver_entries"] = static_cast<qint64>(archive->GetEntryCount());
            // Do not infer decoding from the fact that the driver opened a container.
        }
        record["driver_format"] = String(archive->GetFormatId());
        record["standalone_driver_opened"] = true;
    }
    catch (const std::exception &err)
    {
        record["standalone_driver_opened"] = false;
        record["standalone_driver_error"] = String(err.what());
        if (record["status"] == "complete")
        {
            record["status"] = "partial";
            record["reason"] = "Core decoder succeeded; standalone archive route unavailable";
        }
    }
    Write(record);
}
} // namespace

int main(int argc, char **argv)
{
    QCoreApplication application(argc, argv);
    if (argc < 4 || (std::string_view(argv[2]) != "archive" && std::string_view(argv[2]) != "loose"))
    {
        std::cerr << "Usage: sin_asset_probe PLUGIN archive|loose FILE [FILE ...]\n";
        return 2;
    }
    try
    {
        const auto driver = Dup::Dudi7::Driver::Load(argv[1]);
        for (int index = 3; index < argc; ++index)
        {
            try
            {
                if (std::string_view(argv[2]) == "archive")
                    AuditArchive(*driver, argv[index]);
                else
                    AuditLoose(*driver, argv[index]);
            }
            catch (const std::exception &err)
            {
                Write({{"name", String(argv[index])}, {"status", "error"}, {"reason", String(err.what())}});
            }
        }
    }
    catch (const std::exception &err)
    {
        std::cerr << err.what() << '\n';
        return 1;
    }
}
