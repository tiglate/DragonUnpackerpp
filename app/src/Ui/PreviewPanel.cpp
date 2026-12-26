// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at http://mozilla.org/MPL/2.0/.

#include "Ui/PreviewPanel.h"

#include "Core/OofExport.h"
#include "Core/SinBspScene.h"
#include "Core/SinExport.h"
#include "Core/PngEncoder.h"
#include "Ui/ImageViewer.h"
#include "Ui/MeshViewer.h"
#include "Ui/RigViewer.h"
#include "Ui/ModelViewer.h"
#include "Ui/StructuredText.h"

#include <spdlog/spdlog.h>

#include <QAudioOutput>
#include <QComboBox>
#include <QCoreApplication>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontDatabase>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QMediaPlayer>
#include <QMenu>
#include <QMessageBox>
#include <QMovie>
#include <QPlainTextEdit>
#include <QPluginLoader>
#include <QPushButton>
#include <QRawFont>
#include <QSaveFile>
#include <QSlider>
#include <QSpinBox>
#include <QHBoxLayout>
#include <QStackedWidget>
#include <QToolButton>
#include <QVBoxLayout>
#include <QVideoWidget>

#include <map>

namespace Dup::Ui
{
namespace
{
auto FormatTime(qint64 milliseconds) -> QString
{
    const qint64 seconds = milliseconds / 1000;
    return QString("%1:%2").arg(seconds / 60).arg(seconds % 60, 2, 10, QChar('0'));
}

// Generated Requiem glTF files refer to game art slots in material extras.
// Embed the images already resolved for the viewer and retain every original
// mesh, skin, animation, accessor, and lightmap in the source document.
auto EmbedArtTextures(const Core::PreviewResult &result) -> std::string
{
    if (!result.Rig || result.ModelDocument.empty() || result.RigTextures.empty())
        return result.ModelDocument;
    std::map<int, const Core::DecodedImage *> pictures;
    for (std::size_t i = 0; i < result.Rig->Parts.size() && i < result.RigTextures.size(); ++i)
        if (result.Rig->Parts[i].ArtSlot >= 0 && result.RigTextures[i])
            pictures.emplace(result.Rig->Parts[i].ArtSlot, result.RigTextures[i].get());
    if (pictures.empty())
        return result.ModelDocument;

    auto root = QJsonDocument::fromJson(QByteArray::fromStdString(result.ModelDocument)).object();
    if (root.isEmpty())
        return result.ModelDocument;
    auto materials = root["materials"].toArray();
    auto images = root["images"].toArray();
    auto textures = root["textures"].toArray();
    std::map<int, qsizetype> textureIndices;
    bool changed = false;
    for (qsizetype i = 0; i < materials.size(); ++i)
    {
        auto material = materials[i].toObject();
        const auto extras = material["extras"].toObject();
        const auto slot = extras["artSlot"].toInt(-1);
        const auto picture = pictures.find(slot);
        if (picture == pictures.end())
            continue;
        const auto &image = *picture->second;
        if (image.Width == 0 || image.Height == 0)
            continue;
        auto pbr = material["pbrMetallicRoughness"].toObject();
        if (pbr.contains("baseColorTexture"))
            continue;
        if (!textureIndices.contains(slot))
        {
            const auto png = Core::EncodePng(image);
            if (!png)
                continue;
            const auto encoded = QByteArray(reinterpret_cast<const char *>(png->data()), static_cast<qsizetype>(png->size())).toBase64();
            const auto imageIndex = images.size();
            images.append(QJsonObject{{"uri", QStringLiteral("data:image/png;base64,") + QString::fromLatin1(encoded)}});
            textureIndices.emplace(slot, textures.size());
            textures.append(QJsonObject{{"source", imageIndex}});
        }
        const double uvSize = extras["uvSize"].toDouble(1);
        QJsonObject info{{"index", textureIndices.at(slot)}};
        info["extensions"] = QJsonObject{{"KHR_texture_transform", QJsonObject{
            {"scale", QJsonArray{uvSize / image.Width, uvSize / image.Height}}}}};
        pbr["baseColorTexture"] = info;
        material["pbrMetallicRoughness"] = pbr;
        materials[i] = material;
        changed = true;
    }
    if (!changed)
        return result.ModelDocument;
    root["materials"] = materials;
    root["images"] = images;
    root["textures"] = textures;
    auto extensions = root["extensionsUsed"].toArray();
    if (!extensions.contains(QStringLiteral("KHR_texture_transform")))
        extensions.append(QStringLiteral("KHR_texture_transform"));
    root["extensionsUsed"] = extensions;
    return QJsonDocument(root).toJson(QJsonDocument::Compact).toStdString();
}

/// Why no backend of Qt Multimedia can be loaded (GStreamer is not installed, for example), empty if one can. To be asked
/// before the first object of Qt Multimedia is made: without a backend, Qt 6.4 crashes in the constructor of QMediaPlayer.
auto MediaBackendError() -> QString
{
    QString error = "Qt Multimedia";
    for (const QString &path : QCoreApplication::libraryPaths())
    {
        const QDir directory(path + "/multimedia");
        for (const QString &name : directory.entryList(QDir::Files))
        {
            QPluginLoader loader(directory.filePath(name));
            if (loader.load())
            {
                return {};
            }
            error = loader.errorString();
        }
    }
    return error;
}
} // namespace

PreviewPanel::PreviewPanel(QWidget *parent)
    : QWidget(parent), _pages(new QStackedWidget(this)), _imagePage(new QWidget(this)), _image(new ImageViewer(_imagePage)), _mesh(new MeshViewer(this)), _model(new ModelViewer(this)), _rig(new RigViewer(this)), _text(new QPlainTextEdit(this)),
      _structuredText(new StructuredText(_text)), _fontPage(new QWidget(this)), _fontFamily(new QComboBox(_fontPage)), _fontSize(new QSpinBox(_fontPage)), _fontSample(new QPlainTextEdit(_fontPage)),
      _message(new QLabel(this)), _audioPage(new QWidget(this)), _audioInfo(new QLabel(_audioPage)), _playButton(new QPushButton(tr("Play"), _audioPage)),
      _position(new QSlider(Qt::Horizontal, _audioPage)), _note(new QLabel(this)),
      _export(new QToolButton(this)), _details(new QToolButton(this))
{
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    layout->addWidget(_pages, 1);
    auto *actions = new QHBoxLayout();
    actions->addStretch();
    actions->addWidget(_details);
    actions->addWidget(_export);
    layout->addLayout(actions);
    layout->addWidget(_note);
    _export->setText(tr("Export"));
    _export->setPopupMode(QToolButton::InstantPopup);
    auto *exportMenu = new QMenu(_export);
    _exportObj = exportMenu->addAction(tr("Current pose as OBJ…"), this, [this] { ExportModel(false); });
    _exportGltf = exportMenu->addAction(tr("Animation as glTF…"), this, [this] { ExportModel(true); });
    _exportDemo = exportMenu->addAction(tr("Demo report as JSON…"), this, &PreviewPanel::ExportDemoReport);
    _exportResource = exportMenu->addAction(tr("Resource report as JSON…"), this, &PreviewPanel::ExportResourceReport);
    _exportEntities = exportMenu->addAction(tr("Map entities as ENT…"), this, &PreviewPanel::ExportMapEntities);
    _export->setMenu(exportMenu);
    _details->setObjectName("resourceDetails");
    connect(_details, &QToolButton::clicked, this, [this] {
        if (!_visualPage)
            return;
        const bool showDetails = _pages->currentWidget() != _text;
        if (showDetails)
            _structuredText->Show(_resourceReport, "json", false);
        _pages->setCurrentWidget(showDetails ? _text : _visualPage);
        _details->setText(showDetails ? tr("Preview") : tr("Details"));
    });
    _note->setContentsMargins(6, 2, 6, 2);
    // a long note (the textures of a model) wraps instead of setting the minimum width of the window
    _note->setWordWrap(true);
    _note->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Minimum);
    _note->setStyleSheet("color: palette(placeholder-text);");
    _note->hide();

