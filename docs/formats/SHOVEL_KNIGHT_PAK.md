# Shovel Knight PAK

The Steam Linux release of *Shovel Knight: Treasure Trove* stores uncompressed, named assets in these PAKs. The format has a 24-byte header, two offset tables, and a 32-byte header per payload. A bounded reader verified the structure on all 430 installed PAKs, comprising nine empty archives and 5,366 entries.

## Archive header

Integers are little-endian and on-disk offsets are measured from the start of the PAK.

| Offset | Type | Field |
| --- | --- | --- |
| `0x00` | `u32` | Offset fixup flag. Zero on disk. The Linux loader sets it to one after converting offsets to pointers in memory. |
| `0x04` | `u32` | Entry count `N`. Zero is valid. |
| `0x08` | `u64` | Offset of the entry-record table. `0x18` in every sample. |
| `0x10` | `u64` | Offset of the filename table. Equals the end of the payload region in every sample. |

Each table has `N` 64-bit offsets. Entry-record offset `i` points to its record header. Filename offset `i` points to a NUL-terminated UTF-8 path. A path can contain slash-separated folders and mixed case. Honor the filename offsets when reading each string.

## Entry record

| Relative offset | Type | Field |
| --- | --- | --- |
| `0x00` | `u64` | Payload length in bytes. |
| `0x08` | `u64` | Zero in the tested files. Purpose unverified. |
| `0x10` | `u32` | Case-sensitive filename hash. Jenkins lookup3 `hashlittle` over the verbatim path bytes, excluding the NUL, with seed `0x075BCD15` (123456789). |
| `0x14` | `u32` | Flags. Observed zero or one. Purpose unverified. |
| `0x18` | `i32` | Animation preload and palette metadata. Observed values were `-5` through `-2`, `0`, `1`, and `3` through `5`. Full value mapping unverified. |
| `0x1C` | `u32` | Zero in the tested files. Purpose unverified. |
| `0x20` | bytes | Exactly the declared number of payload bytes. |

The record header begins on an eight-byte boundary. Between the payload end and the next record (or filename table), there are zero to seven zero bytes. Each name begins on an eight-byte boundary, and its terminator and zero padding extend to the next name or end of file. The nine empty files are 24 bytes with both table offsets equal to `0x18`.

## Verification

The 5,366 record lengths fit their declared ranges, both offset tables agree with a sequential walk, and every stored filename hash reproduced exactly. Pillow decoded all 2,301 PNG payloads. All 2,379 ANB payloads begin with `YCSN`, including the asset recovered from the PAK that originally returned zero results in HyperRipper. The other 686 entries include level, text, font, and map resources. Their inner layouts were outside this PAK investigation.

| Steam Linux sample | Result |
| --- | --- |
| `flying_machine_objects_v2.pak` | One entry, `enemies/facePod.anb`. Payload starts at `0x40`, length 6,040 bytes, filename hash `0xA4F677AD`. |
| `deathTallyKing.pak` | One entry, `menus/deathTallyKing.anb`, 1,376 bytes. |
| `float_sequence_obj.pak` | One entry, `objects/balloonClouds.anb`, 2,072 bytes. |
| `global_free.pak` | 1,839 entries. |
| `bonus_3.pak` | Empty archive, 24 bytes. |

The original Steam files were used read-only. The extraction checks operated on copies. The native evidence is static disassembly of the installed 64-bit Linux executable, Build ID `5d75ab45f19ddb785f2f47e9d171c7ac96c7ed4b`, SHA-256 `389cc4c05fd3de7f81d4ef4b6b5b24acd98e8d9b5af3304bbd0ff7bd96dc6d3d`.

- `ycPakFormat::FixUp` at `0xE015D0` rebases both tables and each corresponding offset entry, then sets the header flag.
- `ycFileReader::AddFile` at `0xDDA6C0` uses the record's `+0x10` field as its lookup hash. `ycHash::hashlittle(char const*)` at `0xDEA090` gets the string length and supplies `0x075BCD15` as the seed.
- `AssetManager::PreloadAnimPak` at `0xBA6B00` loads the signed value at record offset `+0x18`. Its branches for values 3, 4, and 5 select different environment palettes.

For a Dragon UnPACKer++ driver, use `.pak` as an initial filter and validate the archive structure and filename hashes before claiming it. Export exactly the declared payload ranges. The name hash gives a strong check for nonempty archives, while the exact 24-byte form defines the observed empty variant. The raw scanner had no standalone ANB signature for the `YCSN` payload that prompted this investigation.

The [Shovel Knight Toolkit PAK reader](https://github.com/leamsii/Shovel-Knight-Toolkit/blob/master/pak_tool.py) independently documents the PC header, names, and payload sizes. [Bob Jenkins's lookup3 source](https://android.googlesource.com/platform/system/extras/+/72de393e118e3/ksmutils/lookup3.c) describes the filename hash algorithm. Other platform releases were outside the tested corpus.
