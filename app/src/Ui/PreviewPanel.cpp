// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at http://mozilla.org/MPL/2.0/.

#include "Ui/PreviewPanel.h"

#include "Ui/ImageViewer.h"
#include "Ui/MeshViewer.h"
#include "Ui/RigViewer.h"
#include "Ui/ModelViewer.h"

#include <QAudioOutput>
#include <QFontDatabase>
#include <QImage>
#include <QLabel>
#include <QMediaPlayer>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSlider>
#include <QHBoxLayout>
#include <QStackedWidget>
#include <QToolButton>
#include <QVBoxLayout>
#include <QVideoWidget>

namespace Dup::Ui
{
namespace
{
auto FormatTime(qint64 milliseconds) -> QString
{
    const qint64 seconds = milliseconds / 1000;
    return QString("%1:%2").arg(seconds / 60).arg(seconds % 60, 2, 10, QChar('0'));
}
} // namespace

PreviewPanel::PreviewPanel(QWidget *parent)
    : QWidget(parent), _pages(new QStackedWidget(this)), _imagePage(new QWidget(this)), _image(new ImageViewer(_imagePage)), _mesh(new MeshViewer(this)), _model(new ModelViewer(this)), _rig(new RigViewer(this)), _text(new QPlainTextEdit(this)),
      _message(new QLabel(this)), _audioPage(new QWidget(this)), _audioInfo(new QLabel(_audioPage)), _video(new QVideoWidget(_audioPage)), _playButton(new QPushButton(tr("Play"), _audioPage)),
      _position(new QSlider(Qt::Horizontal, _audioPage)), _player(new QMediaPlayer(this)), _output(new QAudioOutput(this)), _note(new QLabel(this))
{
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    layout->addWidget(_pages, 1);
    layout->addWidget(_note);
    _note->setContentsMargins(6, 2, 6, 2);
    // a long note (the textures of a model) wraps instead of setting the minimum width of the window
    _note->setWordWrap(true);
    _note->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Minimum);
    _note->setStyleSheet("color: palette(placeholder-text);");
    _note->hide();

    _text->setReadOnly(true);
    _text->setLineWrapMode(QPlainTextEdit::NoWrap);
    _text->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    _message->setAlignment(Qt::AlignCenter);
    _message->setWordWrap(true);

    auto *audioLayout = new QVBoxLayout(_audioPage);
    audioLayout->addWidget(_video, 1);
    _video->hide();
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
    _pages->addWidget(_audioPage);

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
    ShowMessage(tr("Select an entry to preview it"));
}

PreviewPanel::~PreviewPanel()
{
    StopMedia();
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
    _message->setText(text);
    _pages->setCurrentWidget(_message);
    _note->hide();
    _description.clear();
    emit DescriptionChanged(_description);
}

void PreviewPanel::ShowMedia(const Core::PreviewResult &result)
{
    StopMedia();
    const bool video = result.Kind == Core::PreviewKind::VIDEO;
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
        }
        else
        {
            ShowMessage(tr("Cannot decode the image"));
            return;
        }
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
        _text->setPlainText(QString::fromUtf8(result.Text.data(), static_cast<qsizetype>(result.Text.size())));
        _pages->setCurrentWidget(_text);
        _description = tr("Text");
        break;
    case Core::PreviewKind::HEX:
        StopMedia();
        _text->setPlainText(QString::fromStdString(result.Text));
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
