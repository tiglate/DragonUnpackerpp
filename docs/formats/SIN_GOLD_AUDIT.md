# SiN Gold asset audit

The corpus is the locally installed SiN Gold distribution. The inventory
and probe run on the user's files without writing into the installation.
The resulting JSON Lines ledger is intended for a local scratch directory.
It contains asset names, sizes and decoder metadata, but no asset payloads.

## Run the audit

Inventory only (Python 3.9 or later):

```sh
python3 tools/audit_sin.py "/path/to/Sin Gold" /tmp/sin-inventory.jsonl
```

Include the application-level decoder probe after building the driver and
configuring the app with tests:

```sh
./make.sh build driver
cmake --build app/build --target sin_asset_probe
python3 tools/audit_sin.py "/path/to/Sin Gold" /tmp/sin-coverage.jsonl \
    --probe app/build/tests/sin_asset_probe \
    --plugin build/plugins/libdrv_default.d6d.so
```

For Windows, use the corresponding configured build directories and the
`.exe` probe executable and `drv_default.d6d` plugin.

The independent inventory recognizes SPAK and ZIP signatures, including
ZIP-based documents and installer metadata. It validates the directory
extent, reads a bounded member header, and keeps each file and directory
entry by its physical container, ordinal and name. Nested recognized
containers are enumerated up to eight levels and 64 MiB per nested
container. Nested-member entries remain unverified if the app probe has
no independent physical path to open.

The optional C++ probe opens the physical archives with the app's driver
and requests each preview through the same asynchronous PreviewWorker
used by the GUI. The independent inventory matches driver records by name,
size and occurrence ordinal. For loose files it tests the core preview
and whether the standalone driver route opens. It decodes delegated image
files with Qt, just as the Viewer does. It does not decode or play audio
or video, execute plugins or scripts, or infer full semantic coverage from
the presence of a rendered preview.

## Ledger statuses

- `complete` means an empty entry, independently matched archive directory,
  or a decoded single-image pixel buffer with a verified standalone route
  when appropriate. This does not count interpretation of a containing
  archive's members.
- `partial` means a useful preview, report, or media route exists and
  further semantic or backend verification is needed.
- `dependency-missing` means the model or palette preview reported that
  a companion resource is needed.
- `unsupported` means only a hexadecimal preview, no preview, or a Qt
  image decoder rejection was observed.
- `corrupt` means an independently checked physical member extent falls
  outside its container. `error` records an operation failure.
- `unverified` means inventory only, or a member remains unmatched to a
  driver preview.

The summary printed to standard error gives these statuses by extension.
The ledger includes the probe's detected format and confidence,
preview message, measured dimensions or geometry extent where applicable,
decoder output categories, and evidence of driver routing. These are
separate from the independent signature classification.

## Initial inventory findings

The December 2026 local installation contained 19,593 records: 2,615
physical files, 16,920 SPAK members, and 58 ZIP members (including DOCX
and GOG hash database containers). All four SPAK directories and all
14 ZIP directories agreed with the driver.

The inventory identified 4,703 SWL entries including 37 loose SDK textures.
It found 126 RBSP maps including two loose SDK maps and nine SDK ZIP
members. The numbered and lettered locale menu files are textual.
The game also contains legacy text with high-bit characters and DOS
control characters. The four files ending in SAV are menu script
backups, based on their contents and locale paths.

The initial preview pass before SWL support and improved model resolution
recorded 1,811 complete, 12,647 partial, 4,820 unsupported, and 315
missing-dependency entries. The unsupported total includes all 4,703
SWL files. The missing-dependency total includes 273 SAM clips and 42
SBM meshes. All 126 BSP, 76 PTH, 93 PAL and 55 SPR resources produced
decoded previews or reports. This count describes the baseline, so
rerun the tool against the current build to measure progress.

The WAV corpus has 2,277 PCM and 3,461 IMA ADPCM RIFF files, plus one
AIFF file stored under a WAV extension. Some RIFF files contain unusual
trailing data after their declared sound chunks. Actual media decoding
needs a separate backend audit.

The file named `vssver.scc` in a locale folder is Visual SourceSafe
working-folder metadata. The 64-byte sample begins with the expected
binary signature and resembles the format's project and per-file
records. Microsoft documents its role in [the Fast Get
operation](https://jeffpar.github.io/kbarchive/kb/221/Q221576/).
Its full binary field semantics remain unverified.

## Current coverage

Run of 25 December 2026 over the same 19,593 records:

| Status | Baseline before SWL | Now |
| --- | ---: | ---: |
| complete | 1,811 | 2,239 |
| partial | 12,647 | 17,331 |
| dependency-missing | 315 | 19 |
| unsupported | 4,820 | 4 |

`partial` includes SiN models, maps, sounds and scripts that have a preview
or a report; the probe does not verify their complete meaning.

- The 19 dependency-missing entries are 17 SAM clips and 2 SBM meshes with no
  unambiguous partner in the game. They show a report of their contents.
- The 4 unsupported files are two PDF manuals, `vssver.scc` and the GOG
  `.hashdb` file. They can only be seen as hexadecimal.
- The 29 Windows binaries open as `PEMODULE`: `module.json` (sections, imports,
  exports, resources), the sections, and the embedded resources. Bitmaps, icons
  and cursors get the file headers they need. No code is run or disassembled.
- All 126 maps give a textured scene. Two lack textures that the resolver
  did not find: `2015dm6` (34 of 35 found) and `hbdm4` (9 of 14).
- Sounds: all 5,739 WAV files are structurally whole. ffmpeg decoded 3,478 of
  them (every IMA ADPCM file, the AIFF one and samples of each PCM format).
  In 85 IMA files it drops the truncated last block. The other PCM files were
  checked only structurally.

## Export to Blender

"Extract selected / all, models as glTF" (`--extract-all=DIR --convert-models`)
writes the SiN models and maps and the Descent 3 models as self-contained
glTF 2.0 in place of the original files. Images and files that cannot be
converted are written as they are. "Images as PNG" is a separate option.

Checked with the Khronos glTF validator and with imports in Blender 4.2.0
(`bpy`), comparing triangles, materials, shape keys, the presence of animation
and the minimum number of objects with the source glTF:

| Source | Validated | Imported in Blender |
| --- | --- | --- |
| SiN maps and models (`ctf/pak0.sin`) | 39 files, no error or warning | 12 |
| Descent 3 OOF (`d3.hog`) | 850 files, no error or warning | 12 |
| Requiem level | 1 file, no error or warning | 1 |
| Silver character | 1 glTF file, no error or warning | 1 glTF, 1 OBJ |

The positions, UV values and pixels were not compared after the import. The
Unity meshes (OBJ) and the maps and models of the other SiN archives were not
imported in Blender.

## Still open

- DM2: the six demos are decoded completely (player, entities, events), see
  [`SIN_DM2.md`](SIN_DM2.md); a few fields have no known meaning, and the
  temporary effects are written as a number, a position and raw bytes.
- PDF documents, `vssver.scc` and hash databases are not decoded.

## Checked later

- Attachment points are exported as animated nodes and the models have the size of the game: [`SIN_MODELS.md`](SIN_MODELS.md).
- `tools/audit_sin.py` looks for the files that the definitions, scripts and menus of the archives name. It does
  not find 106 of the 19,487, in 68 files: 50 are `dialog/*.scr` files, that the scripts of the release still mention.
- All the frames of the 505 GIF files are decoded (6 are animated; the preview plays them).
