# Unit tests of the portable layers (Dudi7, Core): no Qt, no display. The tests that open archives need the Pascal driver
# (built by ./make.sh build driver) and the synthetic fixtures of the driver tests, which are generated here.

add_executable(dragonunpacker_tests
    test_main.cpp
    TestSupport.h
    test_entry_names.cpp
    test_file_masks.cpp
    test_archive_index.cpp
    test_app_settings.cpp
    test_tga_decoder.cpp
    test_outrage.cpp
    test_oof_pose.cpp
    test_oof_render.cpp
    test_oof_export.cpp
    test_sin_bsp.cpp
    test_rig.cpp
    test_sin_model.cpp
    test_sin_export.cpp
    test_driver.cpp
    test_extractor.cpp
    test_extraction_job.cpp
    test_preview.cpp
    test_thumbnails.cpp
    test_hyper_ripper.cpp
    test_hrf.cpp
    test_file_types.cpp
    test_list_template.cpp
    test_external_tools.cpp
    test_texture_converters.cpp
    test_entry_list.cpp)
target_include_directories(dragonunpacker_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${PROJECT_SOURCE_DIR}/src)
find_package(Threads REQUIRED)
target_link_libraries(dragonunpacker_tests PRIVATE Core Threads::Threads)

# Opt-in audit of a user's own SiN Gold installation; never a CI test.
add_executable(sin_asset_probe EXCLUDE_FROM_ALL audit_sin.cpp)
target_link_libraries(sin_asset_probe PRIVATE Core Qt6::Gui)

if (WIN32)
    set(PLUGIN_DEFAULT ${PROJECT_SOURCE_DIR}/../build/plugins/drv_default.d6d)
else ()
    set(PLUGIN_DEFAULT ${PROJECT_SOURCE_DIR}/../build/plugins/libdrv_default.d6d.so)
endif ()
set(FIXTURES_DIR ${CMAKE_CURRENT_BINARY_DIR}/fixtures)

include(CTest)
find_package(Python3 REQUIRED COMPONENTS Interpreter)

add_test(NAME fixtures_generate
         COMMAND ${Python3_EXECUTABLE} -I ${PROJECT_SOURCE_DIR}/../driver/tests/make_fixtures.py ${FIXTURES_DIR})
set_tests_properties(fixtures_generate PROPERTIES FIXTURES_SETUP fixtures)

add_test(NAME unit COMMAND dragonunpacker_tests)
set_tests_properties(unit PROPERTIES
    FIXTURES_REQUIRED fixtures
    ENVIRONMENT "DUP_PLUGIN=${PLUGIN_DEFAULT};DUP_FIXTURES=${FIXTURES_DIR}")

# Smoke tests of the application itself, without a display (Qt's offscreen platform).
set(APP_ENV "DUP_PLUGIN=${PLUGIN_DEFAULT};QT_QPA_PLATFORM=offscreen")
if (BUILD_TESTING)
    add_executable(structured_text_tests test_structured_text.cpp ../src/Ui/StructuredText.cpp)
    target_include_directories(structured_text_tests PRIVATE ${PROJECT_SOURCE_DIR}/src)
    target_link_libraries(structured_text_tests PRIVATE Qt6::Widgets)
    add_test(NAME structured_text COMMAND structured_text_tests)
    set_tests_properties(structured_text PROPERTIES ENVIRONMENT "${APP_ENV}" TIMEOUT 60)

    target_sources(dragonunpacker PRIVATE test_dock_layout.cpp)
    target_compile_definitions(dragonunpacker PRIVATE DUP_TEST_DOCK_LAYOUT)
    add_test(NAME ui_dock_layout
             COMMAND dragonunpacker --settings=${CMAKE_CURRENT_BINARY_DIR}/ui_dock_layout.ini --test-dock-layout --quit)
    set_tests_properties(ui_dock_layout PROPERTIES ENVIRONMENT "${APP_ENV}" TIMEOUT 60)
endif ()
add_test(NAME ui_extract_all
         COMMAND dragonunpacker --settings=${CMAKE_CURRENT_BINARY_DIR}/ui_settings.ini --open=${FIXTURES_DIR}/dups.wad
                 --extract-all=${CMAKE_CURRENT_BINARY_DIR}/ui_out --quit)
