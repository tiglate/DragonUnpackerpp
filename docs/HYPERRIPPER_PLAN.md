# HyperRipper recovery plan

## Goal

Recover usable game assets from raw blobs, recognized archives, and decoded streams. Report where each result came from and why a scan produced no matches.

## Implementation

1. Establish a baseline using existing driver fixtures plus generated blobs with known asset bytes. Include a compressed archive entry, an embedded container, a compressed stream, a file with no supported signatures, and a misleading ZIP header before a real asset.
2. Use the archive driver for recognized files and for validated embedded containers. Expose driver entries through the normal preview and extraction interface. Scan decoded entries for additional assets and keep their source paths. Preserve the raw scanner for callers that need physical byte offsets and for ranges written to HRF.
3. Validate ZIP directory ownership before accepting a range. Allow scanning inside matches. Apply the size cutoff to weak heuristics, with an optional explicit minimum for all formats. Add structurally checked game formats where the source bytes or driver can establish a useful extent.
4. Add an opt-in deep scan for framed compression and weaker candidates. Bound decoded bytes, individual inputs, the number of attempts, and nesting. Surface driver failures, work skipped due to limits, and signature rejections in the dialog and CLI.
5. Verify the exact bytes extracted from each fixture, exercise the CLI and GUI entry points, and run the app test suite. Track recovery rate and false positives against known assets when representative game files are available.

## Scan limits

Decoded scanning allows three nested levels, up to 64 MiB per item and 256 MiB of decoded output per run. Opening embedded archives has its own 256 MiB staging budget. The search reports skipped work when it reaches its scanning limits. Driver-listed entries remain available for extraction even when they exceed the recursive scan limit. The embedded ZIP finder validates classic single-volume ZIP directory records. The archive driver also handles supported top-level ZIP64 archives.

## Verification

The app tests compare recovered bytes against known assets in deflated ZIP entries and nested gzip/zlib streams. They also cover embedded FSB5 and UnityFS archives, ZIP ownership, KTX extents, and TGA candidates. The CLI and GUI extraction test uses a generated PNG so it can compare the exported file byte for byte. On the generated SNES BRR fixture, the archive driver exposes both samples as WAV with two other ROM entries. A raw scan returns zero results on that fixture.

### Steam library spot check

Scans and extraction ran on temporary copies. Each raw result below is a container match.

| Game and file | Raw results | Archive-aware results | Verification |
| --- | ---: | ---: | --- |
| Blasphemous 2 · `decorationcherubs_assets_all.bundle` | 1 | 189 | All exports matched driver hashes. ImageMagick decoded a TGA. |
| Shovel Knight · `showdown_effects.fsb` | 1 | 25 | All exports matched driver hashes. FFmpeg decoded an MP3. |
| Unsighted · `ui.bank` | 1 | 24 | 23 audio entries matched driver hashes. The embedded FSB matched its original byte range. FFmpeg decoded an Ogg export. |
| STAR WARS Dark Forces Remaster · `sprites.gob` | 0 | 123 | All exports matched the byte ranges read independently from the GOB directory. |
| STAR WARS Dark Forces Remaster · `DarkEX.kpf` | 1 | 1,063 | All exports matched Python's ZIP reader. |
| Silver · `e_onship.pak` | 0 | 15 | All exports matched driver hashes. ImageMagick decoded a PNG. |
| Shovel Knight · `flying_machine_objects_v2.pak` | 0 | 0 | No archive driver recognized the file. |

Deep scan added zero results on this sample. The run exposed duplicate listings for uppercase image extensions and for samples the FMOD driver had already opened from an embedded FSB. Regression tests cover both cases and distinguish rejected zlib signature guesses from decode failures.

### Shovel Knight Showdown

The PAK driver checks both offset tables and the case-sensitive filename hashes. HyperRipper opens named ANB entries and exposes their stored textures as TGA and their animation metadata as JSON. The metadata records palette indexes and frame timing. Original ANB bytes are available alongside the decoded exports.

On the installed Steam copy of `battle_global_free.pak`, the normal scan found 244 named ANBs, 5,561 textures, and 244 metadata files. A copy with its filename-table pointer damaged yielded the same texture and metadata counts. In that case HyperRipper used the preceding PAK record and the ANB root structure to establish each payload's extent, and used physical offsets in the result paths.

When only a framed little-endian wfLZ stream survives, HyperRipper can extract its decoded bytes and scan those bytes for assets. Texture dimensions and palette information come from the surrounding ANB record. Palette swaps and the composition of texture pieces into full animation frames remain outside this implementation.

## Corpus-driven follow-up

Add format profiles for headerless assets once a sample supplies evidence such as valid offset tables, repeated record layouts, or neighboring length fields. Add compressors and container variants based on the files that still return zero. A valid signature with an indeterminate end can be presented as a candidate when the format supplies enough evidence for a useful preview.
