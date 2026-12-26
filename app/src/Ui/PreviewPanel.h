// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at http://mozilla.org/MPL/2.0/.

#pragma once

#include "Core/PreviewWorker.h"

#include <QBuffer>
#include <QWidget>

#include <memory>
#include <optional>

class QAudioOutput;
class QAction;
class QComboBox;
class QLabel;
class QMediaPlayer;
class QMovie;
class QPlainTextEdit;
class QPushButton;
class QSlider;
class QSpinBox;
class QStackedWidget;
class QToolButton;
class QVideoWidget;

namespace Dup::Ui
{
class ImageViewer;
class MeshViewer;
class ModelViewer;
class RigViewer;
class StructuredText;

/// The "Viewer" panel: shows the preview prepared by the worker.
class PreviewPanel : public QWidget
{
    Q_OBJECT

  public:
    explicit PreviewPanel(QWidget *parent = nullptr);
    ~PreviewPanel() override;

    void ShowMessage(const QString &text);
    void ShowResult(const Core::PreviewResult &result);
    [[nodiscard]] auto GetImageViewer() const -> ImageViewer *
    {
        return _image;
    }
    /// Test hook: the models are shown animated at this position (0 to 1) instead of in their rest pose.
    void SetModelPose(double u)
    {
        _modelPose = u;
    }
    /// Test hook: the skinned models start in this animation.
    void SetModelAnimation(int index)
    {
        _modelAnimation = index;
    }
    /// Test hook: the viewer of skinned models.
    [[nodiscard]] auto GetRigViewer() const -> RigViewer *
    {
        return _rig;
    }
    /// A short description of what is shown (for the status bar and the inspector), "" when nothing.
    [[nodiscard]] auto GetDescription() const -> const QString &
    {
        return _description;
    }

  signals:
    void DescriptionChanged(const QString &description);

  private:
    /// Plays the pictures of an animated file, if there are several.
    void StartMovie(const Core::PreviewResult &result);
    void StopMovie();
    void UpdateFontSample();
    void UnloadFont();
    void ExportModel(bool gltf);
    void ClearModelExport();
    void ExportDemoReport();
    void ExportResourceReport();
    void ExportMapEntities();
    void ClearResourceReport();
    [[nodiscard]] auto ChooseExportPath(const QString &name, const QString &suffix, const QString &filter) -> QString;
    void WriteExport(const QString &path, std::string_view contents);
    void ShowMedia(const Core::PreviewResult &result);
    void StopMedia();

    QStackedWidget *_pages;
    QWidget *_imagePage; // the zoom buttons and the viewer
    ImageViewer *_image;
    QByteArray _movieBytes; // an animated picture that is playing
    std::unique_ptr<QBuffer> _movieBuffer;
    std::unique_ptr<QMovie> _movie;
    MeshViewer *_mesh;
    ModelViewer *_model;
    RigViewer *_rig;
    QPlainTextEdit *_text;
    StructuredText *_structuredText;
    QWidget *_fontPage;
    QComboBox *_fontFamily;
    QSpinBox *_fontSize;
    QPlainTextEdit *_fontSample;
    int _fontId{-1};
    QString _fontStyle;
    QLabel *_message;
    QWidget *_audioPage;
    QLabel *_audioInfo;
    QVideoWidget *_video{};   // null without a backend of Qt Multimedia, as _player and _output
    QPushButton *_playButton;
    QSlider *_position;
    QMediaPlayer *_player{};
    QAudioOutput *_output{};
    QString _mediaError;      // why there is no player, empty if there is one
    QBuffer _audioBuffer;
    bool _mediaLoaded{false};
    QString _description;
    QLabel *_note;
    QToolButton *_export;
    QToolButton *_details;
    QAction *_exportObj;
    QAction *_exportGltf;
    QAction *_exportDemo;
    QAction *_exportResource;
    QAction *_exportEntities;
    std::shared_ptr<const Core::RigScene> _sinScene;
    std::shared_ptr<const Core::Mesh> _exportMesh;
    std::shared_ptr<const Core::OofScene> _exportOof;
    std::shared_ptr<const Core::SinBspScene> _exportMap;
    std::string _modelDocument;
    std::string _modelDocumentExtension;
    QString _sinName;
    std::string _demoReport;
    QString _demoName;
    std::string _resourceReport;
    std::string _mapEntities;
    QString _resourceName;
    QWidget *_visualPage{nullptr};
    std::optional<double> _modelPose;
    std::optional<int> _modelAnimation;
};
} // namespace Dup::Ui
