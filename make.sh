#!/usr/bin/env bash
#
# make.sh -- one entry point to build, run, test, install and package Dragon UnPACKer++.
#
#   driver/   the format driver (C++20, a plain C ABI shared library, "DUDI 7")
#   app/      the Qt 6 interface (C++20, CMake + Ninja)
#
# See README.md for the prerequisites and CLAUDE.md for the architecture.
set -euo pipefail

SOURCE_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
DRIVER_DIR="$SOURCE_DIR/driver"
APP_DIR="$SOURCE_DIR/app"
BUILD_DIR="$SOURCE_DIR/build"
APP_BUILD_DIR="$APP_DIR/build"
PRODUCTION_DIR="$BUILD_DIR/production"
PACKAGING_DIR="$SOURCE_DIR/packaging/linux"
DIST_DIR="$SOURCE_DIR/dist"
INSTALL_PREFIX="$SOURCE_DIR/install"
PLUGIN="$BUILD_DIR/plugins/libdrv_default.d6d.so"
CLI="$BUILD_DIR/tools/dudi7cli"
JOBS="$(nproc 2>/dev/null || sysctl -n hw.ncpu 2>/dev/null || echo 4)"
VERBOSE=0
REBUILD=0
DEB_VERSION=""
APPIMAGE_RUNTIME=""
DOWNLOAD_RUNTIME=0
WORK_DIR=""

# the AppImage runtime (what mounts and starts the image) is pinned: release and checksum
RUNTIME_URL="https://github.com/AppImage/type2-runtime/releases/download/20251108/runtime-x86_64"
RUNTIME_SHA256="2fca8b443c92510f1483a883f60061ad09b46b978b2631c807cd873a47ec260d"

usage() {
    cat <<EOT
Usage: ./make.sh <action> [target] [options] [-- application arguments]

Actions:
  build [target]   Compile. Targets: "all" (default: driver, then the interface), "driver" (the plugin
                    libdrv_default.d6d.so and the dudi7cli test tool), "ui" (the Qt interface), "cli" (the
                    same build as "driver").
  rebuild [target] Same as "build" but recompiles everything.
  run              Build, then start the interface. Everything after "--" is passed to it:
                    --open=FILE --folder=a/b --select=NAME --theme=system|dark|light --recursive --sort=COL
                    --extract-all=DIR | --extract-selected=DIR --screenshot=F.png --quit
                    (add -platform offscreen when there is no display).
  test             Build, then run every automated test that needs no game files: the driver
                    (driver/tests/run_all.sh) and the interface (ctest in app/).
  test-driver      Only the driver tests.
  test-ui          Only the interface tests (unit tests and smoke tests that start the application offscreen).
  e2e FILE...      End to end: the interface extracts each archive (offscreen) and the MD5 of every
                    file is compared with the driver listing.
  sweep DIR...     False-positive sweep of the driver on the files under DIR.
  bench FILE       Time the opening and indexing of an archive (no window).
  list FILE        List an archive with the command line tool (name, offset, size, MD5).
  extract FILE DIR Extract every entry of an archive into DIR with the command line tool.
  configure        Check the prerequisites.
  clean            Remove build outputs.
  purge            Same as clean, plus install/, dist/ and Python caches.
  declutter        Remove the Python caches.
  install          Build and install under the prefix (bin/dragonunpacker, lib/dragonunpacker/plugins/,
                    desktop file and icons in share/).
  package          Make a tar.gz of the installation (dist/).
  deb              Make a Debian package (dist/) for the distribution release of this machine.
  appimage         Make an AppImage (dist/, x86_64) that brings Qt and the other libraries.
                    The three package actions share a production build of their own (build/production/: -O3, link
                    time optimization, hardened, stripped) and start the packaged program before writing the package.

Options:
  -p, --prefix DIR   Install prefix (default: ./install).
  -j, --jobs N       Parallel compiler processes (default: all cores, currently $JOBS).
  -B, --rebuild-all  Recompile everything.
  --deb-version V    Version of the Debian package (default: the version of the project and "-1").
  --download-runtime Let "appimage" download the pinned AppImage runtime (once, kept in ~/.cache/dragonunpacker).
  --runtime FILE     AppImage type 2 runtime to use in place of the pinned one.
  -v, --verbose      Show the compiler output instead of the last lines.
  -h, --help         Show this help.

Examples:
  ./make.sh build
  ./make.sh run -- --open=/tmp/pak0.pak
  ./make.sh test
  ./make.sh list ~/games/Quake/id1/pak0.pak
  ./make.sh install -p /opt/dragonunpacker
  ./make.sh deb
  ./make.sh appimage --download-runtime
EOT
}

