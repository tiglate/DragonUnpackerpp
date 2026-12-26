// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at http://mozilla.org/MPL/2.0/.

#include "Ui/ExplorerPanel.h"

#include "Ui/Icons.h"

#include <QClipboard>
#include <QDir>
#include <QEvent>
#include <QFileInfo>
#include <QFileSystemModel>
#include <QGuiApplication>
#include <QHash>
#include <QHeaderView>
#include <QIcon>
#include <QLabel>
#include <QMenu>
#include <QPushButton>
#include <QStackedWidget>
#include <QTreeView>
#include <QVBoxLayout>

namespace Dup::Ui
{
/// The file system with the icons of the application. They are made in data(), on the GUI thread: an icon provider would be
/// called on the thread that reads the directories.
class FileTreeModel : public QFileSystemModel
{
  public:
    using QFileSystemModel::QFileSystemModel;

    void SetIconColour(const QColor &colour)
    {
        _colour = colour;
        _icons.clear();
    }

    [[nodiscard]] auto data(const QModelIndex &index, int role) const -> QVariant override
    {
        if (role != Qt::DecorationRole || index.column() != 0)
        {
            return QFileSystemModel::data(index, role);
        }
        // "/" cannot be in an extension: it is the key of the folders
        const QString key = isDir(index) ? QString("/") : QFileInfo(fileName(index)).suffix().toLower();
        auto icon = _icons.find(key);
        if (icon == _icons.end())
        {
            icon = _icons.insert(key, key == "/" ? Icons::Make("folder", _colour) : Icons::ForExtension(key, _colour));
        }
        return *icon;
    }

  private:
    QColor _colour;
    mutable QHash<QString, QIcon> _icons;
};

ExplorerPanel::ExplorerPanel(QWidget *parent) : QWidget(parent), _pages(new QStackedWidget(this)), _title(new QLabel(this)), _tree(new QTreeView(this))
{
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->addWidget(_pages);

    auto *empty = new QWidget(this);
    auto *emptyLayout = new QVBoxLayout(empty);
    auto *message = new QLabel(tr("No folder is open"), empty);
    message->setAlignment(Qt::AlignCenter);
    message->setWordWrap(true);
    auto *choose = new QPushButton(tr("Open folder..."), empty);
    connect(choose, &QPushButton::clicked, this, &ExplorerPanel::OpenFolderRequested);
    emptyLayout->addStretch();
    emptyLayout->addWidget(message);
    emptyLayout->addWidget(choose, 0, Qt::AlignHCenter);
    emptyLayout->addStretch();
    _pages->addWidget(empty);

    auto *files = new QWidget(this);
    auto *filesLayout = new QVBoxLayout(files);
    filesLayout->setContentsMargins(0, 0, 0, 0);
    filesLayout->setSpacing(2);
    QFont bold = _title->font();
    bold.setBold(true);
    _title->setFont(bold);
    _title->setTextFormat(Qt::PlainText); // the name of a folder is not HTML
    _title->setContentsMargins(6, 2, 6, 2);
    _title->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed); // a long name does not widen the panel
    filesLayout->addWidget(_title);
    filesLayout->addWidget(_tree, 1);
    _pages->addWidget(files);

    _tree->setObjectName("explorerTree");
    _tree->setHeaderHidden(true);
    _tree->setUniformRowHeights(true);
    _tree->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(_tree, &QTreeView::activated, this, &ExplorerPanel::OnActivated);
    connect(_tree, &QWidget::customContextMenuRequested, this, &ExplorerPanel::OnContextMenu);
}

auto ExplorerPanel::SetFolder(const QString &directory) -> bool
{
    const QFileInfo info(directory);
    if (directory.isEmpty() || !info.isDir() || !info.isReadable())
    {
        return false;
    }
    CloseFolder();
    _folder = QDir::cleanPath(info.absoluteFilePath());
    _model = new FileTreeModel(this);
    _model->SetIconColour(palette().color(QPalette::WindowText));
    _model->setOption(QFileSystemModel::DontUseCustomDirectoryIcons);
    _model->setFilter(QDir::AllEntries | QDir::AllDirs | QDir::Hidden | QDir::NoDotAndDotDot);
    const auto root = _model->setRootPath(_folder);
    _tree->setModel(_model);
    _tree->setRootIndex(root);
    for (int column = 1; column < _model->columnCount(); ++column)
    {
        _tree->setColumnHidden(column, true);
    }
    const QString name = QFileInfo(_folder).fileName();
    _title->setText(name.isEmpty() ? QDir::toNativeSeparators(_folder) : name); // the root of a disk has no name
    _title->setToolTip(QDir::toNativeSeparators(_folder));
    _pages->setCurrentIndex(1);
    return true;
}

void ExplorerPanel::CloseFolder()
{
    if (_model == nullptr)
    {
        return;
    }
    auto *selection = _tree->selectionModel();
    _tree->setModel(nullptr);
    delete selection; // the view does not delete it
    delete _model;
    _model = nullptr;
    _folder.clear();
    _pages->setCurrentIndex(0);
}

auto ExplorerPanel::Reveal(const QString &path) -> bool
{
    if (_model == nullptr)
    {
        return false;
    }
    const QString file = QDir::cleanPath(QFileInfo(path).absoluteFilePath());
    const QString relative = QDir(_folder).relativeFilePath(file);
    if (relative == "." || relative == ".." || relative.startsWith("../") || QDir::isAbsolutePath(relative)) // absolute: another disk
    {
        return false;
    }
    const auto index = _model->index(file);
    if (!index.isValid())
    {
        return false;
    }
    _tree->setCurrentIndex(index);
    _tree->scrollTo(index);
    return true;
}

auto ExplorerPanel::TestActivate(const QString &relativePath) -> bool
{
    if (_model == nullptr || !Reveal(QDir(_folder).filePath(relativePath)))
    {
        return false;
    }
    emit _tree->activated(_tree->currentIndex());
    return true;
}

void ExplorerPanel::changeEvent(QEvent *event)
{
    if (event->type() == QEvent::PaletteChange && _model != nullptr)
    {
        _model->SetIconColour(palette().color(QPalette::WindowText)); // the theme changed
        _tree->viewport()->update();
    }
    QWidget::changeEvent(event);
}

void ExplorerPanel::OnActivated(const QModelIndex &index)
{
    if (index.isValid() && !_model->isDir(index)) // the tree itself expands the directories
    {
        emit FileActivated(_model->filePath(index));
    }
}

void ExplorerPanel::OnContextMenu(const QPoint &position)
{
    const auto index = _tree->indexAt(position);
    if (!index.isValid())
    {
        return;
    }
    // the path and not the index: the directory may change while the menu is open
    const QString path = _model->filePath(index);
    QMenu menu(this);
    if (!_model->isDir(index))
    {
        menu.addAction(tr("Open"), this, [this, path] { emit FileActivated(path); });
    }
    menu.addAction(tr("Copy path"), this, [path] { QGuiApplication::clipboard()->setText(QDir::toNativeSeparators(path)); });
    menu.exec(_tree->viewport()->mapToGlobal(position));
}
} // namespace Dup::Ui