add_test(NAME ui_screenshot
         COMMAND dragonunpacker --settings=${CMAKE_CURRENT_BINARY_DIR}/ui_settings.ini --open=${FIXTURES_DIR}/test.pak
                 --folder=sub/dir --screenshot=${CMAKE_CURRENT_BINARY_DIR}/ui_shot.png --quit)
add_test(NAME ui_open_missing_file_does_not_block
         COMMAND dragonunpacker --settings=${CMAKE_CURRENT_BINARY_DIR}/ui_settings.ini --open=/nonexistent/file.pak --quit)
set_tests_properties(ui_extract_all ui_screenshot ui_open_missing_file_does_not_block PROPERTIES
    FIXTURES_REQUIRED fixtures ENVIRONMENT "${APP_ENV}" TIMEOUT 60)

# the HyperRipper on a file of this build tree (any binary has something or nothing to find: the run must end cleanly)
add_test(NAME ui_hyperripper_open
         COMMAND dragonunpacker --settings=${CMAKE_CURRENT_BINARY_DIR}/ui_settings.ini --rip=${FIXTURES_DIR}/obj22.bundle --thumbnails
                 --screenshot=${CMAKE_CURRENT_BINARY_DIR}/ui_rip.png --quit)
set_tests_properties(ui_hyperripper_open PROPERTIES FIXTURES_REQUIRED fixtures ENVIRONMENT "${APP_ENV}" TIMEOUT 60)

add_test(NAME hyperripper_routes
         COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/test_hyperripper_routes.py $<TARGET_FILE:dragonunpacker>)
set_tests_properties(hyperripper_routes PROPERTIES ENVIRONMENT "${APP_ENV}" TIMEOUT 60)

foreach(DIALOG options hyperripper viewer-help)
    add_test(NAME ui_dialog_${DIALOG}
             COMMAND dragonunpacker --settings=${CMAKE_CURRENT_BINARY_DIR}/ui_settings.ini --show-dialog=${DIALOG}
                     --screenshot=${CMAKE_CURRENT_BINARY_DIR}/ui_dialog_${DIALOG}.png --quit)
    set_tests_properties(ui_dialog_${DIALOG} PROPERTIES ENVIRONMENT "${APP_ENV}" TIMEOUT 60)
endforeach()

add_test(NAME ui_language_pt_BR
         COMMAND dragonunpacker --settings=${CMAKE_CURRENT_BINARY_DIR}/ui_settings.ini --language=pt_BR --open=${FIXTURES_DIR}/test.pak
                 --screenshot=${CMAKE_CURRENT_BINARY_DIR}/ui_pt.png --quit)
set_tests_properties(ui_language_pt_BR PROPERTIES FIXTURES_REQUIRED fixtures ENVIRONMENT "${APP_ENV}" TIMEOUT 60)

# a thumbnail clicked in the thumbnail view is what "Extract selected" extracts (the click selects one cell, not a row)
add_test(NAME ui_extract_selected_thumbnail
         COMMAND ${CMAKE_COMMAND} -E rm -rf ${CMAKE_CURRENT_BINARY_DIR}/ui_thumb_out)
add_test(NAME ui_extract_selected_thumbnail_run
         COMMAND dragonunpacker --settings=${CMAKE_CURRENT_BINARY_DIR}/ui_settings.ini --open=${FIXTURES_DIR}/test.pak --thumbnails
                 --select=hello.txt --extract-selected=${CMAKE_CURRENT_BINARY_DIR}/ui_thumb_out --quit)
add_test(NAME ui_extract_selected_thumbnail_check
         COMMAND ${CMAKE_COMMAND} -E cat ${CMAKE_CURRENT_BINARY_DIR}/ui_thumb_out/hello.txt)
set_tests_properties(ui_extract_selected_thumbnail PROPERTIES FIXTURES_SETUP thumb_out)
set_tests_properties(ui_extract_selected_thumbnail_run PROPERTIES FIXTURES_REQUIRED "fixtures;thumb_out" FIXTURES_SETUP thumb_done
                     ENVIRONMENT "${APP_ENV}" TIMEOUT 60)