die() {
    echo "make.sh: error: $*" >&2
    exit 1
}

need_prog() {
    command -v "$1" >/dev/null 2>&1 || die "'$1' not found on PATH (see README.md, section Building)"
}

# the tools are quiet when they work; show everything with -v, otherwise only on failure
run_quiet() {
    local log rc=0
    if [ "$VERBOSE" -eq 1 ]; then
        "$@"
        return
    fi
    log="$(mktemp)"
    "$@" >"$log" 2>&1 || rc=$?
    if [ "$rc" -ne 0 ]; then
        cat "$log" >&2
        rm -f "$log"
        die "command failed ($rc): $*"
    fi
    grep -E "Error|Fatal|Linking|lines compiled" "$log" | tail -4 || true
    rm -f "$log"
}

do_configure() {
    need_prog python3
    need_prog cmake
    need_prog ninja
    command -v qmake6 >/dev/null 2>&1 || command -v qtpaths6 >/dev/null 2>&1 || echo "make.sh: note: Qt 6 development packages not found on PATH" >&2
    command -v gcc >/dev/null 2>&1 || echo "make.sh: note: gcc not found, the C ABI harness of the driver tests needs it" >&2
    command -v lzop >/dev/null 2>&1 || echo "make.sh: note: lzop not found, driver/tests/verify_lzo.py will fail" >&2
    command -v ccache >/dev/null 2>&1 || echo "make.sh: note: ccache not found, rebuilds will be slower" >&2
    command -v mold >/dev/null 2>&1 || echo "make.sh: note: mold not found, linking will be slower" >&2
    command -v mksquashfs >/dev/null 2>&1 || echo "make.sh: note: mksquashfs not found (squashfs-tools), only the appimage action needs it" >&2
    echo "prerequisites checked: cmake $(cmake --version | head -1 | cut -d' ' -f3), g++ $(g++ -dumpversion 2>/dev/null)"
}

build_driver() {
    need_prog cmake
    need_prog ninja
    run_quiet cmake -S "$DRIVER_DIR/cpp" -B "$BUILD_DIR/cpp" -G Ninja -DCMAKE_BUILD_TYPE=Release
    local a=(--parallel "$JOBS")
    [ "$REBUILD" -eq 1 ] && a+=(--clean-first)
    run_quiet cmake --build "$BUILD_DIR/cpp" "${a[@]}"
}

build_cli() {
    build_driver
}

build_ui() {
    need_prog cmake
    need_prog ninja
    if [ ! -f "$APP_BUILD_DIR/build.ninja" ]; then
        run_quiet cmake -S "$APP_DIR" -B "$APP_BUILD_DIR" -G Ninja -DCMAKE_BUILD_TYPE=Release
    fi
    local a=(--parallel "$JOBS")
    [ "$REBUILD" -eq 1 ] && a+=(--clean-first)
    run_quiet cmake --build "$APP_BUILD_DIR" "${a[@]}"
}

do_build() {
    case "${1:-all}" in
        all)    build_driver; build_ui ;;
        driver) build_driver ;;
        ui)     build_ui ;;
        cli)    build_cli ;;
        *)      die "unknown build target: $1 (all, driver, ui, cli)" ;;
    esac
    echo "built: ${1:-all}"
}

do_run() {
    do_build all
    echo "starting the interface"
    DUP_PLUGIN="$PLUGIN" exec "$APP_BUILD_DIR/src/dragonunpacker" "$@"
}

do_test_driver() {
    build_driver
    "$DRIVER_DIR/tests/run_all.sh"
}

do_test_ui() {
    build_driver
    build_ui
    ctest --test-dir "$APP_BUILD_DIR" --output-on-failure
}

do_test() {
    local log ui rc=0
    build_driver
    build_ui
    # both suites at the same time: they share only the built files. The output of the second one is shown when it ends.
    log="$(mktemp)"
    ctest --test-dir "$APP_BUILD_DIR" --output-on-failure >"$log" 2>&1 &
    ui=$!
    "$DRIVER_DIR/tests/run_all.sh" || rc=1
    wait "$ui" || rc=1
    cat "$log"
    rm -f "$log"
    [ "$rc" -eq 0 ] || die "tests failed"
}

