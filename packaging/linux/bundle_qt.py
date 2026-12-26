#!/usr/bin/env python3
# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at http://mozilla.org/MPL/2.0/.
"""Makes the installation in an AppDir self-contained: bundle_qt.py APPDIR (used by "make.sh appimage").

Copies Qt's plugins and translations, and every library that the program and those plugins need and that is not part of any
Linux desktop, to usr/lib/dragonunpacker. The executable finds them with its DT_RPATH (see app/src/CMakeLists.txt), Qt finds
its plugins with usr/bin/qt.conf. The licenses of the copied files go to usr/share/doc/dragonunpacker/third-party.
"""
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

# Taken from the system and never copied: the C and C++ runtimes, the graphics drivers' side of OpenGL and Wayland, X11, fonts
# (https://github.com/AppImage/AppImages/blob/master/excludelist), and GStreamer with GLib. GStreamer loads the codecs of the
# system, which are built for the system's own GStreamer and GLib: older copies in the package would break them.
SYSTEM = re.compile(
    r"^(ld-linux.*|lib(c|m|dl|rt|pthread|resolv|util|nsl|anl|mvec|BrokenLocale|thread_db|stdc\+\+|gcc_s"
    r"|GL|EGL|GLX|GLdispatch|OpenGL|GLESv2|drm|gbm|wayland-(client|cursor|egl)|vulkan"
    r"|X11|X11-xcb|xcb|xcb-dri[23]|ICE|SM|fontconfig|freetype|harfbuzz|fribidi|expat|asound|jack|pipewire-0\.3|uuid|z|com_err"
    r"|glib-2\.0|gobject-2\.0|gio-2\.0|gmodule-2\.0|gthread-2\.0|gst[a-z]+-1\.0|p11-kit))\.so(\..*)?$")

# FFmpeg's Qt plugin is left out: the distributions build FFmpeg with GPL parts. The GTK one would need the whole of GTK.
PLUGINS = [
    "platforms/libqxcb.so", "platforms/libqwayland-generic.so", "platforms/libqwayland-egl.so", "platforms/libqoffscreen.so",
    "platforms/libqwayland.so",  # the only one since Qt 6.10
    "platformthemes/libqxdgdesktopportal.so", "platforminputcontexts/*.so", "xcbglintegrations/*.so",
    "wayland-shell-integration/*.so", "wayland-decoration-client/*.so", "wayland-graphics-integration-client/libqt-plugin-wayland-egl.so",
    "iconengines/libqsvgicon.so", "imageformats/*.so", "multimedia/libgstreamermediaplugin.so",
]
REQUIRED_PLUGINS = ["platforms/libqxcb.so", "platforms/libqoffscreen.so", "iconengines/libqsvgicon.so", "imageformats/libqjpeg.so",
                    "multimedia/libgstreamermediaplugin.so"]


def run(*command: str) -> str:
    return subprocess.run(command, check=True, capture_output=True, text=True, env={**os.environ, "LC_ALL": "C"}).stdout


def dynamic(path: Path) -> tuple[list[str], bool]:
    """The libraries that a file needs, and whether it has a RUNPATH or RPATH."""
    fields = [line.split() for line in run("objdump", "-p", str(path)).splitlines()]
    return [f[1] for f in fields if len(f) == 2 and f[0] == "NEEDED"], any(f and f[0] in ("RUNPATH", "RPATH") for f in fields)


def qt_path(name: str) -> Path:
    for tool in ("qmake6", "qtpaths6"):
        if shutil.which(tool):
            return Path(run(tool, "-query", name).strip())
    sys.exit("bundle_qt.py: qmake6 or qtpaths6 not found")


