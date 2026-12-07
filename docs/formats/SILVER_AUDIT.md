# Silver Steam asset audit

The audit covered all 6,664 regular files under the installed `Silver/silver` directory. Every file opened and all 87,115 listed entries extracted at their reported sizes. The table groups the 28 filename categories by decoder. The checks and remaining gaps below describe decoding and rendering separately.

| Files | Count | Decoded entries and previews |
| --- | ---: | --- |
| `.ogg`, `.ogv` | 3,235 | Original media, stream identification and comments, Ogg page offsets and checksums. The Viewer played an installed Theora intro. All 3,235 media files also passed an independent end-to-end FFmpeg decode. |
| `.anm`, `.an2`, extensionless animations | 1,609 | Translation, rotation, and scale key tables. The four frame-major pig clips also expose each prefix word, each node flag, and all nine signed fixed-point values per node. |
| `.sct` | 461 | Compiled script sections, disassembly, relocations, and data reports. |
| `.chr` | 388 | Character geometry, hierarchy, textures, and original chunks. |
| `.smg` | 359 | Indexed frames as TGA, the frame directory, and original compressed blocks. All 21,246 stored frames were verified. `dooropen.smg` declares a loop frame that is absent from the shipped file. |
| `.pak`, `.bak`, `.new`, `.old` | 312 | Backdrops, occlusion masks, navigation surfaces, camera settings, palette, color lookup, and the full unpacked payload. |
| `.eng` | 119 | Dialogue text, event and conversation tables, and the reversible deobfuscated binary. Verified 1,482 events, 1,386 conversations, and 2,498 lines. |
| `.as` | 67 | Mesh data as OBJ and the original ASCII source. |
| `.spr` | 50 | Transparent PNG frames and atlas textures, or grayscale blend masks for scene-dependent effects. Includes frame metadata and animation commands. |
| `.s3d` | 36 | Mesh preview and deformation report. |
| `.raw`, `.alt`, extensionless credits images | 12 | Indexed bitmap, palette, descriptor fields, and source chunks. Every decoded RGB pixel was compared with the stored indices and palette. |
| `.bat`, `.err`, `.rst`, `.snd`, `.txt`, `.1`, `.2`, extensionless text | 11 | Original ASCII text in the Viewer. The disk files are markers. |
| `.prj` | 3 | Project metadata, object geometry where present, keyframe tables, and raw editor chunks. |
| `.gbl` | 1 | Seven templates and 177 reference positions. |
| `.lnk` | 1 | Shortcut flags, timestamps, shell item boundaries, local and network paths, and extra block boundaries. Paths are displayed as text. |

## Remaining decoding and rendering gaps

- The game supplies scene timing and sound cues for SMG outside the frame files. The app displays each stored frame and its index. Synchronized SMG playback requires that external information.
- The animation exports show numeric values. Mixed encodings and the meanings of the individual fields in the frame-major node records remain unresolved. Reproducing in-game playback requires binding the clips to their character rigs.
- Some script native calls and data words remain numeric. The disassembly does not run the script or simulate game logic.
- S3D deformation blocks still contain fields with unverified meanings. Character and level previews show recovered geometry and textures. Scene-dependent behavior such as foreground depth selection and sprite blending is represented by diagnostic images and the original data.
- Some bitmap descriptor words, source pointer values in ENG metadata, and project editor chunks have unverified meanings. The reports expose the available offsets or numeric values, and the raw exports retain the bytes.
- The shortcut report decodes the link metadata and paths. Shell namespace item internals and extra block payloads remain raw.
- For Ogg, page checksums are reported as stored values. The media entry retains the compressed stream and playback depends on the installed Qt multimedia backend. Codec internals are not individually labeled in the page report.

## Binary evidence

Silver-specific layouts were derived from the installed data and the local Steam `silver.exe` (`SHA-256 072e5d9c174346a5be68c82e5f917871c20f253bb3efa78a4bdb697401dbbc3a`). The existing REA evidence record for that binary is `ev_c80f5bdeed657109abd46ef963f5383165c2853010c503b30dad3e1a28449696`. Relevant routines include the ENG loader at `0x49fd80`, the SMG loader at `0x5074c0` and `0x5076f0`, and the bitmap loaders at `0x49b0a0`, `0x4da830`, and `0x4e9890`.
