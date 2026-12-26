// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at http://mozilla.org/MPL/2.0/.

// Command line (test hooks, for the tests):
//   dragonunpacker [--plugin=FILE] [--settings=FILE] [--theme=system|dark|light] [--open-folder=DIR [--explorer-open=PATH]] [--open=FILE | --rip=FILE] [--folder=a/b] [--select=NAME] [--right-click=NAME [--print-entry-menu]] [--view-drag=BUTTON,DX,DY] [--view-key=K] [--view-button=ICON] [--palette=NAME]
//                  [--filter=TEXT [--search-all]] [--type=EXTENSION] [--model-pose=U] [--model-animation=N] [--screenshot-delay=MS] [--workspace=default|browse|preview] [--recursive] [--thumbnails] [--sort=COLUMN|-COLUMN] [--identify] [--create-list=FILE --list-template=text-list|text-db|xml-db|homepage|NAME] [--extract-all=DIR [--convert-images] [--convert-models] [--tool=NAME] | --extract-selected=DIR] [--screenshot=FILE.png] [--quit]
//   dragonunpacker --benchmark=FILE [--plugin=FILE]     (no window: prints the timings and exits)

#include "Core/AppSettings.h"
#include "Core/ArchiveIndex.h"
#include "Core/DriverHost.h"
#include "Core/HyperRipper.h"
#include "Dudi7/Driver.h"
#include "Ui/AboutDialog.h"
#include "Ui/ViewNavigation.h"
#include "Ui/HyperRipperDialog.h"
#include "Ui/Languages.h"
#include "Ui/ListDialog.h"
#include "Ui/MainWindow.h"
#include "Ui/OptionsDialog.h"
#include "Ui/ThemeManager.h"

// vendored upstream header: its own -Wshadow noise is not ours to fix
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wshadow"
#include "ThirdParty/di.hpp"
#pragma GCC diagnostic pop

#include <spdlog/spdlog.h>

#include <QApplication>
#include <QThread>
#include <QDir>
#include <QIcon>
#include <QLibraryInfo>
#include <QLocale>
#include <QTranslator>
#include <QTimer>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <system_error>

namespace di = boost::di;

#ifdef DUP_TEST_DOCK_LAYOUT
namespace Dup::Tests
{
auto TestDockLayout(Ui::MainWindow &window) -> bool;
}
#endif

