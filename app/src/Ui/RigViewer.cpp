// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at http://mozilla.org/MPL/2.0/.

#include "Ui/RigViewer.h"

#include "Ui/MeshViewer.h"
#include "Ui/ViewNavigation.h"

#include <QComboBox>
#include <QHBoxLayout>
#include <QImage>
#include <QKeyEvent>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSlider>
#include <QTimer>
#include <QVBoxLayout>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>

namespace Dup::Ui
{
namespace
{
constexpr int SLIDER_STEPS = 1000;
constexpr double SKELETAL_FPS = 25.0;
} // namespace

/// The drawing surface: renders the scene in the pose of the moment on every paint.
class RigCanvas : public QWidget
{
  public:
    explicit RigCanvas(RigViewer *owner) : QWidget(owner), _owner(owner)
    {
        setFocusPolicy(Qt::StrongFocus);
        setMinimumSize(120, 120);
        setContextMenuPolicy(Qt::PreventContextMenu); // the right button moves the view
        setObjectName("viewCanvas"); // found by the test hook MainWindow::TestViewDrag
    }

  protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter painter(this);
        const QColor background(30, 32, 38);
        painter.fillRect(rect(), background);
        if (_owner->_scene == nullptr || width() < 2 || height() < 2)
        {
            return;
        }
        const auto image = _owner->CurrentFrameImage(static_cast<std::uint32_t>(width()), static_cast<std::uint32_t>(height()));
        const QImage qimage(image.Rgba.data(), static_cast<int>(image.Width), static_cast<int>(image.Height), static_cast<qsizetype>(image.Width) * 4, QImage::Format_RGBA8888);
        painter.drawImage(0, 0, qimage);
        ViewNavigation::DrawHint(painter, rect(), QColor(200, 200, 210));
    }
    void mousePressEvent(QMouseEvent *event) override
    {
        ViewNavigation::Press(event, _last);
        setFocus();
    }
    void mouseMoveEvent(QMouseEvent *event) override
    {
        if (ViewNavigation::Move(event, _last, View()))
        {
            update();
        }
    }
    void wheelEvent(QWheelEvent *event) override
    {
        if (ViewNavigation::Wheel(event, rect(), View()))
        {
            update();
        }
    }
    void keyPressEvent(QKeyEvent *event) override
    {
        auto &camera = _owner->_camera;
        if (event->key() == Qt::Key_W)
        {
            camera.Wireframe = !camera.Wireframe;
        }
        else if (event->key() == Qt::Key_F)
        {
            _owner->FrameAgain();
        }
        else if (event->key() == Qt::Key_L)
        {
            camera.Lighting = !camera.Lighting;
        }
        else if (event->key() == Qt::Key_BracketLeft || event->key() == Qt::Key_BracketRight)
        {
            _owner->ChangeBrightness(event->key() == Qt::Key_BracketRight ? 1 : -1);
        }
        else if (event->key() == Qt::Key_Space)
        {
            _owner->_play->click();
        }
        else if (!ViewNavigation::Key(event, this, View(), Keys()))
        {
            QWidget::keyPressEvent(event);
            return;
        }
        _owner->_toolbar->Refresh(); // W and L are buttons too
        update();
    }

  public:
    auto View() -> ViewState
    {
        auto &camera = _owner->_camera;
        return {camera.Yaw, camera.Pitch, camera.Zoom, camera.PanX, camera.PanY, -1.0};
    }
    static auto Keys() -> std::vector<ViewNavigation::Shortcut>
    {
        const auto all = ViewNavigation::AllViewerKeys(); // W, F, B, Space, L, [ ]: B is not for this viewer
        return {all[0], all[1], all[3], all[4], all[5]};
    }

  private:

    RigViewer *_owner;
    QPoint _last;
};