    _text->setReadOnly(true);
    _text->setLineWrapMode(QPlainTextEdit::NoWrap);
    _text->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    _fontFamily->setAccessibleName(tr("Font family"));
    _fontFamily->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    _fontSize->setAccessibleName(tr("Size"));
    _fontSize->setRange(8, 144);
    _fontSize->setValue(24);
    _fontSize->setSuffix(" pt");
    _fontSample->setAccessibleName(tr("Sample text"));
    _fontSample->setPlainText("The quick brown fox jumps over the lazy dog.\n\n"
                              "ABCDEFGHIJKLMNOPQRSTUVWXYZ\nabcdefghijklmnopqrstuvwxyz\n"
                              "0123456789\n!?\"'&@#$%+-*/()[]");
    auto *fontLayout = new QVBoxLayout(_fontPage);
    auto *fontControls = new QHBoxLayout();
    fontControls->addWidget(_fontFamily, 1);
    fontControls->addWidget(_fontSize);
    fontLayout->addLayout(fontControls);
    fontLayout->addWidget(_fontSample, 1);
    connect(_fontFamily, &QComboBox::currentTextChanged, this, &PreviewPanel::UpdateFontSample);
    connect(_fontSize, &QSpinBox::valueChanged, this, &PreviewPanel::UpdateFontSample);

