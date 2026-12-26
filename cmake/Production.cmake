# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at http://mozilla.org/MPL/2.0/.

# The options of the binaries that are distributed (make.sh deb, appimage, package): -DDUP_PRODUCTION=ON, for GCC and Clang.
# Included by driver/cpp and app after project() and before any target. No -march: the packages run on any CPU of the architecture.
option(DUP_PRODUCTION "Optimize and harden for distribution (LTO, -O3, full RELRO, stripped)" OFF)

if (DUP_PRODUCTION)
    if (MSVC)
        message(FATAL_ERROR "DUP_PRODUCTION is for GCC and Clang")
    endif ()
    include(CheckCXXCompilerFlag)
    include(CheckIPOSupported)
    include(CheckPIESupported)

    set(CMAKE_CXX_FLAGS_RELEASE "-O3 -DNDEBUG")
    check_ipo_supported(LANGUAGES CXX)
    # Qt is linked with -Bsymbolic: the program must use Qt's own variables (QCoreApplication::self) and not copies of them.
    # -fPIC is not enough with LTO, which knows that it makes an executable and brings the copies back: a crash at start.
    # The linker refuses the copies too, so that such a mistake is an error of the build.
    check_cxx_compiler_flag(-mno-direct-extern-access DUP_HAS_INDIRECT_ACCESS)
    if (DUP_HAS_INDIRECT_ACCESS)
        add_compile_options(-mno-direct-extern-access)
        add_link_options(-mno-direct-extern-access)
        set(CMAKE_INTERPROCEDURAL_OPTIMIZATION ON)
    else ()
        message(WARNING "no -mno-direct-extern-access in this compiler: built without link time optimization")
    endif ()
    add_link_options(-Wl,-z,nocopyreloc)
    check_pie_supported(LANGUAGES CXX)
    set(CMAKE_POSITION_INDEPENDENT_CODE ON)

    # each function in its section, so that the linker can drop the ones nobody calls; no build paths in the binaries
    get_filename_component(DUP_REPOSITORY "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
    add_compile_options(-ffunction-sections -fdata-sections -fno-plt -ffile-prefix-map=${DUP_REPOSITORY}=.)

    # the program reads files from anywhere: the usual hardening of the distributions
    add_compile_options(-U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=3 -fstack-protector-strong)
    foreach (flag -fstack-clash-protection -fcf-protection)
        string(MAKE_C_IDENTIFIER "DUP_HAS${flag}" supported)
        check_cxx_compiler_flag(${flag} ${supported})
        if (${supported})
            add_compile_options(${flag})
        endif ()
    endforeach ()
    # relative relocations in the compact format: smaller files that start faster (glibc 2.36)
    include(CheckLinkerFlag)
    check_linker_flag(CXX "-Wl,-z,pack-relative-relocs" DUP_HAS_RELR)
    if (DUP_HAS_RELR)
        add_link_options(-Wl,-z,pack-relative-relocs)
    endif ()
    add_link_options(-Wl,-O2 -Wl,--gc-sections -Wl,--as-needed -Wl,-z,relro -Wl,-z,now -Wl,-z,noexecstack -s)
endif ()
