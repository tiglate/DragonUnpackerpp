add_library(Dudi7 STATIC
    Dudi7/SharedLibrary.cpp
    Dudi7/Driver.cpp)
target_include_directories(Dudi7 PUBLIC ${CMAKE_CURRENT_SOURCE_DIR} ${DUDI7_INCLUDE_DIR})
target_link_libraries(Dudi7 PUBLIC Microsoft.GSL::GSL ${CMAKE_DL_LIBS})

add_library(Core STATIC
    Core/AppSettings.cpp
    Core/Converters.cpp
    Core/PngEncoder.cpp
    Core/PngDecoder.cpp
    Core/ArchiveIndex.cpp
    Core/DriverHost.cpp
    Core/EntryNames.cpp
    Core/FileMasks.cpp
    Core/ExtractionJob.cpp
    Core/DdsDecoder.cpp
    Core/EntryListExport.cpp
    Core/Extractor.cpp
    Core/ObjParser.cpp
    Core/Json.cpp
    Core/SinModel.cpp
    Core/SinBsp.cpp
    Core/SinMapPalette.cpp
    Core/SinPath.cpp
    Core/SinSprite.cpp
    Core/PsdDecoder.cpp
    Core/OofExport.cpp
    Core/SinBspScene.cpp
    Core/SinResources.cpp
    Core/SceneConverter.cpp
    Core/OofTextures.cpp
    Core/SinArchiveModels.cpp
    Core/SinExport.cpp
    Core/RigModel.cpp
    Core/RigRender.cpp
Core/OutrageGraphics.cpp
Core/OutrageModel.cpp
Core/OofPose.cpp
Core/OofRender.cpp
    Core/HyperRipper.cpp
    Core/HyperRipperSearch.cpp
    Core/TypeIdentifier.cpp
    Core/FileTypes.cpp
    Core/ListTemplate.cpp
    Core/ExternalTools.cpp
    Core/TextureConverters.cpp
    Core/HrfFile.cpp
    Core/RipNaming.cpp
    Core/PreviewWorker.cpp
    ${PROJECT_SOURCE_DIR}/../driver/cpp/src/codecs/Dm2Demo.cpp
    ${PROJECT_SOURCE_DIR}/../driver/cpp/src/codecs/Dm2State.cpp
    ${PROJECT_SOURCE_DIR}/../driver/cpp/src/codecs/SinWallTexture.cpp
    ${PROJECT_SOURCE_DIR}/../driver/cpp/src/codecs/MilesPlugin.cpp
    Core/TgaDecoder.cpp
    Core/ThumbnailWorker.cpp)
target_include_directories(Core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR} PRIVATE ${PROJECT_SOURCE_DIR}/../driver/cpp/src)
find_package(Threads REQUIRED)
find_package(ZLIB REQUIRED)
target_link_libraries(Core PUBLIC Dudi7 spdlog::spdlog Microsoft.GSL::GSL Threads::Threads ZLIB::ZLIB)
dup_precompile_headers(Core <algorithm> <array> <atomic> <cmath> <cstdint> <cstring> <filesystem> <fstream> <functional> <map> <memory>
    <mutex> <optional> <span> <sstream> <string> <string_view> <thread> <vector>)

qt_add_resources(RESOURCE_FILES ${PROJECT_SOURCE_DIR}/resources/resources.qrc)
# The sources are in a library of objects, apart from the resources and the translations: the commands that make those wait for
# Core to be linked, and every source of their target would wait with them.
add_library(Ui OBJECT
    main.cpp
    Ui/AboutDialog.cpp
    Ui/ArchiveTableModel.cpp
    Ui/ExplorerPanel.cpp
    Ui/FolderTreeModel.cpp
    Ui/HyperRipperDialog.cpp
    Ui/MpegOptionsDialog.cpp
    Ui/Icons.cpp
    Ui/Languages.cpp
    Ui/ListDialog.cpp
    Ui/ListTemplates.cpp
    Ui/ImageViewer.cpp
    Ui/JobsPanel.cpp
    Ui/MainWindow.cpp
    Ui/MeshViewer.cpp
    Ui/ModelViewer.cpp
    Ui/OptionsDialog.cpp
    Ui/PreviewPanel.cpp
    Ui/StructuredText.cpp
    Ui/QtLogSink.cpp
    Ui/RigViewer.cpp
    Ui/ViewNavigation.cpp
    Ui/ThemeManager.cpp)
add_executable(dragonunpacker
    ${RESOURCE_FILES}
    $<$<BOOL:${WIN32}>:${PROJECT_SOURCE_DIR}/resources/dragonunpacker.rc>)
target_compile_definitions(Ui PRIVATE DUP_VERSION="${PROJECT_VERSION}")
target_link_libraries(dragonunpacker PRIVATE Ui)
target_link_libraries(Ui PUBLIC Core Qt6::Widgets Qt6::Multimedia Qt6::MultimediaWidgets Qt6::Svg)
dup_precompile_headers(Ui <algorithm> <array> <atomic> <cmath> <cstdint> <filesystem> <fstream> <functional> <map> <memory>
    <mutex> <optional> <span> <string> <string_view> <thread> <vector> <spdlog/spdlog.h>
    <QAction> <QApplication> <QCheckBox> <QComboBox> <QDialog> <QFileInfo> <QHeaderView> <QImage> <QLabel> <QMouseEvent> <QPainter>
    <QPushButton> <QTimer> <QTreeView> <QVBoxLayout> <QWidget>)