RigViewer::RigViewer(QWidget *parent)
    : QWidget(parent), _canvas(new RigCanvas(this)), _controls(new QWidget(this)), _animations(new QComboBox(_controls)), _play(new QPushButton(tr("Play"), _controls)),
      _slider(new QSlider(Qt::Horizontal, _controls)), _speed(new QComboBox(_controls)), _hint(new QLabel(_controls)), _timer(new QTimer(this))
{
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    using Switch = ViewToolBar::Switch;
    using Command = ViewToolBar::Command;
    std::vector<Switch> switches{
        {"wireframe", tr("Wireframe"), "W", [this] { return _camera.Wireframe; }, [this] { _camera.Wireframe = !_camera.Wireframe; }},
        {"lightmap", tr("Lightmaps (Requiem levels)"), "L", [this] { return _camera.Lighting; }, [this] { _camera.Lighting = !_camera.Lighting; }}};
    std::vector<Command> commands{{"darker", tr("Darker lightmaps"), "[", [this] { ChangeBrightness(-1); }},
                                  {"brighter", tr("Brighter lightmaps"), "]", [this] { ChangeBrightness(1); }}};
    _toolbar = new ViewToolBar(this, [this] { return _canvas->View(); }, [this] { _canvas->update(); }, [this] { FrameAgain(); }, std::move(switches),
                               std::move(commands), RigCanvas::Keys());
    layout->addWidget(_toolbar);
    layout->addWidget(_canvas, 1);
    layout->addWidget(_controls);
    auto *row = new QHBoxLayout(_controls);
    row->setContentsMargins(6, 2, 6, 2);
    row->addWidget(_animations);
    row->addWidget(_play);
    row->addWidget(_slider, 1);
    row->addWidget(_speed);
    row->addWidget(_hint);
    _slider->setRange(0, SLIDER_STEPS);
    _animations->setToolTip(tr("The animation to show"));
    _animations->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    _animations->setMinimumContentsLength(12);
    for (const double factor : {0.1, 0.25, 0.5, 1.0, 2.0})
    {
        _speed->addItem(QString("%1x").arg(factor), factor);
    }
    _speed->setCurrentIndex(3);
    _timer->setInterval(33);
    _controls->hide();

    connect(_animations, &QComboBox::currentIndexChanged, this, [this](int row) {
        _animation = row < 0 ? -1 : _animations->itemData(row).toInt();
        _u = 0;
        const QSignalBlocker blocker(_slider);
        _slider->setValue(0);
        UpdateControls();
        _canvas->update();
    });
    connect(_slider, &QSlider::sliderPressed, this, [this] { StopPlaying(); });
    connect(_slider, &QSlider::valueChanged, this, [this](int value) {
        _u = static_cast<double>(value) / SLIDER_STEPS;
        UpdateControls();
        _canvas->update();
    });
    connect(_play, &QPushButton::clicked, this, [this] {
        if (_playing)
        {
            StopPlaying();
            return;
        }
        if (Duration() <= 0)
        {
            return;
        }
        _playing = true;
        _play->setText(tr("Pause"));
        _timer->start();
    });
    connect(_speed, &QComboBox::currentIndexChanged, this, [this](int row) { _speedFactor = _speed->itemData(row).toDouble(); });
    connect(_timer, &QTimer::timeout, this, [this] { OnTick(); });
}

RigViewer::~RigViewer() = default;

void RigViewer::SetScene(std::shared_ptr<const Core::RigScene> scene, std::vector<std::shared_ptr<const Core::DecodedImage>> textures)
{
    StopPlaying();
    _scene = std::move(scene);
    _textures = std::move(textures);
    const bool vertexAnimation = _scene != nullptr && !_scene->VertexFrames.empty();
    FrameAgain(); // the lighting and its brightness stay from one scene to the next
    _u = 0;
    {
        const QSignalBlocker blockerAnimations(_animations);
        const QSignalBlocker blockerSlider(_slider);
        _animations->clear();
        if (vertexAnimation)
        {
            const auto &name = _scene->VertexAnimationName;
            _animations->addItem(name.empty() ? tr("animation %1").arg(1) : QString::fromStdString(name), 0);
        }
        else if (_scene != nullptr)
        {
            for (std::size_t i = 0; i < _scene->Animations.size(); ++i)
            {
                const auto &name = _scene->Animations[i].Name;
                _animations->addItem(name.empty() ? tr("animation %1").arg(i + 1) : QString::fromStdString(name), static_cast<int>(i));
            }
        }
        _animation = _animations->count() > 0 ? 0 : -1;
        _slider->setValue(0);
    }
    _speed->setToolTip(vertexAnimation ? QString{} : tr("Speed of the playback (1x is the speed of the game, 25 frames per second)"));
    _controls->setVisible(_animation >= 0);
    UpdateControls();
    _canvas->update();
}