    _message->setAlignment(Qt::AlignCenter);
    _message->setWordWrap(true);

    auto *audioLayout = new QVBoxLayout(_audioPage);
    _mediaError = MediaBackendError();
    if (_mediaError.isEmpty())
    {
        _video = new QVideoWidget(_audioPage);
        _player = new QMediaPlayer(this);
        _output = new QAudioOutput(this);
        audioLayout->addWidget(_video, 1);
        _video->hide();
    }
    else
    {
        spdlog::warn("sounds and videos cannot be played: {}", _mediaError.toStdString());
        _audioInfo->setWordWrap(true); // the reason has the path of a library
        _playButton->setEnabled(false);
        _position->setEnabled(false);
    }
    audioLayout->addWidget(_audioInfo, 0, Qt::AlignHCenter);
    audioLayout->addWidget(_position);
    audioLayout->addWidget(_playButton, 0, Qt::AlignHCenter);

    _pages->addWidget(_message);
    auto *imageLayout = new QVBoxLayout(_imagePage);
    imageLayout->setContentsMargins(0, 0, 0, 0);
    imageLayout->setSpacing(0);
    auto *zoomBar = new QHBoxLayout();
    zoomBar->setContentsMargins(4, 2, 4, 2);
    const auto zoomButton = [&](const QString &text, const QString &tip, auto action) {
        auto *button = new QToolButton(_imagePage);
        button->setText(text);
        button->setToolTip(tip);
        button->setAutoRaise(true);
        button->setMinimumWidth(28);
        connect(button, &QToolButton::clicked, this, action);
        zoomBar->addWidget(button);
    };
    zoomButton("\u2212", tr("Zoom out (Ctrl+wheel down, -)"), [this] { _image->ZoomOut(); });
    zoomButton("+", tr("Zoom in (Ctrl+wheel up, +)"), [this] { _image->ZoomIn(); });
    zoomButton("1:1", tr("Actual size (0)"), [this] { _image->SetZoom(1.0); });
    zoomButton(tr("Fit"), tr("Fit to the panel (F)"), [this] { _image->FitToWindow(); });
    zoomBar->addStretch(1);
    imageLayout->addLayout(zoomBar);
    imageLayout->addWidget(_image, 1);
    _pages->addWidget(_imagePage);
    _pages->addWidget(_mesh);
    _pages->addWidget(_model);
    _pages->addWidget(_rig);
    _pages->addWidget(_text);
    _pages->addWidget(_fontPage);
    _pages->addWidget(_audioPage);

