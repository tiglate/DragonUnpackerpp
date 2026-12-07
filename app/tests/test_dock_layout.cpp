// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at http://mozilla.org/MPL/2.0/.

#include "Ui/MainWindow.h"

#include <QAction>
#include <QCoreApplication>
#include <QDockWidget>
#include <QMenu>
#include <QMenuBar>
#include <QToolButton>

#include <algorithm>

namespace Dup::Tests
{
auto TestDockLayout(Ui::MainWindow &window) -> bool
{
    auto *viewer = window.findChild<QDockWidget *>("dockViewer");
    auto *inspector = window.findChild<QDockWidget *>("dockInspector");
    auto *hierarchy = window.findChild<QDockWidget *>("dockHierarchy");
    auto *console = window.findChild<QDockWidget *>("dockConsole");
    auto *jobs = window.findChild<QDockWidget *>("dockJobs");
    auto *dockButton = window.findChild<QToolButton *>("dockViewerButton");
    const auto topLevel = window.menuBar()->actions();
    const auto viewAction = std::ranges::find(topLevel, window.tr("&View"), &QAction::text);
    auto *view = viewAction == topLevel.end() ? nullptr : (*viewAction)->menu();
    if (!view)
    {
        qCritical("Missing View menu");
        return false;
    }
    const auto viewActions = view->actions();
    const auto dockAction = std::ranges::find(viewActions, window.tr("&Dock Panels"), &QAction::text);
    auto *dockPanels = dockAction == viewActions.end() ? nullptr : (*dockAction)->menu();
    auto *redock = dockPanels ? dockPanels->findChild<QAction *>("dockViewerRedock") : nullptr;
    auto *reset = view->findChild<QAction *>("resetLayout", Qt::FindDirectChildrenOnly);
    if (!viewer || !inspector || !hierarchy || !console || !jobs || !dockButton || !redock || !reset)
    {
        qCritical("Missing a dock or its View menu action");
        return false;
    }

    window.addDockWidget(Qt::LeftDockWidgetArea, viewer);
    viewer->setFloating(true);
    if (!redock->isEnabled())
    {
        qCritical("The floating Viewer cannot be docked from the View menu");
        return false;
    }
    viewer->hide();
    redock->trigger();
    if (viewer->isFloating() || redock->isEnabled() || !viewer->isVisible() ||
        dockButton->isVisible() || window.dockWidgetArea(viewer) != Qt::LeftDockWidgetArea)
    {
        qCritical("Docking the Viewer failed to show it in its previous area");
        return false;
    }

    viewer->setFloating(true);
    if (!dockButton->isVisible() || !dockButton->isEnabled() || dockButton->icon().isNull())
    {
        qCritical("The floating Viewer lacks a usable dock button");
        return false;
    }
    dockButton->click();
    if (viewer->isFloating() || !viewer->isVisible() || dockButton->isVisible())
    {
        qCritical("The dock button failed to return the Viewer to the main window");
        return false;
    }

    viewer->setFloating(true);
    viewer->close();
    QCoreApplication::processEvents();
    if (viewer->isFloating() || !viewer->isVisible() || dockButton->isVisible() ||
        window.dockWidgetArea(viewer) != Qt::LeftDockWidgetArea)
    {
        qCritical("Closing the floating Viewer failed to restore it to its dock");
        return false;
    }

    viewer->close();
    QCoreApplication::processEvents();
    if (viewer->isVisible())
    {
        qCritical("Closing the docked Viewer failed to hide it");
        return false;
    }

    inspector->setFloating(true);
    hierarchy->hide();
    window.splitDockWidget(console, jobs, Qt::Horizontal);
    reset->trigger();
    QCoreApplication::processEvents();
    if (inspector->isFloating() || !inspector->isVisible() || !hierarchy->isVisible() || !viewer->isVisible() ||
        window.dockWidgetArea(viewer) != Qt::RightDockWidgetArea || window.dockWidgetArea(inspector) != Qt::RightDockWidgetArea ||
        window.dockWidgetArea(hierarchy) != Qt::LeftDockWidgetArea || window.dockWidgetArea(console) != Qt::BottomDockWidgetArea ||
        !window.tabifiedDockWidgets(console).contains(jobs) || console->visibleRegion().isEmpty() ||
        viewer->geometry().bottom() >= inspector->geometry().top())
    {
        qCritical("Reset Layout failed to restore the default dock arrangement");
        return false;
    }
    return true;
}
} // namespace Dup::Tests
