# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at http://mozilla.org/MPL/2.0/.

# The driver and the interface in one build tree, for the packages (make.sh deb, appimage, package): with a single Ninja the
# files of both are compiled together, and no core waits for the end of one part to begin the other.
cmake_minimum_required(VERSION 3.22)
project(dragonunpacker_packages LANGUAGES CXX)

set(DUP_PRODUCTION ON CACHE BOOL "")
set(DUP_BUILD_TESTS OFF CACHE BOOL "")
set(DUP_OUTPUT_DIR "${CMAKE_BINARY_DIR}" CACHE PATH "")

# the driver first: the install rules of the interface use its target
add_subdirectory(../driver/cpp driver)
add_subdirectory(../app app)