namespace
{
auto ArgumentValue(int argc, char **argv, const std::string &name) -> std::string
{
    const std::string prefix = "--" + name + "=";
    for (int i = 1; i < argc; ++i)
    {
        const std::string argument = argv[i];
        if (argument.rfind(prefix, 0) == 0)
        {
            return argument.substr(prefix.size());
        }
    }
    return {};
}

auto HasFlag(int argc, char **argv, const std::string &name) -> bool
{
    for (int i = 1; i < argc; ++i)
    {
        if (std::string(argv[i]) == "--" + name)
        {
            return true;
        }
    }
    return false;
}

/// The driver: --plugin, else $DUP_PLUGIN, else next to the executable (plugins/), else the build tree.
auto PluginFromArguments(int argc, char **argv, const std::filesystem::path &startDirectory) -> Dup::Core::PluginPath
{
    if (const auto requested = ArgumentValue(argc, argv, "plugin"); !requested.empty())
    {
        return Dup::Core::PluginPath{requested};
    }
    return Dup::Core::PluginPath::Find(startDirectory);
}

auto Benchmark(const Dup::Core::PluginPath &plugin, const std::string &file) -> int
{
    using Clock = std::chrono::steady_clock;
    using Ms = std::chrono::milliseconds;
    try
    {
        const auto driver = Dup::Dudi7::Driver::Load(plugin.Path);
        const auto start = Clock::now();
        const auto archive = driver->Open(file);
        const auto opened = Clock::now();
        const auto index = Dup::Core::ArchiveIndex::Build(*archive);
        const auto built = Clock::now();
        std::printf("entries=%u folders=%zu open_ms=%lld index_ms=%lld\n", index.GetEntryCount(), index.GetFolders().size(),
                    static_cast<long long>(std::chrono::duration_cast<Ms>(opened - start).count()),
                    static_cast<long long>(std::chrono::duration_cast<Ms>(built - opened).count()));
        return 0;
    }
    catch (const std::exception &error)
    {
        std::fprintf(stderr, "error: %s\n", error.what());
        return 2;
    }
}

auto RipList(int argc, char **argv, const std::string &file) -> int
{
    try
    {
        std::unique_ptr<Dup::Dudi7::Driver> driver;
        if (!HasFlag(argc, argv, "rip-raw"))
        {
            try
            {
                driver = Dup::Dudi7::Driver::Load(PluginFromArguments(argc, argv, QCoreApplication::applicationDirPath().toStdString()).Path);
            }
            catch (const std::exception &error)
            {
                std::fprintf(stderr, "HyperRipper archive driver: %s\n", error.what());
            }
        }
        Dup::Core::HyperRipper::Options options;
        options.DeepScan = HasFlag(argc, argv, "rip-deep");
        options.SkipInsideFound = !HasFlag(argc, argv, "rip-inside");
        const auto report = Dup::Core::HyperRipper::Search(file, options, driver.get());
        for (const auto &found : report.Files)
        {
            std::printf("%s\t%lld\t%lld", found.Type.c_str(), static_cast<long long>(found.Offset), static_cast<long long>(found.Size));
            if (!found.SourcePath.empty() || !found.CandidateEvidence.empty())
            {
                auto path = found.SourcePath;
                for (char &c : path)
                {
                    if (c == '\t' || c == '\n' || c == '\r')
                    {
                        c = ' ';
                    }
                }
                std::printf("\t%s", path.c_str());
                if (!found.CandidateEvidence.empty())
                {
                    std::printf("\tcandidate (%s)", found.CandidateEvidence.c_str());
                }
            }
            std::putchar('\n');
        }
        if (report.Files.empty() || HasFlag(argc, argv, "rip-diagnostics"))
        {
            const auto &d = report.Diagnostics;
            std::fprintf(stderr, "HyperRipper: %zu results, %llu signature matches tested, %llu rejected, %llu below minimum, "
                                 "%llu streams decoded, %llu decode failures, %llu scan limits reached\n",
                         report.Files.size(), static_cast<unsigned long long>(d.Candidates), static_cast<unsigned long long>(d.Rejected),
                         static_cast<unsigned long long>(d.BelowMinimum), static_cast<unsigned long long>(d.DecodedStreams),
                         static_cast<unsigned long long>(d.DecodeFailures), static_cast<unsigned long long>(d.LimitsReached));
            if (!d.ArchiveFormat.empty())
            {
                std::fprintf(stderr, "Archive driver opened %s\n", d.ArchiveFormat.c_str());
            }
            else if (d.ArchiveUnrecognized)
            {
                std::fprintf(stderr, "Archive driver did not recognize the input. Searched raw bytes.\n");
            }
            if (!d.ArchiveError.empty())
            {
                std::fprintf(stderr, "%s\n", d.ArchiveError.c_str());
            }
        }
        return 0;
    }
    catch (const std::exception &error)
    {
        std::fprintf(stderr, "error: %s\n", error.what());
        return 2;
    }
}
} // namespace