def copy_licenses(sources: list[Path], destination: Path) -> None:
    if not shutil.which("dpkg-query"):
        sys.exit("bundle_qt.py: dpkg-query not found: the licenses of the bundled libraries are collected from Debian packages")
    # a file can be registered with or without /usr, by its name or by the one of the link to it; one query for all: each is slow
    names = {source: {str(p).removeprefix("/usr") for p in (source, source.resolve())} for source in sources}
    queries = [prefix + name for group in names.values() for name in group for prefix in ("", "/usr")]
    found = subprocess.run(["dpkg-query", "-S", *queries], capture_output=True, text=True, env={**os.environ, "LC_ALL": "C"}).stdout
    owners = {}
    for owner, path in re.findall(r"^([^\s:,]+)[^/]*: (/.*)$", found, re.MULTILINE):
        owners[path.removeprefix("/usr")] = owner
    packages = set()
    for source, group in names.items():
        owner = next((owners[name] for name in sorted(group) if name in owners), None)
        if owner is None:
            sys.exit(f"bundle_qt.py: no package owns {source}: its license is unknown")
        packages.add(owner)
    destination.mkdir(parents=True, exist_ok=True)
    for package in sorted(packages):
        shutil.copyfile(f"/usr/share/doc/{package}/copyright", destination / f"{package}.txt")


def main() -> None:
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    usr = Path(sys.argv[1]) / "usr"
    libraries = usr / "lib" / "dragonunpacker"
    executable = usr / "bin" / "dragonunpacker"
    qt_plugins = qt_path("QT_INSTALL_PLUGINS")
    copied: list[Path] = []

    for plugin in REQUIRED_PLUGINS:
        if not (qt_plugins / plugin).exists():
            sys.exit(f"bundle_qt.py: Qt plugin not installed: {qt_plugins / plugin}")
    plugins = sorted({path for pattern in PLUGINS for path in qt_plugins.glob(pattern)})
    for source in plugins:
        target = libraries / "qt" / "plugins" / source.relative_to(qt_plugins)
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy(source, target)
        copied.append(source)

    # where the loader of this machine finds each library
    roots = [executable, *(libraries / "plugins").glob("*.so"), *plugins]
    location: dict[str, Path] = {}
    for root in roots:
        for name, path in re.findall(r"^\s*(\S+) => (/\S+)", run("ldd", str(root)), re.MULTILINE):
            location.setdefault(name, Path(path))

    system = set()
    queue, seen = list(roots), set()
    while queue:
        for name in dynamic(queue.pop())[0]:
            if name in seen:
                continue
            seen.add(name)
            if SYSTEM.match(name):
                system.add(name)
                continue
            if name not in location:
                sys.exit(f"bundle_qt.py: library not found: {name}")
            shutil.copy(location[name], libraries / name)
            (libraries / name).chmod(0o644)
            copied.append(location[name])
            queue.append(location[name])

    # a RUNPATH of the distribution would make the loader ignore the DT_RPATH of the executable
    for path in [*libraries.glob("*.so*"), *(libraries / "qt").rglob("*.so")]:
        if dynamic(path)[1]:
            script = libraries / "rpath.cmake"
            script.write_text(f'file(RPATH_REMOVE FILE "{path}")\n')
            run("cmake", "-P", str(script))
            script.unlink()
            if dynamic(path)[1]:
                sys.exit(f"bundle_qt.py: cannot remove the RUNPATH of {path}")

    translations = sorted(qt_path("QT_INSTALL_TRANSLATIONS").glob("qtbase_*.qm"))
    if not translations:
        print("bundle_qt.py: note: Qt's translations are not installed (qt6-translations-l10n): the standard buttons stay in English", file=sys.stderr)
    (libraries / "qt" / "translations").mkdir(parents=True, exist_ok=True)
    for source in translations:
        shutil.copy(source, libraries / "qt" / "translations")
        copied.append(source)
    (usr / "bin" / "qt.conf").write_text(
        "[Paths]\nPrefix = ../lib/dragonunpacker/qt\nPlugins = plugins\nTranslations = translations\n")

    copy_licenses(copied, usr / "share" / "doc" / "dragonunpacker" / "third-party")
    print(f"bundled {len(copied)} files; from the system: {' '.join(sorted(system))}")


if __name__ == "__main__":
    main()