do_e2e() {
    [ $# -gt 0 ] || die "e2e needs at least one archive"
    build_driver
    build_cli
    build_ui
    "$APP_DIR/tests/e2e.sh" "$@"
}

do_sweep() {
    [ $# -gt 0 ] || die "sweep needs at least one directory"
    build_driver
    build_cli
    python3 -I "$DRIVER_DIR/tests/sweep.py" "$PLUGIN" "$CLI" "$@"
}

do_bench() {
    [ $# -eq 1 ] || die "usage: ./make.sh bench FILE"
    build_driver
    build_ui
    DUP_PLUGIN="$PLUGIN" "$APP_BUILD_DIR/src/dragonunpacker" --benchmark="$1"
}

do_list() {
    [ $# -eq 1 ] || die "usage: ./make.sh list FILE"
    build_driver
    build_cli
    "$CLI" "$PLUGIN" "$1"
}

do_extract() {
    [ $# -eq 2 ] || die "usage: ./make.sh extract FILE DIR"
    build_driver
    build_cli
    mkdir -p "$2"
    "$CLI" "$PLUGIN" "$1" x "$2"
}

do_clean() {
    rm -rf "$BUILD_DIR" "$APP_BUILD_DIR"
    echo "removed the build outputs"
}

do_purge() {
    do_clean
    rm -rf "$INSTALL_PREFIX" "$SOURCE_DIR/dist"
    find "$DRIVER_DIR/tests" -name __pycache__ -type d -prune -exec rm -rf {} +
    echo "removed install/ and dist/"
}

do_declutter() {
    find "$DRIVER_DIR/tests" -name __pycache__ -type d -prune -exec rm -rf {} +
    echo "removed the Python caches"
}

do_install() {
    build_driver
    # configure again so that the install rules see the driver that was just built
    run_quiet cmake -S "$APP_DIR" -B "$APP_BUILD_DIR" -G Ninja -DCMAKE_BUILD_TYPE=Release
    build_ui
    cmake --install "$APP_BUILD_DIR" --prefix "$INSTALL_PREFIX" >/dev/null
    echo "installed in $INSTALL_PREFIX (run $INSTALL_PREFIX/bin/dragonunpacker)"
}

# --- packages ---------------------------------------------------------------------------------------------------------

project_version() {
    sed -n 's/^ *VERSION \([0-9][0-9.]*\).*/\1/p' "$APP_DIR/CMakeLists.txt" | head -1
}

# a temporary directory, removed when the script ends however it ends
make_work_dir() {
    WORK_DIR="$(mktemp -d)"
    chmod 755 "$WORK_DIR"
    trap 'rm -rf "$WORK_DIR"' EXIT
}

# the binaries of the packages: a build tree apart from the one of the development, see cmake/Production.cmake
build_production() {
    need_prog cmake
    need_prog ninja
    local a=(--parallel "$JOBS")
    [ "$REBUILD" -eq 1 ] && a+=(--clean-first)
    # the dates in the packages are the one of the last commit: the same sources give the same package
    if [ -z "${SOURCE_DATE_EPOCH:-}" ]; then
        SOURCE_DATE_EPOCH="$(git -C "$SOURCE_DIR" log -1 --format=%ct 2>/dev/null || date +%s)"
    fi
    export SOURCE_DATE_EPOCH
    echo "production build (optimized for distribution)"
    # lib and not lib/x86_64-linux-gnu: the program looks for its driver in ../lib/dragonunpacker/plugins
    run_quiet cmake -S "$SOURCE_DIR/packaging" -B "$PRODUCTION_DIR" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_LIBDIR=lib
    run_quiet cmake --build "$PRODUCTION_DIR" "${a[@]}" --target drv_default dragonunpacker
}

# install_production PREFIX
install_production() {
    run_quiet cmake --install "$PRODUCTION_DIR" --prefix "$1"
    install -d "$1/share/doc/dragonunpacker"
    install -m 644 "$PACKAGING_DIR/copyright" "$1/share/doc/dragonunpacker/copyright"
}

# smoke_test PROGRAM: the packaged program finds its driver and opens an archive, and its window can be shown
smoke_test() {
    local dir="$WORK_DIR/smoke" out
    local clean=(env -u DUP_PLUGIN -u LD_LIBRARY_PATH -u QT_PLUGIN_PATH HOME="$WORK_DIR/smoke" XDG_CONFIG_HOME="$WORK_DIR/smoke"
        QT_QPA_PLATFORM=offscreen APPIMAGE_EXTRACT_AND_RUN=1 TMPDIR="$WORK_DIR/smoke")
    rm -rf "$dir"
    mkdir -p "$dir"
    # a Quake PAK with one file, hello.txt
    { printf 'PACK\021\0\0\0\100\0\0\0hello'; printf 'hello.txt'; head -c 47 /dev/zero; printf '\014\0\0\0\005\0\0\0'; } >"$dir/test.pak"
    # from another directory: the program must find its files by itself, and not the ones of this repository
    cd "$dir"
    out="$("${clean[@]}" "$1" --benchmark="$dir/test.pak" 2>&1)" || die "the packaged program does not work: $out"
    [[ "$out" == *"entries=1 "* ]] || die "the packaged program does not read an archive: $out"
    out="$("${clean[@]}" timeout 60 "$1" --settings="$dir/settings.ini" --open="$dir/test.pak" --screenshot="$dir/shot.png" --quit 2>&1)" ||
        die "the packaged program does not start: $out"
    [ -s "$dir/shot.png" ] || die "the packaged program does not show its window: $out"
    cd "$SOURCE_DIR"
}

# finish_package FILE: from the temporary directory to dist/, with its checksum
finish_package() {
    local name
    name="$(basename "$1")"
    mkdir -p "$DIST_DIR"
    mv -f "$1" "$DIST_DIR/$name"
    (cd "$DIST_DIR" && sha256sum "$name" >"$name.sha256")
    echo "package: $DIST_DIR/$name ($(du -h --apparent-size "$DIST_DIR/$name" | cut -f1))"
}

do_package() {
    local out
    build_production
    make_work_dir
    install_production "$WORK_DIR/dragonunpacker"
    smoke_test "$WORK_DIR/dragonunpacker/bin/dragonunpacker"
    install -m 644 "$SOURCE_DIR/LICENSE" "$WORK_DIR/dragonunpacker/share/doc/dragonunpacker/LICENSE"
    out="$WORK_DIR/dragonunpacker-linux-$(uname -m).tar.gz"
    tar -C "$WORK_DIR" --sort=name --owner=0 --group=0 --numeric-owner --mtime="@$SOURCE_DATE_EPOCH" -cf - dragonunpacker | gzip -9n >"$out"
    finish_package "$out"
}

do_deb() {
    local version arch root doc depends size maintainer="Tiglate Pileser III <tiglate@users.noreply.github.com>"
    need_prog dpkg-deb
    need_prog dpkg-shlibdeps
    version="${DEB_VERSION:-$(project_version)-1}"
    [[ "$version" =~ ^[0-9][A-Za-z0-9.+~-]*$ ]] || die "not a valid Debian version: $version"
    arch="$(dpkg --print-architecture)"
    build_production
    make_work_dir
    root="$WORK_DIR/root"
    install_production "$root/usr"
    smoke_test "$root/usr/bin/dragonunpacker"

    doc="$root/usr/share/doc/dragonunpacker"
    gzip -9n "$root/usr/share/man/man1/dragonunpacker.1"
    printf 'dragonunpacker (%s) unstable; urgency=medium\n\n  * Release %s.\n\n -- %s  %s\n' "$version" "$(project_version)" \
        "$maintainer" "$(LC_ALL=C date -u -R -d "@$SOURCE_DATE_EPOCH")" | gzip -9n >"$doc/changelog.Debian.gz"

    # the libraries and their minimum versions, from the symbols that the binaries use
    mkdir -p "$WORK_DIR/shlibs/debian"
    printf 'Source: dragonunpacker\n\nPackage: dragonunpacker\nArchitecture: any\n' >"$WORK_DIR/shlibs/debian/control"
    depends="$(cd "$WORK_DIR/shlibs" && dpkg-shlibdeps -O -e"$root/usr/bin/dragonunpacker" \
        -e"$root/usr/lib/dragonunpacker/plugins/libdrv_default.d6d.so" 2>"$WORK_DIR/shlibs/log" | sed -n 's/^shlibs:Depends=//p')" ||
        { cat "$WORK_DIR/shlibs/log" >&2; die "dpkg-shlibdeps failed"; }
    [ -n "$depends" ] || die "dpkg-shlibdeps found no dependencies"

    find "$root" -type d -exec chmod 755 {} +
    find "$root" -type f -exec chmod 644 {} +
    chmod 755 "$root/usr/bin/dragonunpacker"
    size="$(du -k -s --apparent-size "$root" | cut -f1)"
    mkdir "$root/DEBIAN"
    (cd "$root" && find usr -type f -print0 | LC_ALL=C sort -z | xargs -0 md5sum) >"$root/DEBIAN/md5sums"
    cat >"$root/DEBIAN/control" <<EOT
Package: dragonunpacker
Version: $version
Architecture: $arch
Maintainer: $maintainer
Installed-Size: $size
Depends: $depends
Recommends: qt6-qpa-plugins, qt6-wayland, qt6-image-formats-plugins, qt6-translations-l10n, gstreamer1.0-plugins-good
Section: utils
Priority: optional
Homepage: https://github.com/tiglate/DragonUnpackerpp
Description: Browser and extractor of the resources of game archives
 Dragon UnPACKer++ opens the archives that games keep their resources in, shows
 them as folders and files, previews images, sounds, texts and 3D models, and
 extracts them, converted to common formats when wanted.
 .
 It is the C++ and Qt 6 port of Dragon UnPACKer by Alexandre Devilliers.
EOT
    chmod 644 "$root/DEBIAN/control" "$root/DEBIAN/md5sums"
    run_quiet dpkg-deb --root-owner-group -Zxz -z9 --build "$root" "$WORK_DIR/dragonunpacker_${version}_$arch.deb"
    finish_package "$WORK_DIR/dragonunpacker_${version}_$arch.deb"
}

# puts the path of the runtime in APPIMAGE_RUNTIME
find_runtime() {
    if [ -n "$APPIMAGE_RUNTIME" ]; then
        [ "$(head -c 11 "$APPIMAGE_RUNTIME" 2>/dev/null | od -An -tx1 -j8 | tr -d ' \n')" = "414902" ] ||
            die "not an AppImage type 2 runtime: $APPIMAGE_RUNTIME"
        return
    fi
    APPIMAGE_RUNTIME="${XDG_CACHE_HOME:-$HOME/.cache}/dragonunpacker/appimage-runtime-x86_64-${RUNTIME_SHA256:0:12}"
    if [ ! -f "$APPIMAGE_RUNTIME" ]; then
        [ "$DOWNLOAD_RUNTIME" -eq 1 ] ||
            die "the AppImage runtime is missing: use --download-runtime to download the pinned release, or --runtime FILE"
        need_prog curl
        mkdir -p "$(dirname "$APPIMAGE_RUNTIME")"
        curl -fsSL --retry 3 -o "$APPIMAGE_RUNTIME.download" "$RUNTIME_URL" || die "cannot download $RUNTIME_URL"
        if ! echo "$RUNTIME_SHA256  $APPIMAGE_RUNTIME.download" | sha256sum --check --status; then
            rm -f "$APPIMAGE_RUNTIME.download"
            die "the downloaded AppImage runtime has a wrong checksum"
        fi
        mv "$APPIMAGE_RUNTIME.download" "$APPIMAGE_RUNTIME"
    fi
    echo "$RUNTIME_SHA256  $APPIMAGE_RUNTIME" | sha256sum --check --status || die "wrong checksum, delete it: $APPIMAGE_RUNTIME"
}

do_appimage() {
    local root out
    [ "$(uname -m)" = "x86_64" ] || die "the AppImage is made for x86_64 on x86_64"
    need_prog mksquashfs
    need_prog objdump
    need_prog python3
    find_runtime
    build_production
    make_work_dir
    root="$WORK_DIR/AppDir"
    install_production "$root/usr"
    install -m 644 "$SOURCE_DIR/LICENSE" "$root/usr/share/doc/dragonunpacker/LICENSE"
    python3 -I "$PACKAGING_DIR/bundle_qt.py" "$root"
    # no script: the executable finds its libraries and plugins from its own path
    ln -s usr/bin/dragonunpacker "$root/AppRun"
    cp "$root/usr/share/applications/dragonunpacker.desktop" "$root/dragonunpacker.desktop"
    cp "$root/usr/share/icons/hicolor/256x256/apps/dragonunpacker.png" "$root/dragonunpacker.png"
    ln -s dragonunpacker.png "$root/.DirIcon"

    out="$WORK_DIR/DragonUnPACKerpp-$(project_version)-x86_64.AppImage"
    # the dates are given by the options: mksquashfs refuses them together with SOURCE_DATE_EPOCH
    run_quiet env -u SOURCE_DATE_EPOCH mksquashfs "$root" "$WORK_DIR/image.squashfs" -root-owned -noappend -no-progress -comp zstd -Xcompression-level 22 -b 1M \
        -all-time "$SOURCE_DATE_EPOCH" -mkfs-time "$SOURCE_DATE_EPOCH"
    cat "$APPIMAGE_RUNTIME" "$WORK_DIR/image.squashfs" >"$out"
    chmod 755 "$out"
    smoke_test "$out"
    finish_package "$out"
}

ACTION="${1:-}"
[ -n "$ACTION" ] || { usage; exit 1; }
shift

case "$ACTION" in
    -h|--help|help) usage; exit 0 ;;
esac

TARGET=""
if { [ "$ACTION" = "build" ] || [ "$ACTION" = "rebuild" ]; } && [ $# -gt 0 ] && [[ "${1:-}" != -* ]]; then
    TARGET="$1"
    shift
fi

POSITIONAL=()
PASS=()
while [ $# -gt 0 ]; do
    case "$1" in
        --)
            shift
            PASS=("$@")
            break
            ;;
        -p|--prefix)
            [ $# -ge 2 ] || die "$1 requires an argument"
            INSTALL_PREFIX="$(cd "$(dirname "$2")" 2>/dev/null && pwd)/$(basename "$2")" || INSTALL_PREFIX="$2"
            shift 2
            ;;
        -j|--jobs)
            [ $# -ge 2 ] || die "$1 requires an argument"
            JOBS="$2"
            shift 2
            ;;
        -B|--rebuild-all) REBUILD=1; shift ;;
        --deb-version)
            [ $# -ge 2 ] || die "$1 requires an argument"
            DEB_VERSION="$2"
            shift 2
            ;;
        --runtime)
            [ $# -ge 2 ] || die "$1 requires an argument"
            APPIMAGE_RUNTIME="$2"
            shift 2
            ;;
        --download-runtime) DOWNLOAD_RUNTIME=1; shift ;;
        -v|--verbose) VERBOSE=1; shift ;;
        -h|--help) usage; exit 0 ;;
        -*)
            # for "run", anything that looks like an option belongs to the application
            if [ "$ACTION" = "run" ]; then
                PASS+=("$1")
                shift
            else
                die "unknown option: $1"
            fi
            ;;
        *) POSITIONAL+=("$1"); shift ;;
    esac