void RigViewer::FrameAgain()
{
    Core::RigCamera camera;
    camera.Lighting = _camera.Lighting;
    camera.Brightness = _camera.Brightness;
    camera.Wireframe = _camera.Wireframe;
    _camera = camera;
}

void RigViewer::ChangeBrightness(int brighter)
{
    _camera.Brightness = std::clamp(brighter > 0 ? _camera.Brightness * 1.25 : _camera.Brightness / 1.25, 0.25, 8.0);
}

auto RigViewer::Duration() const -> double
{
    if (_scene == nullptr || _animation < 0)
        return 0;
    if (!_scene->VertexFrames.empty())
        return _scene->VertexDuration;
    return static_cast<std::size_t>(_animation) < _scene->Animations.size() ?
               _scene->Animations[static_cast<std::size_t>(_animation)].Duration : 0;
}

auto RigViewer::GetPlaybackSeconds() const -> double
{
    return _u * Duration();
}

auto RigViewer::CurrentFrameImage(std::uint32_t width, std::uint32_t height) const -> Core::DecodedImage
{
    const double seconds = GetPlaybackSeconds();
    const auto pose = Core::EvaluateRig(*_scene, _animation, seconds);
    std::vector<const Core::DecodedImage *> pictures;
    pictures.reserve(_textures.size());
    for (const auto &texture : _textures)
    {
        pictures.push_back(texture.get());
    }
    return Core::RenderRig(*_scene, pose, _camera, width, height, {30, 32, 38}, pictures, seconds);
}

void RigViewer::UpdateControls()
{
    const double duration = Duration();
    _slider->setEnabled(duration > 0);
    _play->setEnabled(duration > 0);
    if (_scene != nullptr && !_scene->VertexFrames.empty())
    {
        const auto &frames = _scene->VertexFrames;
        const auto next = std::upper_bound(frames.begin(), frames.end(), GetPlaybackSeconds(),
                                           [](double seconds, const Core::RigVertexFrame &frame) { return seconds < frame.Time; });
        const auto current = std::max<std::ptrdiff_t>(1, next - frames.begin());
        _hint->setText(tr("frame %1 / %2").arg(current).arg(frames.size()));
    }
    else if (_animation >= 0)
    {
        _hint->setText(tr("frame %1 / %2").arg(qRound(GetPlaybackSeconds() * SKELETAL_FPS)).arg(qRound(duration * SKELETAL_FPS)));
    }
    else
    {
        _hint->setText(tr("rest pose"));
    }
}

auto RigViewer::GetDescription() const -> QString
{
    if (_scene == nullptr)
    {
        return {};
    }
    if (_scene->Static || !_scene->VertexFrames.empty())
    {
        return MeshViewer::tr("Mesh: %1 vertices, %2 triangles").arg(_scene->Positions.size() / 3).arg(_scene->Indices.size() / 3);
    }
    return tr("Model: %1 limbs, %2 triangles, %3 animations").arg(_scene->Parent.size()).arg(_scene->Indices.size() / 3).arg(_scene->Animations.size());
}

void RigViewer::SelectAnimation(int index)
{
    _animations->setCurrentIndex(index);
}

void RigViewer::SetPosition(double u)
{
    _slider->setValue(qRound(u * SLIDER_STEPS));
}

void RigViewer::OnTick()
{
    const double duration = Duration();
    if (duration <= 0)
    {
        StopPlaying();
        return;
    }
    _u = std::fmod(_u + _timer->interval() / 1000.0 * _speedFactor / std::max(duration, 1e-3), 1.0);
    {
        const QSignalBlocker blocker(_slider);
        _slider->setValue(qRound(_u * SLIDER_STEPS));
    }
    UpdateControls();
    _canvas->update();
}

void RigViewer::StopPlaying()
{
    _timer->stop();
    _playing = false;
    _play->setText(tr("Play"));
}

void RigViewer::hideEvent(QHideEvent *event)
{
    StopPlaying(); // no animation while another preview is shown
    QWidget::hideEvent(event);
}
} // namespace Dup::Ui
