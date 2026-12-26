# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at http://mozilla.org/MPL/2.0/.

# Faster builds with GCC and Clang, for driver/cpp and app: mold and ccache when they are installed, and precompiled headers
# (dup_precompile_headers; -DCMAKE_DISABLE_PRECOMPILE_HEADERS=ON turns them off, to check that every file has its includes).
if (NOT MSVC)
    find_program(MOLD_LINKER mold)
    if (MOLD_LINKER)
        include(CheckLinkerFlag)
        check_linker_flag(CXX "-fuse-ld=mold" LINKER_SUPPORTS_MOLD)
        if (LINKER_SUPPORTS_MOLD)
            add_link_options(-fuse-ld=mold)
        endif ()
    endif ()
endif ()

find_program(CCACHE_PROGRAM ccache)
if (CCACHE_PROGRAM AND NOT CMAKE_CXX_COMPILER_LAUNCHER)
    if (MSVC)
        set(CMAKE_CXX_COMPILER_LAUNCHER ${CCACHE_PROGRAM})
    else ()
        # what ccache asks for to cache the files that use a precompiled header
        set(CMAKE_CXX_COMPILER_LAUNCHER ${CMAKE_COMMAND} -E env CCACHE_SLOPPINESS=pch_defines,time_macros,include_file_mtime,include_file_ctime ${CCACHE_PROGRAM})
        if (CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
            add_compile_options(-fpch-preprocess)
        endif ()
    endif ()
endif ()

function(dup_precompile_headers target)
    if (NOT MSVC)
        target_precompile_headers(${target} PRIVATE ${ARGN})
    endif ()
endfunction()