# moc needs nothing that Dudi7 and Core make: do not wait for them to be linked before the first file is compiled
set_target_properties(Ui PROPERTIES AUTOGEN_ORIGIN_DEPENDS OFF)
set_target_properties(Dudi7 Core dragonunpacker PROPERTIES AUTOMOC OFF) # no QObject in them
if (WIN32)
    # a GUI program (no console window) that keeps main() as its entry point
    set_target_properties(dragonunpacker PROPERTIES WIN32_EXECUTABLE ON)
    if (MSVC)
        target_link_options(dragonunpacker PRIVATE /ENTRY:mainCRTStartup)
    endif ()
endif ()
if (TARGET Qt6::DBus)
    target_sources(Ui PRIVATE Ui/DesktopScheme.cpp)
    target_link_libraries(Ui PUBLIC Qt6::DBus)
    target_compile_definitions(Ui PRIVATE DUP_HAVE_DBUS)
endif ()

# Translations: lupdate writes translations/*.ts (target update_translations), lrelease makes the .qm files that are
# embedded in the executable and loaded by main.cpp according to the language of the settings or of the system.
file(GLOB TRANSLATED_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/Ui/*.cpp ${CMAKE_CURRENT_SOURCE_DIR}/Ui/*.h)
qt_add_translations(dragonunpacker
    TS_FILES ${PROJECT_SOURCE_DIR}/translations/dragonunpacker_pt_BR.ts
             ${PROJECT_SOURCE_DIR}/translations/dragonunpacker_es.ts
             ${PROJECT_SOURCE_DIR}/translations/dragonunpacker_it.ts
             ${PROJECT_SOURCE_DIR}/translations/dragonunpacker_fr.ts
             ${PROJECT_SOURCE_DIR}/translations/dragonunpacker_de.ts
             ${PROJECT_SOURCE_DIR}/translations/dragonunpacker_pl.ts
             ${PROJECT_SOURCE_DIR}/translations/dragonunpacker_ru.ts
             ${PROJECT_SOURCE_DIR}/translations/dragonunpacker_zh_CN.ts
             ${PROJECT_SOURCE_DIR}/translations/dragonunpacker_ja.ts
             ${PROJECT_SOURCE_DIR}/translations/dragonunpacker_ar.ts
             ${PROJECT_SOURCE_DIR}/translations/dragonunpacker_he.ts
    SOURCES ${TRANSLATED_SOURCES}
    RESOURCE_PREFIX /i18n)

# Installation. Linux: the executable in bin/, the driver in lib/dragonunpacker/plugins/ (found from the executable by
# DriverHost: PluginPath::Find), desktop file and icons in share/. Windows: dragonunpacker.exe next to plugins/drv_default.d6d
# (Qt's DLLs are added by "make.ps1 install", with windeployqt). The driver is built by ./make.sh build driver.
if (WIN32)
    set(DRIVER_BUILT ${PROJECT_SOURCE_DIR}/../build/plugins/drv_default.d6d)
    set(DRIVER_DESTINATION plugins)
    install(TARGETS dragonunpacker RUNTIME DESTINATION .)
else ()
    set(DRIVER_BUILT ${PROJECT_SOURCE_DIR}/../build/plugins/libdrv_default.d6d.so)
    set(DRIVER_DESTINATION ${CMAKE_INSTALL_LIBDIR}/dragonunpacker/plugins)
    install(TARGETS dragonunpacker RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
    if (DUP_PRODUCTION)
        # The libraries that the AppImage brings are in lib/dragonunpacker (a directory without libraries in the other packages).
        # DT_RPATH and not DT_RUNPATH: it is also searched for the dependencies of those libraries and of Qt's plugins, so
        # there is no LD_LIBRARY_PATH, which the programs started by this one (converters, web browser) would inherit.
        set_target_properties(dragonunpacker PROPERTIES INSTALL_RPATH "$ORIGIN/../lib/dragonunpacker")
        target_link_options(dragonunpacker PRIVATE -Wl,--disable-new-dtags)
    endif ()
endif ()
if (TARGET drv_default)
    install(TARGETS drv_default LIBRARY DESTINATION ${DRIVER_DESTINATION}) # built in the same tree (packaging/CMakeLists.txt)
elseif (EXISTS ${DRIVER_BUILT})
    install(FILES ${DRIVER_BUILT} DESTINATION ${DRIVER_DESTINATION})
else ()
    message(WARNING "the driver ${DRIVER_BUILT} does not exist yet: build it (make.sh build driver) before installing")
endif ()
if (NOT WIN32)
install(FILES ${PROJECT_SOURCE_DIR}/resources/dragonunpacker.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
set(LINUX_PACKAGING ${PROJECT_SOURCE_DIR}/../packaging/linux)
string(TIMESTAMP DUP_RELEASE_DATE "%Y-%m-%d" UTC) # follows SOURCE_DATE_EPOCH
configure_file(${LINUX_PACKAGING}/io.github.tiglate.DragonUnpackerpp.metainfo.xml.in
               ${CMAKE_CURRENT_BINARY_DIR}/io.github.tiglate.DragonUnpackerpp.metainfo.xml @ONLY)
install(FILES ${CMAKE_CURRENT_BINARY_DIR}/io.github.tiglate.DragonUnpackerpp.metainfo.xml DESTINATION ${CMAKE_INSTALL_DATADIR}/metainfo)
install(FILES ${LINUX_PACKAGING}/dragonunpacker.1 DESTINATION ${CMAKE_INSTALL_DATADIR}/man/man1)
install(FILES ${PROJECT_SOURCE_DIR}/resources/dragonunpacker.svg DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps)
foreach (size 16 24 32 48 64 128 256 512)
    install(FILES ${PROJECT_SOURCE_DIR}/resources/icons/dragonunpacker-${size}.png
            DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/${size}x${size}/apps RENAME dragonunpacker.png)
endforeach ()
endif ()