    if (_player != nullptr)
    {
        _player->setAudioOutput(_output);
        _player->setVideoOutput(_video);
        connect(_playButton, &QPushButton::clicked, this, [this] {
            if (_player->playbackState() == QMediaPlayer::PlayingState)
            {
                _player->pause();
            }
            else
            {
                _player->play();
            }
        });
        connect(_player, &QMediaPlayer::playbackStateChanged, this, [this](QMediaPlayer::PlaybackState state) {
            _playButton->setText(state == QMediaPlayer::PlayingState ? tr("Pause") : tr("Play"));
        });
        connect(_player, &QMediaPlayer::durationChanged, this, [this](qint64 duration) { _position->setRange(0, static_cast<int>(duration)); });
        connect(_player, &QMediaPlayer::positionChanged, this, [this](qint64 position) {
            if (!_position->isSliderDown())
            {
                _position->setValue(static_cast<int>(position));
            }
            _audioInfo->setText(tr("%1 / %2").arg(FormatTime(position), FormatTime(_player->duration())));
        });
        connect(_position, &QSlider::sliderMoved, this, [this](int value) { _player->setPosition(value); });
        connect(_player, &QMediaPlayer::errorOccurred, this, [this](QMediaPlayer::Error, const QString &text) {
            _audioInfo->setText(_video->isVisible() ? text : tr("Cannot play this sound: %1").arg(text));
        });
    }
    ShowMessage(tr("Select an entry to preview it"));
}

PreviewPanel::~PreviewPanel()
{
    StopMedia();
    StopMovie();
    UnloadFont();
}

void PreviewPanel::UpdateFontSample()
{
    if (_fontFamily->currentIndex() < 0)
        return;
    const auto family = _fontFamily->currentText();
    const auto pointSize = _fontSize->value();
    QFont font = QFontDatabase::styles(family).contains(_fontStyle)
                     ? QFontDatabase::font(family, _fontStyle, pointSize)
                     : QFont(family, pointSize);
    font.setStyleStrategy(QFont::NoFontMerging);
    _fontSample->setFont(font);
    if (_description != family)
    {
        _description = family;
        if (_pages->currentWidget() == _fontPage)
            emit DescriptionChanged(_description);
    }
}

void PreviewPanel::StopMovie()
{
    _movie.reset();
    _movieBuffer.reset();
    _movieBytes.clear();
}

void PreviewPanel::StartMovie(const Core::PreviewResult &result)
{
    _movieBytes = QByteArray(reinterpret_cast<const char *>(result.Bytes.data()), static_cast<qsizetype>(result.Bytes.size()));
    _movieBuffer = std::make_unique<QBuffer>(&_movieBytes);
    _movieBuffer->open(QIODevice::ReadOnly);
    _movie = std::make_unique<QMovie>(_movieBuffer.get(), QByteArray::fromStdString(result.Extension));
    if (_movie->frameCount() < 2)
    {
        StopMovie();
        return;
    }
    connect(_movie.get(), &QMovie::frameChanged, this, [this](int) { _image->ShowFrame(_movie->currentImage()); });
    _description += tr(", %1 frames").arg(_movie->frameCount());
    _movie->start();
}

void PreviewPanel::UnloadFont()
{
    if (_fontId < 0)
        return;
    _fontFamily->clear();
    _fontSample->setFont(QFont{});
    _fontStyle.clear();
    QFontDatabase::removeApplicationFont(_fontId);
    _fontId = -1;
}

void PreviewPanel::StopMedia()
{
    // Qt's GStreamer backend reports a GLib-GObject-CRITICAL (g_object_unref on a null object) when the source of a player
    // that has none is cleared, and this runs for every entry that is previewed: only touch it when it has a source
    if (!_mediaLoaded)
    {
        return;
    }
    _mediaLoaded = false;
    _player->stop();
    _player->setSource({});
    if (_audioBuffer.isOpen())
    {
        _audioBuffer.close();
    }
}

void PreviewPanel::ShowMessage(const QString &text)
{
    StopMedia();
    StopMovie();
    UnloadFont();
    ClearModelExport();
    _demoReport.clear();
    ClearResourceReport();
    _export->hide();
    _message->setText(text);
    _pages->setCurrentWidget(_message);
    _note->hide();
    _description.clear();
    emit DescriptionChanged(_description);
}