done

case "$ACTION" in
    configure)   do_configure ;;
    build)       do_build "$TARGET" ;;
    rebuild)     REBUILD=1; do_build "$TARGET" ;;
    run)         do_run "${POSITIONAL[@]+"${POSITIONAL[@]}"}" "${PASS[@]+"${PASS[@]}"}" ;;
    test)        do_test ;;
    test-driver) do_test_driver ;;
    test-ui)     do_test_ui ;;
    e2e)         do_e2e "${POSITIONAL[@]+"${POSITIONAL[@]}"}" ;;
    sweep)       do_sweep "${POSITIONAL[@]+"${POSITIONAL[@]}"}" ;;
    bench)       do_bench "${POSITIONAL[@]+"${POSITIONAL[@]}"}" ;;
    list)        do_list "${POSITIONAL[@]+"${POSITIONAL[@]}"}" ;;
    extract)     do_extract "${POSITIONAL[@]+"${POSITIONAL[@]}"}" ;;
    clean)       do_clean ;;
    purge)       do_purge ;;
    declutter)   do_declutter ;;
    install)     do_install ;;
    package)     do_package ;;
    deb)         do_deb ;;
    appimage)    do_appimage ;;
    *)           die "unknown action: $ACTION (see ./make.sh --help)" ;;
esac