int main(int argc, char **argv)
{
    if (const auto ripFile = ArgumentValue(argc, argv, "hyperripper"); !ripFile.empty())
    {
        const QCoreApplication app(argc, argv);
        return RipList(argc, argv, ripFile);
    }
    const auto benchmarkFile = ArgumentValue(argc, argv, "benchmark");
    if (!benchmarkFile.empty())
    {
        // there is no QApplication yet to tell the directory of the program
        std::error_code error;
        const auto program = std::filesystem::read_symlink("/proc/self/exe", error);
        return Benchmark(PluginFromArguments(argc, argv, error ? std::filesystem::current_path() : program.parent_path()), benchmarkFile);
    }

    // Qt Multimedia (GStreamer) loads the libcamera plugin, which prints a warning about a missing IPA module and an info line
    // at every start; they say nothing about this program, so only errors are kept (unless the user set the variable)
    if (!qEnvironmentVariableIsSet("LIBCAMERA_LOG_LEVELS"))
    {
        qputenv("LIBCAMERA_LOG_LEVELS", "*:ERROR");
    }
    QApplication application(argc, argv);
    QApplication::setOrganizationName("DragonUnPACKer");
    QApplication::setApplicationName("dragonunpacker6");
    QApplication::setWindowIcon(QIcon(":/icons/dragonunpacker.svg"));

    spdlog::set_level(spdlog::level::debug);
    spdlog::set_pattern("%H:%M:%S %l %v");

    // Composition root: the two services are singletons shared by everything that asks for them.
    Dup::Core::SettingsFile settingsFile = Dup::Core::SettingsFile::Default();
    if (const auto requested = ArgumentValue(argc, argv, "settings"); !requested.empty())
    {
        settingsFile.Path = requested;
    }
    const auto injector =
        di::make_injector(di::bind<Dup::Core::PluginPath>().to(PluginFromArguments(argc, argv, QApplication::applicationDirPath().toStdString())),
                          di::bind<Dup::Core::SettingsFile>().to(settingsFile), di::bind<Dup::Core::DriverHost>().in(di::singleton),
                          di::bind<Dup::Core::AppSettings>().in(di::singleton));
    auto &settings = injector.create<Dup::Core::AppSettings &>();
    settings.Load();

    // language: --language=pt_BR, else the setting, else the system's; English is the language of the source texts
    QString language = QString::fromStdString(ArgumentValue(argc, argv, "language"));
    if (language.isEmpty())
    {
        language = QString::fromStdString(settings.Language);
    }
    if (language.isEmpty())
    {
        language = QLocale::system().name();
    }
    QTranslator qtTranslator;
    QTranslator appTranslator;
    language = Dup::Ui::ResolveLanguage(language);
    if (qtTranslator.load("qtbase_" + language, QLibraryInfo::path(QLibraryInfo::TranslationsPath)) ||
        qtTranslator.load("qtbase_" + language.section('_', 0, 0), QLibraryInfo::path(QLibraryInfo::TranslationsPath)))
    {
        application.installTranslator(&qtTranslator); // the standard buttons of the dialogs
    }
    if (appTranslator.load(":/i18n/dragonunpacker_" + language + ".qm"))
    {
        application.installTranslator(&appTranslator);
    }
    // Arabic and Hebrew are written from right to left: the whole interface is mirrored
    QApplication::setLayoutDirection(Dup::Ui::IsRightToLeft(language) ? Qt::RightToLeft : Qt::LeftToRight);

    if (const auto themeName = ArgumentValue(argc, argv, "theme"); !themeName.empty())
    {
        Dup::Ui::ThemeManager::Force(Dup::Ui::ThemeManager::FromName(themeName)); // for this run only: never saved
    }
    Dup::Ui::ThemeManager::Apply(Dup::Ui::ThemeManager::FromName(settings.Theme));

    auto window = injector.create<std::unique_ptr<Dup::Ui::MainWindow>>();
    // with --quit the run is automated: no modal dialog may wait for a user
    window->ApplySettings();
    if (settings.DefaultView == "thumbnails")
    {
        window->SetThumbnailView(true);
    }
    window->SetInteractive(!HasFlag(argc, argv, "quit"));
    window->show();

#ifdef DUP_TEST_DOCK_LAYOUT
    if (HasFlag(argc, argv, "test-dock-layout"))
    {
        return Dup::Tests::TestDockLayout(*window) ? 0 : 1;
    }
#endif
    if (const auto directory = ArgumentValue(argc, argv, "open-folder"); !directory.empty() && !window->OpenFolder(QString::fromStdString(directory)))
    {
        return 2;
    }
    // --explorer-open=PATH: a double click on that file of the folder (path relative to it)
    if (const auto file = ArgumentValue(argc, argv, "explorer-open"); !file.empty() && !window->TestExplorerOpen(QString::fromStdString(file)))
    {
        spdlog::error("{} was not opened from the explorer", file);
        return 2;
    }
    const auto openFile = ArgumentValue(argc, argv, "open");
    if (!openFile.empty())
    {
        window->OpenArchive(QString::fromStdString(openFile));
    }
    if (const auto folder = ArgumentValue(argc, argv, "folder"); !folder.empty())
    {
        window->ShowFolderByPath(QString::fromStdString(folder));
    }
    if (const auto ripped = ArgumentValue(argc, argv, "rip"); !ripped.empty())
    {
        window->OpenRipped(QString::fromStdString(ripped)); // the finds of the HyperRipper as the shown archive
    }
    if (const auto filter = ArgumentValue(argc, argv, "filter"); !filter.empty())
    {
        window->SetNameFilter(QString::fromStdString(filter), HasFlag(argc, argv, "search-all"));
    }
    if (const auto animation = ArgumentValue(argc, argv, "model-animation"); !animation.empty())
    {
        window->SetModelAnimation(QString::fromStdString(animation).toInt());
    }
    if (const auto pose = ArgumentValue(argc, argv, "model-pose"); !pose.empty())
    {
        window->SetModelPose(QString::fromStdString(pose).toDouble()); // "0.5" whatever the locale
    }
    if (const auto type = ArgumentValue(argc, argv, "type"); !type.empty())
    {
        if (!window->SetTypeFilter(QString::fromStdString(type)))
        {
            spdlog::warn("no file of type {} in the archive", type);
        }
    }
    if (const auto workspace = ArgumentValue(argc, argv, "workspace"); !workspace.empty())
    {
        window->SetWorkspace(QString::fromStdString(workspace));
    }
    if (HasFlag(argc, argv, "test-drag-out"))
    {
        // select every row, ask for what a drag would carry, and report: exit 0 when the files exist
        window->SelectAllRows();
        const int made = window->TestDragOut();
        std::printf("drag out: %d files\n", made);
        window.reset();
        return made > 0 ? 0 : 1;
    }
    if (HasFlag(argc, argv, "thumbnails"))
    {
        window->SetThumbnailView(true);
    }
    if (HasFlag(argc, argv, "recursive"))
    {
        window->SetRecursive(true);
    }
    const auto sort = ArgumentValue(argc, argv, "sort"); // column number, "-" before it for descending
    if (!sort.empty())
    {
        window->SortBy(std::abs(std::atoi(sort.c_str())), sort[0] == '-' ? Qt::DescendingOrder : Qt::AscendingOrder);
    }
    const auto palette = ArgumentValue(argc, argv, "palette"); // a .pal entry of the archive for the colour mapped pictures
    if (!palette.empty() && !window->UsePaletteEntryByName(QString::fromStdString(palette)))
    {
        spdlog::error("no palette entry named {}", palette);
    }
    const auto select = ArgumentValue(argc, argv, "select");
    if (!select.empty())
    {
        window->SelectEntryByName(QString::fromStdString(select));
    }
    // --right-click=NAME: a right click on the entry (on its thumbnail in the thumbnail view); --print-entry-menu prints
    // the menu the click opens
    if (const auto clicked = ArgumentValue(argc, argv, "right-click"); !clicked.empty())
    {
        window->SelectEntryByName(QString::fromStdString(clicked), Qt::RightButton);
    }
    // --view-drag=BUTTON,DX,DY (BUTTON: left, right, middle, shift-left): a drag in the 3D view of the preview
    if (const auto drag = ArgumentValue(argc, argv, "view-drag"); !drag.empty())
    {
        const auto parts = QString::fromStdString(drag).split(',');
        const QString name = parts.value(0);
        const Qt::MouseButton button = name == "right" ? Qt::RightButton : name == "middle" ? Qt::MiddleButton : Qt::LeftButton;
        const Qt::KeyboardModifiers modifiers = name == "shift-left" ? Qt::ShiftModifier : Qt::NoModifier;
        QCoreApplication::processEvents(); // the preview is prepared on its thread: let its answer arrive
        bool dragged = false;
        for (int i = 0; i < 100 && !dragged; ++i)
        {
            dragged = window->TestViewDrag(button, modifiers, QPoint(parts.value(1).toInt(), parts.value(2).toInt()));
            if (!dragged)
            {
                QThread::msleep(50);
                QCoreApplication::processEvents();
            }
        }
        if (!dragged)
        {
            spdlog::error("no 3D view to drag in");
            return 2;
        }
    }
    // --view-key=K (one letter): a key pressed in the 3D view of the preview
    if (const auto key = ArgumentValue(argc, argv, "view-key"); key.size() == 1)
    {
        bool pressed = false;
        for (int i = 0; i < 100 && !pressed; ++i)
        {
            QCoreApplication::processEvents();
            pressed = window->TestViewKey(QChar(key[0]).toUpper().unicode());
            if (!pressed)
            {
                QThread::msleep(50);
            }
        }
        if (!pressed)
        {
            spdlog::error("no 3D view to press a key in");
            return 2;
        }
    }
    // --view-button=ICON: a click on that button of the 3D view of the preview (wireframe, lightmap, zoom-in...)
    if (const auto button = ArgumentValue(argc, argv, "view-button"); !button.empty())
    {
        bool clicked = false;
        for (int i = 0; i < 100 && !clicked; ++i)
        {
            QCoreApplication::processEvents();
            clicked = window->TestViewButton(QString::fromStdString(button));
            if (!clicked)
            {
                QThread::msleep(50);
            }
        }
        if (!clicked)
        {
            spdlog::error("no button {} in a 3D view", button);
            return 2;
        }
    }
    if (HasFlag(argc, argv, "print-entry-menu"))
    {
        std::printf("%s", window->TestEntryMenu().c_str());
        window.reset();
        return 0;
    }

    if (HasFlag(argc, argv, "identify"))
    {
        std::printf("%s", window->IdentifyAll().c_str());
        window.reset();
        return 0;
    }
    if (const auto listFile = ArgumentValue(argc, argv, "create-list"); !listFile.empty())
    {
        if (!window->CreateListFile(QString::fromStdString(listFile), ArgumentValue(argc, argv, "list-template")))
        {
            spdlog::error("cannot create the list {}", listFile);
            return 2;
        }
    }
    // extraction hooks: the exit code is 0 when every entry was extracted, 1 otherwise
    int exitCode = 0;
    if (const auto directory = ArgumentValue(argc, argv, "extract-all"); !directory.empty())
    {
        Dup::Core::ExtractOptions options;
        options.ConvertImages = HasFlag(argc, argv, "convert-images");
        options.ConvertModels = HasFlag(argc, argv, "convert-models");
        if (const auto toolName = ArgumentValue(argc, argv, "tool"); !toolName.empty())
        {
            options.Tool = window->FindTool(toolName);
            if (options.Tool == nullptr)
            {
                spdlog::error("no usable tool named {}", toolName);
                return 2;
            }
        }
        window->ExtractAllTo(QString::fromStdString(directory), std::move(options));
        exitCode = window->WaitForJobs() == 0 ? 0 : 1;
    }
    else if (const auto selected = ArgumentValue(argc, argv, "extract-selected"); !selected.empty())
    {
        if (!window->ExtractSelectedTo(QString::fromStdString(selected)))
        {
            spdlog::error("nothing is selected");
            exitCode = 1;
        }
        else
        {
            exitCode = window->WaitForJobs() == 0 ? 0 : 1;
        }
    }

    // --show-dialog=options|hyperripper|list|about|viewer-help with --screenshot: a picture of the dialog instead of the window
    if (const auto dialogName = ArgumentValue(argc, argv, "show-dialog"); !dialogName.empty() && !ArgumentValue(argc, argv, "screenshot").empty())
    {
        auto &host = injector.create<Dup::Core::DriverHost &>();
        std::unique_ptr<QDialog> dialog;
        if (dialogName == "options")
        {
            dialog = std::make_unique<Dup::Ui::OptionsDialog>(settings, host, window.get());
        }
        else if (dialogName == "viewer-help")
        {
            dialog = Dup::Ui::ViewNavigation::MakeHelpDialog(window.get(), Dup::Ui::ViewNavigation::AllViewerKeys());
        }
        else if (dialogName == "about")
        {
            dialog = std::make_unique<Dup::Ui::AboutDialog>(QString("<p>Default driver: 135 formats</p>"), window.get());
        }
        else if (dialogName == "list")
        {
            static const auto templates = Dup::Ui::LoadListTemplates({});
            dialog = std::make_unique<Dup::Ui::ListDialog>(templates, 2, nullptr, window.get());
        }
        else
        {
            dialog = std::make_unique<Dup::Ui::HyperRipperDialog>(QString(), nullptr, window.get());
        }
        dialog->show();
        QApplication::processEvents();
        dialog->grab().save(QString::fromStdString(ArgumentValue(argc, argv, "screenshot")));
        dialog.reset(); // a child of the window: it goes first
        window.reset();
        return 0;
    }

    const auto screenshot = ArgumentValue(argc, argv, "screenshot");
    const bool quit = HasFlag(argc, argv, "quit");
    if (!screenshot.empty())
    {
        const auto delayText = ArgumentValue(argc, argv, "screenshot-delay");
        const int delay = delayText.empty() ? 400 : QString::fromStdString(delayText).toInt();
        QTimer::singleShot(delay, window.get(), [&window, screenshot, quit] {
            window->grab().save(QString::fromStdString(screenshot));
            if (quit)
            {
                QApplication::quit();
            }
        });
    }
    else if (quit)
    {
        QTimer::singleShot(0, &application, &QApplication::quit);
    }
    const int result = QApplication::exec();
    window.reset(); // before the services it refers to
    return result != 0 ? result : exitCode;
}