set_tests_properties(ui_extract_selected_thumbnail_check PROPERTIES FIXTURES_REQUIRED thumb_done)

# a right click on a thumbnail selects it in place of the selection and opens the menu of that entry
add_test(NAME ui_thumbnail_right_click
         COMMAND dragonunpacker --settings=${CMAKE_CURRENT_BINARY_DIR}/ui_settings.ini --open=${FIXTURES_DIR}/test.pak --thumbnails
                 --select=hello.txt --right-click=empty.dat --print-entry-menu)
set_tests_properties(ui_thumbnail_right_click PROPERTIES FIXTURES_REQUIRED fixtures ENVIRONMENT "${APP_ENV}" TIMEOUT 60
                     PASS_REGULAR_EXPRESSION "- empty.dat\n\\+ ")

# the level of the .jam fixture in the 3D viewer, moved with the right button (the hook fails when no 3D view is shown)
add_test(NAME ui_view_drag
         COMMAND dragonunpacker --settings=${CMAKE_CURRENT_BINARY_DIR}/ui_settings.ini --open=${FIXTURES_DIR}/req_v2.jam --select=level.gltf
                 --view-drag=right,40,20 --screenshot=${CMAKE_CURRENT_BINARY_DIR}/ui_view_drag.png --quit)
set_tests_properties(ui_view_drag PROPERTIES FIXTURES_REQUIRED fixtures ENVIRONMENT "${APP_ENV}" TIMEOUT 60)

# the buttons of the 3D viewer: the lightmaps of the fixture level switched off by their button, an OBJ zoomed by its button
add_test(NAME ui_view_button_level
         COMMAND dragonunpacker --settings=${CMAKE_CURRENT_BINARY_DIR}/ui_settings.ini --open=${FIXTURES_DIR}/req_v2.jam --select=level.gltf
                 --view-button=lightmap --screenshot=${CMAKE_CURRENT_BINARY_DIR}/ui_view_button_level.png --quit)
add_test(NAME ui_view_button_mesh
         COMMAND dragonunpacker --settings=${CMAKE_CURRENT_BINARY_DIR}/ui_settings.ini --open=${FIXTURES_DIR}/req_static.mdl --select=req_static.obj
                 --view-button=zoom-in --screenshot=${CMAKE_CURRENT_BINARY_DIR}/ui_view_button_mesh.png --quit)
set_tests_properties(ui_view_button_level ui_view_button_mesh PROPERTIES FIXTURES_REQUIRED fixtures ENVIRONMENT "${APP_ENV}" TIMEOUT 60)

add_test(NAME ui_drag_out
         COMMAND dragonunpacker --settings=${CMAKE_CURRENT_BINARY_DIR}/ui_settings.ini --open=${FIXTURES_DIR}/dups.wad --test-drag-out --quit)
set_tests_properties(ui_drag_out PROPERTIES FIXTURES_REQUIRED fixtures ENVIRONMENT "${APP_ENV}" TIMEOUT 60)

# every text of the interface is translated in every language, with the same %1 and line breaks (tools/translations_data.py)
add_test(NAME translations_complete
         COMMAND ${Python3_EXECUTABLE} -I ${PROJECT_SOURCE_DIR}/tools/apply_translations.py --check)

# the interface starts in a language written from right to left, and in one with another script
foreach(LANGUAGE ar he ja)
    add_test(NAME ui_language_${LANGUAGE}
             COMMAND dragonunpacker --settings=${CMAKE_CURRENT_BINARY_DIR}/ui_settings_${LANGUAGE}.ini --language=${LANGUAGE}
                     --open=${FIXTURES_DIR}/test.pak --screenshot=${CMAKE_CURRENT_BINARY_DIR}/ui_${LANGUAGE}.png --quit)
    set_tests_properties(ui_language_${LANGUAGE} PROPERTIES FIXTURES_REQUIRED fixtures ENVIRONMENT "${APP_ENV}" TIMEOUT 60)
endforeach()

