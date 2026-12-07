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

## Corpus-driven follow-up

Add format profiles for headerless assets once a sample supplies evidence such as valid offset tables, repeated record layouts, or neighboring length fields. Add compressors and container variants based on the files that still return zero. A valid signature with an indeterminate end can be presented as a candidate when the format supplies enough evidence for a useful preview.
