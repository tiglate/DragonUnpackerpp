// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at http://mozilla.org/MPL/2.0/.

#pragma once

#include <QString>
#include <QWidget>

class QEvent;
class QLabel;
class QModelIndex;
class QStackedWidget;
class QTreeView;

namespace Dup::Ui
{
class FileTreeModel;

/// The files of a folder of the disk as a tree, to open them without a file dialog. The directories are read when they
/// are expanded, on a thread of the model, and followed while they are shown. Without a folder: a button to choose one.
class ExplorerPanel : public QWidget
{
    Q_OBJECT

  public:
    explicit ExplorerPanel(QWidget *parent = nullptr);

    /// Shows this directory; false (and nothing changes) when it is not a readable directory.
    auto SetFolder(const QString &directory) -> bool;
    void CloseFolder();
    /// The absolute path of the shown directory, empty without one.
    [[nodiscard]] auto GetFolder() const -> const QString &
    {
        return _folder;
    }
    /// Makes a file the current one of the tree, its directories expanded; false when it is not inside the folder.
    auto Reveal(const QString &path) -> bool;
    /// Test hook: what a double click on a file (its path relative to the folder) does; false when it is not in the tree.
    auto TestActivate(const QString &relativePath) -> bool;

  signals:
    void FileActivated(const QString &path);
    void OpenFolderRequested();

  protected:
    void changeEvent(QEvent *event) override;

  private:
    void OnActivated(const QModelIndex &index);
    void OnContextMenu(const QPoint &position);

    QString _folder;
    FileTreeModel *_model{nullptr}; // one per folder: the watches of the previous folder go with it
    QStackedWidget *_pages;
    QLabel *_title;
    QTreeView *_tree;
};
} // namespace Dup::Ui