void PreviewPanel::ClearModelExport()
{
    _sinScene.reset();
    _exportMesh.reset();
    _exportOof.reset();
    _exportMap.reset();
    _modelDocument.clear();
    _modelDocumentExtension.clear();
    _exportObj->setVisible(false);
    _exportGltf->setVisible(false);
}

void PreviewPanel::ExportModel(bool gltf)
{
    const auto extension = gltf ? QStringLiteral("gltf") : QStringLiteral("obj");
    const auto filter = gltf ? QStringLiteral("glTF (*.gltf)") : QStringLiteral("OBJ (*.obj)");
    // Snapshot the selected entry before showing the modal save dialog.
    const auto scene = _sinScene;
    const auto mesh = _exportMesh;
    const auto oof = _exportOof;
    const auto map = _exportMap;
    const auto document = _modelDocumentExtension == extension.toStdString() ? _modelDocument : std::string{};
    const auto seconds = _rig->GetPlaybackSeconds();
    const auto path = ChooseExportPath(_sinName, extension, filter);
    if (path.isEmpty())
        return;
    if (!document.empty())
        WriteExport(path, document);
    else if (map && gltf)
        WriteExport(path, Core::ExportSinBspGltf(*map));
    else if (scene)
        WriteExport(path, gltf ? Core::ExportSinGltf(*scene) : Core::ExportSinObj(*scene, seconds));
    else if (mesh)
        WriteExport(path, Core::ExportMesh(*mesh, gltf));
    else if (oof && oof->Model)
        WriteExport(path, gltf ? Core::ExportOofGltf(*oof) : Core::ExportOofObj(*oof->Model));
}

void PreviewPanel::ExportDemoReport()
{
    const auto report = _demoReport;
    const auto path = ChooseExportPath(_demoName, QStringLiteral("json"), QStringLiteral("JSON (*.json)"));
    if (!path.isEmpty())
        WriteExport(path, report);
}

void PreviewPanel::ExportResourceReport()
{
    const auto report = _resourceReport;
    const auto path = ChooseExportPath(_resourceName, QStringLiteral("json"), QStringLiteral("JSON (*.json)"));
    if (!path.isEmpty())
        WriteExport(path, report);
}

void PreviewPanel::ClearResourceReport()
{
    _resourceReport.clear();
    _mapEntities.clear();
    _visualPage = nullptr;
    _details->hide();
    _exportResource->setVisible(false);
    _exportEntities->setVisible(false);
}

void PreviewPanel::ExportMapEntities()
{
    const auto entities = _mapEntities;
    const auto path = ChooseExportPath(_resourceName, QStringLiteral("ent"), QStringLiteral("ENT (*.ent)"));
    if (!path.isEmpty())
        WriteExport(path, entities);
}

auto PreviewPanel::ChooseExportPath(const QString &name, const QString &suffix, const QString &filter) -> QString
{
    QFileDialog dialog(this, tr("Export"), name + '.' + suffix, filter);
    dialog.setAcceptMode(QFileDialog::AcceptSave);
    dialog.setDefaultSuffix(suffix);
    return dialog.exec() == QDialog::Accepted ? dialog.selectedFiles().value(0) : QString{};
}

void PreviewPanel::WriteExport(const QString &path, std::string_view contents)
{
    QSaveFile file(path);
    const auto size = static_cast<qint64>(contents.size());
    if (contents.empty() || !file.open(QIODevice::WriteOnly) || file.write(contents.data(), size) != size || !file.commit())
        QMessageBox::warning(this, tr("Export"), tr("Cannot write %1").arg(path));
}

