# Development guide

How to build, test and change Dragon UnPACKer++. The [README](../README.md) is for the users; [`CLAUDE.md`](../CLAUDE.md) has the architecture in more detail.

## Building

Dragon UnPACKer++ has two parts: the **driver**, a shared library written in C++20, and the **interface**, written in C++20 with Qt 6. `make.sh` builds both on Linux and `make.ps1` on Windows.

### Prerequisites (Linux x86-64)

| Needed for | Debian / Ubuntu packages |
|---|---|
| The driver | `cmake`, `ninja-build`, `g++` (C++20), `zlib1g-dev` |
| The interface | `cmake`, `ninja-build`, `g++` (C++20), `qt6-base-dev`, `qt6-multimedia-dev`, `qt6-svg-dev`, `qt6-tools-dev`, `libspdlog-dev`, `libmsgsl-dev`, `zlib1g-dev` |
| The tests | `python3`, `gcc`, `lzop` (and Pillow for the image checks) |

```sh
./make.sh configure      # checks that the tools are installed
./make.sh build          # driver, then interface
./make.sh run            # build and start the application
./make.sh run -- --open=/path/to/pak0.pak
```

`./make.sh --help` lists every action. The most useful ones:

| Command | What it does |
|---|---|
| `./make.sh build [driver\|ui\|cli]` | Compile one part only |
| `./make.sh test` | Driver tests (fixtures, fuzzing, decoders against reference implementations) and interface tests |
| `./make.sh e2e FILE...` | Extract real archives with the application and compare the MD5 of every file with the driver listing |
| `./make.sh list FILE` / `extract FILE DIR` | Use the driver without the interface |
| `./make.sh install -p /opt/dragonunpacker` | Install the application, the driver, the desktop file and the icons |
| `./make.sh deb` | Make a Debian package under `dist/` |
| `./make.sh appimage --download-runtime` | Make an AppImage under `dist/` (the option is needed only the first time) |
| `./make.sh package` | Make a `tar.gz` under `dist/` |

A plain `make` works too: it is a thin proxy to `make.sh` (extra arguments through `ARGS=`).

### Linux packages

`deb`, `appimage` and `package` use a production build of their own (`build/production/`): `-O3`, link time optimization, hardening, no symbols. Each package is started and must open an archive before it is written to `dist/`, next to its SHA-256.

- The **Debian package** uses the libraries of the distribution, so it is for the release it was built on (built on Ubuntu 24.04, it installs on Ubuntu 24.04 and its derivatives): `sudo apt install ./dist/dragonunpacker_6.0.0-1_amd64.deb`. It needs `dpkg-dev`.
- The **AppImage** brings Qt and the other libraries, for x86-64 distributions with a glibc at least as new as the one it was built with. The sounds and videos are played by the GStreamer of the system; without it everything else works. It needs `squashfs-tools`, `binutils`, `python3`, `curl`, `qt6-wayland` and `qt6-image-formats-plugins`.

`ccache` and `mold` make the builds faster when they are installed.

### Building on Windows (MSVC)

`make.ps1` is the Windows counterpart of `make.sh`: same actions, same layout (`build/` for the driver, `app/build/` for the interface), with the Microsoft C++ compiler. It loads the Visual Studio environment by itself, so it can be started from a plain PowerShell.