# the lists made from the templates of v5 (File > Create a list from a template), by the command line hook
foreach(TEMPLATE text-list text-db xml-db homepage)
    add_test(NAME ui_create_list_${TEMPLATE}
             COMMAND dragonunpacker --settings=${CMAKE_CURRENT_BINARY_DIR}/ui_settings.ini --open=${FIXTURES_DIR}/test.pak
                     --create-list=${CMAKE_CURRENT_BINARY_DIR}/ui_list_${TEMPLATE}.txt --list-template=${TEMPLATE} --quit)
    set_tests_properties(ui_create_list_${TEMPLATE} PROPERTIES FIXTURES_REQUIRED fixtures ENVIRONMENT "${APP_ENV}" TIMEOUT 60)
endforeach()

# the identification of the file types from the content, by the command line hook
add_test(NAME ui_identify
         COMMAND dragonunpacker --settings=${CMAKE_CURRENT_BINARY_DIR}/ui_settings.ini --open=${FIXTURES_DIR}/test.pak --identify --quit)
set_tests_properties(ui_identify PROPERTIES FIXTURES_REQUIRED fixtures ENVIRONMENT "${APP_ENV}" TIMEOUT 60 PASS_REGULAR_EXPRESSION "hello.txt\ttext\t")

# the Explorer panel: a file of an open folder opened from its tree (in a sub-folder too), then the folder of the last run
set(EXPLORER_DIR ${CMAKE_CURRENT_BINARY_DIR}/explorer)
add_test(NAME ui_explorer_prepare
         COMMAND ${CMAKE_COMMAND} -DFIXTURES=${FIXTURES_DIR} -DOUT=${EXPLORER_DIR} -P ${CMAKE_CURRENT_SOURCE_DIR}/prepare_explorer.cmake)
set_tests_properties(ui_explorer_prepare PROPERTIES FIXTURES_REQUIRED fixtures FIXTURES_SETUP explorer)
add_test(NAME ui_explorer_open
         COMMAND dragonunpacker --settings=${EXPLORER_DIR}/ui.ini --open-folder=${EXPLORER_DIR}/game --explorer-open=data/test.pak
                 --screenshot=${CMAKE_CURRENT_BINARY_DIR}/ui_explorer.png --quit)
set_tests_properties(ui_explorer_open PROPERTIES FIXTURES_REQUIRED "fixtures;explorer" FIXTURES_SETUP explorer_saved ENVIRONMENT "${APP_ENV}" TIMEOUT 60)
add_test(NAME ui_explorer_restored
         COMMAND dragonunpacker --settings=${EXPLORER_DIR}/ui.ini --explorer-open=data/test.pak --quit)
set_tests_properties(ui_explorer_restored PROPERTIES FIXTURES_REQUIRED explorer_saved ENVIRONMENT "${APP_ENV}" TIMEOUT 60)
# a file that is not an archive leaves the shown archive open: its entries are the ones identified
add_test(NAME ui_open_failure_keeps_archive
         COMMAND dragonunpacker --settings=${EXPLORER_DIR}/keep.ini --open-folder=${EXPLORER_DIR}/game --explorer-open=data/test.pak
                 --open=${EXPLORER_DIR}/game/unknown.zzz --identify --quit)
set_tests_properties(ui_open_failure_keeps_archive PROPERTIES FIXTURES_REQUIRED "fixtures;explorer" ENVIRONMENT "${APP_ENV}" TIMEOUT 60
                     PASS_REGULAR_EXPRESSION "hello.txt\ttext\t")
add_test(NAME ui_open_folder_missing
         COMMAND dragonunpacker --settings=${CMAKE_CURRENT_BINARY_DIR}/ui_missing.ini --open-folder=/nonexistent/folder --quit)
set_tests_properties(ui_open_folder_missing PROPERTIES ENVIRONMENT "${APP_ENV}" TIMEOUT 60 WILL_FAIL TRUE)
# a start with a layout saved before the Explorer panel existed. Moving a dock after restoreState crashed here, but only on
# Wayland: run it also with "-platform wayland" after a change of the docks (freed memory is overwritten to show such errors)
add_test(NAME ui_old_layout
         COMMAND dragonunpacker --settings=${EXPLORER_DIR}/old_layout.ini --open-folder=${EXPLORER_DIR}/game --quit)
set_tests_properties(ui_old_layout PROPERTIES FIXTURES_REQUIRED explorer ENVIRONMENT "${APP_ENV};MALLOC_PERTURB_=165" TIMEOUT 60)