void PreviewPanel::ShowMedia(const Core::PreviewResult &result)
{
    StopMedia();
    const bool video = result.Kind == Core::PreviewKind::VIDEO;
    if (_player == nullptr)
    {
        _audioInfo->setText(tr("Cannot play this sound: %1").arg(_mediaError));
        _pages->setCurrentWidget(_audioPage);
        return;
    }
    _video->setVisible(video);
    _audioPage->layout()->setAlignment(video ? Qt::Alignment{} : Qt::AlignVCenter);
    if (result.MediaPath.empty())
    {
        _audioBuffer.setData(QByteArray(reinterpret_cast<const char *>(result.Bytes.data()), static_cast<qsizetype>(result.Bytes.size())));
        _audioBuffer.open(QIODevice::ReadOnly);
        _player->setSourceDevice(&_audioBuffer, QUrl("file:///preview." + QString::fromStdString(result.Extension)));
    }
    else
    {
        const auto path = std::filesystem::absolute(result.MediaPath).u8string();
        _player->setSource(QUrl::fromLocalFile(QString::fromUtf8(reinterpret_cast<const char *>(path.data()), path.size())));
    }
    _mediaLoaded = true;
    _position->setValue(0);
    const auto extension = QString::fromStdString(result.Extension).toUpper();
    _audioInfo->setText(video ? extension : tr("Sound (%1, %2)").arg(extension, QString::number(result.EntrySize / 1024) + " KB"));
    _pages->setCurrentWidget(_audioPage);
}

