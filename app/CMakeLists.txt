cmake_minimum_required(VERSION 3.20)

project(dragonunpacker
        VERSION 6.0.0
        DESCRIPTION "Dragon UnPACKer++, Qt user interface"
        LANGUAGES CXX)

include(GNUInstallDirs)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if (MSVC)
    # UTF-8 sources and execution charset, standard conformance, multi-process compilation, no min/max macros
    add_compile_options(/utf-8 /W3 /permissive- /EHsc /Zc:__cplusplus /MP)
    add_compile_definitions(NOMINMAX _CRT_SECURE_NO_WARNINGS _USE_MATH_DEFINES)
else ()
    add_compile_options(-Wall -Wextra -Wshadow)
endif ()

include(${CMAKE_CURRENT_SOURCE_DIR}/../cmake/Production.cmake)

include(${CMAKE_CURRENT_SOURCE_DIR}/../cmake/BuildSpeed.cmake)

# Distribution packages by default; with the vcpkg toolchain (make.sh --use-vcpkg) the same names resolve to vcpkg's.
find_package(Qt6 6.4 REQUIRED COMPONENTS Widgets Multimedia MultimediaWidgets Svg LinguistTools)
# The desktop's light/dark preference (and its changes) comes from the freedesktop settings portal over D-Bus
if (NOT WIN32)
    find_package(Qt6 6.4 QUIET COMPONENTS DBus)
endif ()
find_package(spdlog REQUIRED)
find_package(Microsoft.GSL REQUIRED)

set(CMAKE_AUTOMOC ON)

# The DUDI 7 header is shared with the Pascal drivers: one source of truth.
set(DUDI7_INCLUDE_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../driver/contract)

add_subdirectory(src)

option(DUP_BUILD_TESTS "Build the tests of the interface" ON)
if (DUP_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif ()