| Needed for | What |
|---|---|
| The compiler, CMake, Ninja | Visual Studio 2022 or later with the "Desktop development with C++" workload (CMake and Ninja come with it) |
| The interface | Qt 6.4 or later for MSVC 64 bits with the Multimedia module, for example `python -m pip install aqtinstall` then `python -m aqt install-qt windows desktop 6.8.3 win64_msvc2022_64 -m qtmultimedia -O C:\Qt` |
| The libraries | [vcpkg](https://github.com/microsoft/vcpkg) with `vcpkg install zlib:x64-windows spdlog:x64-windows ms-gsl:x64-windows` |
| The tests | Python 3 on PATH (`pip install texture2ddecoder pillow` enables the texture decoder checks; the LZO check is skipped without `lzop`) |
| The installer | [WiX Toolset](https://wixtoolset.org/) 4 or later: `dotnet tool install --global wix --version 6.0.2` (WiX 7 asks you to accept the Open Source Maintenance Fee EULA first, version 6 does not) |

Qt is found in `QT_ROOT` (or `QTDIR`, `Qt6_DIR`), then under `C:\Qt` and `C:\dev\Qt`; vcpkg in `VCPKG_ROOT`, then `C:\dev\vcpkg` and `C:\vcpkg`.

```powershell
.\make.ps1 configure      # shows what was found and what is missing
.\make.ps1 build          # driver (build\plugins\drv_default.d6d), then interface
.\make.ps1 run -- --open=C:\games\Quake\id1\pak0.pak
.\make.ps1 test           # driver tests, then interface tests
.\make.ps1 install -p C:\DragonUnpacker   # dragonunpacker.exe, Qt DLLs, plugins\drv_default.d6d, C++ runtime
.\make.ps1 package        # dist\dragonunpacker-windows-x64.zip
.\make.ps1 msi            # dist\dragonunpacker-6.0.0-x64.msi (WiX; install folder and license pages)
```

`.\make.ps1 -h` lists every action (`build [all|driver|ui|cli]`, `rebuild`, `test-driver`, `test-ui`, `e2e`, `sweep`, `bench`, `list`, `extract`, `clean`, `purge`, `declutter`...); they behave as the ones of `make.sh`. If PowerShell refuses to run the script, start it with `powershell -ExecutionPolicy Bypass -File .\make.ps1 ...`. The installation needs no Visual C++ Redistributable (the runtime DLLs are copied next to the program). The MSI installs for all users under `C:\Program Files\Dragon UnPACKer++` and adds a Start menu shortcut; the WiX source is `installer/dragonunpacker.wxs`.

On a machine that is busy (antivirus scanning freshly built programs), the first launches of the offscreen UI smoke tests can take a minute and hit the 60 s timeout of ctest: run them again.

## Making a release

1. Set the version in `project(... VERSION ...)` of `app/CMakeLists.txt`: the packages take it from there.
2. Write what is new in `docs/releases/v<version>.md`, for the users: it becomes the text of the release.
3. When that is in `master`, push the tag: `git tag v6.0.0 && git push origin v6.0.0`.

`.github/workflows/release.yml` then builds and tests everything on Linux and Windows and publishes the release with the `.deb`, the `.AppImage`, the `.msi` and their checksums. It stops without publishing if a test fails, a package is missing or the tag is not the version of the project.

## How it works

```
 ┌──────────────────────────┐        plain C ABI ("DUDI 7")        ┌───────────────────────────┐
 │ app/   Qt 6 interface    │  dlopen  ─────────────────────────▶  │ driver/   format driver   │
 │ models, previews, jobs,  │  ◀─────  fixed width integers,       │ C++20, one file per format│
 │ HyperRipper, themes      │          UTF-8 strings, status codes │ format, no UI at all      │
 └──────────────────────────┘                                      └───────────────────────────┘
```

The interface knows nothing about file formats. Formats live in driver libraries (`*.d6d`, `.so` on Linux) loaded at run time through a small C interface: open an archive, count the entries, read an entry's name, offset and size, extract an entry into a callback. There are no C++ types, exceptions or callbacks with hidden state across the boundary, so a driver can be written in any language that can export C functions. The contract is documented in [`driver/contract/dudi7.h`](../driver/contract/dudi7.h) and [`DUDI7.md`](../driver/contract/DUDI7.md) (the rules and the order of the calls).

Adding a format is one C++ file: subclass `Archive`, implement `Check` (is this my format?) and `Parse` (fill the entry list), register it in `FormatList.inc`, and add a fixture to the tests. The checklist and the pitfalls are in [`CLAUDE.md`](../CLAUDE.md).

## Repository layout

| Folder | Content |
|---|---|
| `app/` | The Qt 6 interface (C++20, CMake). `src/Dudi7` wraps the C ABI, `src/Core` has no Qt (extraction, index, previews' decoders), `src/Ui` is the interface |
| `driver/cpp/` | The default driver: one file per format (`src/formats`) plus decoders (`src/codecs`: LZMA, LZO, LZ4, LZX, crunch, ETC, ASTC, Vorbis repacking) |
| `driver/contract/` | The DUDI 7 contract (C header and the rules, `DUDI7.md`) |
| `driver/tools/` | The `dudi7cli` command line tool used by the tests |
| `driver/tests/` | C harness, fixture generator for every format, fuzzer, and independent Python readers used to verify real files |
| `driver/data/` | Data that the driver is built from (the names of the Westwood MIX files) |
| `docs/` | Migration notes, the interface design document, the formats of the files of Dragon UnPACKer (`docs/formats`), the manual (LaTeX) |

## Tests

`./make.sh test` needs no game files. The driver is driven from C (to prove the ABI is plain) against synthetic fixtures of every format, mutated by a fuzzer (thousands of runs; any generic error is a bug), and its decoders are compared with the reference implementations (liblzma, lzop, `texture2ddecoder`). The interface has unit tests plus smoke tests that start the real application offscreen. Archives from real games were used to check the formats listed in `docs/MIGRATION.md`; `./make.sh e2e` and `driver/tests/run_real.sh` repeat those checks on your own files.

## Formats by family

The extensions are registered in each `driver/cpp/src/formats/*.cpp` (one file per format, listed in `driver/cpp/src/FormatList.inc`).

| Family | Formats |
|---|---|
| id Software and Build engine | Quake PAK, Quake / Half-Life WAD2 and WAD3, Doom WAD, Duke Nukem 3D / Shadow Warrior GRP and ART, Blood RFF, Sin SIN, Descent HOG, Dark Forces and Indiana Jones 3D GOB |
| Modern engines | Unity (asset bundles, `.assets`, level files), Unreal Engine 4 PAK, Godot PCK, Chromium PAK, GameMaker `data.win` / `game.unx`, XNA `.xnb`, FMOD `.fsb` and `.bank`, XACT `.xwb`, Ubisoft BigFile |
| General archives | ZIP and its relatives (PK3, PK4, KPF, JAR, APK, LOVE), RNC-compressed files, Ogg Vorbis audio and Ogg Theora video |
| Strategy | Age of Empires 2 DRS, Age of Mythology and Age of Empires 3 BAR, Total Annihilation HPI, Command & Conquer Generals BIG, Empires SSA, Spellforce PAK, Battleforge PAK, Black & White 2 STUFF, Heroes of Might and Magic 3 SND, Ascendancy COB, Civilization FPK, Dungeon Keeper 2, Evil Islands RES, Lemmings Revolution BOX |
| Action and adventure | Silver level packages (`.pak`, background and occlusion PNGs, navigation OBJ, camera data, and raw sections), Silver movies and artwork (`.smg`, indexed frames, and `.raw` / `.alt`, indexed bitmaps), Silver dialogue (`.eng`), Silver sprites (`.spr`, transparent PNG frames and animation tables), Silver character models (`.chr`, textured glTF preview and export, PNG textures, and OBJ geometry), animation tracks (`.anm`, `.an2`, CSV keyframes), global character templates (`.gbl`, reference positions), ASCII and compiled shapes (`.as`, `.s3d`, OBJ preview and export), 3D Studio projects (`.prj`, mesh and keyframe export), and compiled scripts (`.sct`, bytecode disassembly, data and animation tables, and raw sections), Requiem: Avenging Angel textures (`.art` + `.dat`), levels (`.jam`, their geometry previewed textured), animations and models (`.mdl`, previewed textured and animated), Abuse SPE / LVL and Drake Paint DPA, Monkey Island 3 BUN, Monkey Island Special Edition, Dreamfall PAK, GTA3 and Vice City, Hitman PRM, Oblivion BSA, Dragon Age ERF, F.E.A.R. LTAR, Postal SAK, BloodRayne POD, Terminal Velocity POD, Nocturne POD, Freespace VP, Starsiege VOL, Mortyr HAL, Giants GZP, Prototype RCF, LithTech REZ, Painkiller PAK, Tony Hawk PKR, Operation Flashpoint PBO, MDK SNI, The Movies PAK, Fable BIG, LucasArts LFD, and many more |
| Descent 3 files inside a HOG | The interface previews and converts the files of Descent 3 (`d3.hog`): `.ogf` images and `.oaf` animations (PNG, with every frame of an animation on one sheet), `.fnt` bitmap fonts (PNG sheet of the glyphs) and `.oof` models (textured 3D viewer with the animation tracks on a slider and the glows and billboards, converted to Wavefront OBJ with one object per subobject), written from the format specification of the Descent 3 repository |
| Console ROMs | Nintendo NES (`.nes`), Super Nintendo / Super Famicom (`.sfc`, `.smc`), Sega Mega Drive / Genesis (`.bin`, `.md`, `.gen`, `.smd`): the ROM parts and an info text (NES graphics also as tile sheets, the other ROMs are not drawn raw because most keep their art compressed); Nemesis and Kosinski compressed data of Mega Drive ROMs and the Nintendo LZ graphics of Super Nintendo ROMs (Super Mario World, Zelda 3, Super Metroid) and the LZSS of Final Fantasy VI are found and unpacked, the BRR samples of Super Nintendo ROMs and the sampled sound (drums, voices) of Mega Drive ROMs are extracted as WAV; the palettes found in a ROM are listed as `.pal` files and the tile sheets, in grays, take their colors from one of them (entry menu, "Use as palette for previews") |

See the [Silver](formats/SILVER_AUDIT.md) and [SiN Gold](formats/SIN_GOLD_AUDIT.md) asset audits for what is left in those games, and [Unity coverage](UNITY_COVERAGE.md).