void PreviewPanel::ShowResult(const Core::PreviewResult &result)
{
    StopMovie();
    UnloadFont();
    ClearModelExport();
    _demoReport.clear();
    ClearResourceReport();
    _export->hide();
    _description.clear();
    switch (result.Kind)
    {
    case Core::PreviewKind::IMAGE: {
        StopMedia();
        const QImage image(result.Image.Rgba.data(), static_cast<int>(result.Image.Width), static_cast<int>(result.Image.Height),
                           static_cast<qsizetype>(result.Image.Width) * 4, QImage::Format_RGBA8888);
        _image->ShowImage(image.copy());
        _pages->setCurrentWidget(_imagePage);
        _description = tr("Image %1 x %2").arg(result.Image.Width).arg(result.Image.Height);
        break;
    }
    case Core::PreviewKind::IMAGE_FILE: {
        StopMedia();
        QImage image;
        if (image.loadFromData(reinterpret_cast<const uchar *>(result.Bytes.data()), static_cast<int>(result.Bytes.size()), result.Extension.c_str()))
        {
            _image->ShowImage(image);
            _pages->setCurrentWidget(_imagePage);
            _description = tr("Image %1 x %2").arg(image.width()).arg(image.height());
            if (result.Extension == "gif" || result.Extension == "webp")
                StartMovie(result);
        }
        else
        {
            ShowMessage(tr("Cannot decode the image"));
            return;
        }
        break;
    }
    case Core::PreviewKind::FONT: {
        StopMedia();
        const QByteArray bytes(reinterpret_cast<const char *>(result.Bytes.data()), static_cast<qsizetype>(result.Bytes.size()));
        _fontId = QFontDatabase::addApplicationFontFromData(bytes);
        const auto families = _fontId < 0 ? QStringList{} : QFontDatabase::applicationFontFamilies(_fontId);
        if (families.isEmpty())
        {
            ShowMessage(tr("Cannot decode the font"));
            return;
        }
        // Prefer the style in the file when the same family has other styles installed.
        _fontStyle = QRawFont(bytes, _fontSize->value()).styleName();
        _fontFamily->addItems(families);
        _pages->setCurrentWidget(_fontPage);
        break;
    }
    case Core::PreviewKind::MESH:
        StopMedia();
        _mesh->SetMesh(result.Geometry);
        _pages->setCurrentWidget(_mesh);
        _description = _mesh->GetDescription();
        break;
    case Core::PreviewKind::MODEL:
        StopMedia();
        _model->SetScene(result.Scene);
        if (_modelPose)
        {
            _model->SetAnimation(true, *_modelPose);
        }
        _pages->setCurrentWidget(_model);
        _description = _model->GetDescription();
        break;
    case Core::PreviewKind::RIG:
        StopMedia();
        _rig->SetScene(result.Rig, result.RigTextures);
        if (_modelAnimation)
        {
            _rig->SelectAnimation(*_modelAnimation);
        }
        if (_modelPose)
        {
            _rig->SetPosition(*_modelPose);
        }
        _pages->setCurrentWidget(_rig);
        _description = _rig->GetDescription();
        break;
    case Core::PreviewKind::TEXT:
        StopMedia();
        _structuredText->Show(result.Text, result.Extension, result.TextTruncated);
        _pages->setCurrentWidget(_text);
        _description = tr("Text");
        if (!result.DemoName.empty())
        {
            _demoReport = result.Text;
            _demoName = QFileInfo(QString::fromStdString(result.DemoName)).fileName();
            _exportObj->setVisible(false);
            _exportGltf->setVisible(false);
            _exportDemo->setVisible(true);
            _export->show();
        }
        break;
    case Core::PreviewKind::HEX:
        StopMedia();
        _structuredText->ShowPlain(QString::fromStdString(result.Text));
        _pages->setCurrentWidget(_text);
        _description = tr("Hex dump");
        break;
    case Core::PreviewKind::AUDIO:
        ShowMedia(result);
        _description = tr("Sound");
        break;
    case Core::PreviewKind::VIDEO:
        ShowMedia(result);
        _description = QString::fromStdString(result.Extension).toUpper();
        break;
    case Core::PreviewKind::ERROR_MESSAGE:
        ShowMessage(tr("Cannot preview: %1").arg(QString::fromStdString(result.Message)));
        return;
    case Core::PreviewKind::NONE:
        ShowMessage(result.Message.empty() ? tr("No preview") : tr("No preview (%1)").arg(QString::fromStdString(result.Message)));
        return;
    }
    if (!result.ResourceReport.empty())
    {
        _resourceReport = result.ResourceReport;
        _mapEntities = result.MapEntities;
        _resourceName = QFileInfo(QString::fromStdString(result.ResourceName)).fileName();
        _exportObj->setVisible(false);
        _exportGltf->setVisible(false);
        _exportDemo->setVisible(false);
        _exportResource->setVisible(true);
        _exportEntities->setVisible(!_mapEntities.empty());
        _export->show();
        if (_pages->currentWidget() != _text)
        {
            _visualPage = _pages->currentWidget();
            _details->setText(tr("Details"));
            _details->show();
        }
    }
    if (!result.ModelName.empty())
    {
        _sinName = QFileInfo(QString::fromStdString(result.ModelName)).fileName();
        _modelDocument = result.Kind == Core::PreviewKind::RIG ? EmbedArtTextures(result) : result.ModelDocument;
        if (result.Kind == Core::PreviewKind::MESH)
        {
            _exportMesh = result.Geometry;
            if (!_modelDocument.empty())
                _modelDocumentExtension = "obj";
        }
        else if (result.Kind == Core::PreviewKind::MODEL)
            _exportOof = result.Scene;
        else if (result.Kind == Core::PreviewKind::RIG)
        {
            _exportMap = result.Map;
            if (_modelDocument.empty())
                _sinScene = result.Rig;
            else
                _modelDocumentExtension = "gltf";
        }
        const bool obj = _sinScene || _exportMesh || _exportOof;
        const bool gltf = _sinScene || _exportOof || (_exportMesh && _modelDocument.empty()) || _modelDocumentExtension == "gltf";
        const bool animated = _sinScene && !_sinScene->VertexFrames.empty();
        _exportObj->setText(animated ? tr("Current pose as OBJ…") : tr("Model as OBJ…"));
        _exportGltf->setText(animated ? tr("Animation as glTF…") : tr("Model as glTF…"));
        _exportObj->setVisible(obj);
        _exportGltf->setVisible(gltf);
        _exportDemo->setVisible(false);
        _export->setVisible(obj || gltf || !result.ResourceReport.empty());
    }
    if (result.Message.empty())
    {
        _note->hide();
    }
    else
    {
        _note->setText(QString::fromStdString(result.Message));
        _note->show();
    }
    emit DescriptionChanged(_description);
}
} // namespace Dup::Ui
