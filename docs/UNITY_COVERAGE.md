# Unity coverage in Blasphemous 2

## What the app exports

Open a Unity bundle or serialized file in the archive browser. A bundle's original member files remain available at the root. Each serialized member also has a `<member>.objects/Raw/<class ID>/<path ID>.bin` folder structure. Standalone files use `objects/Raw/<class ID>/<path ID>.bin`. Each binary entry contains the exact serialized bytes of one object with its class and path ID in the name.

The standalone archive's `source/` folder exposes the complete serialized file, companion `.resS` and `.resource` files with matching names, and other streams resolved by the converters. Keep the relevant source files when working with objects that refer to external data or objects in other Unity files.

The named exports for supported textures, sprites, cubemaps, meshes, sounds, text, fonts, and animation clips sit beside the raw object entries. FMOD banks carried by TextAssets appear as `.bank` or `.fsb` and can be opened with the FMOD driver after extraction. Shaders, script components, and scene hierarchies remain available as serialized objects.

## Animation JSON

Animation clips appear in `objects/AnimationClip/`. Each export contains `pathId`, `unityVersion`, and the decoded `clip` fields. The decoder reads embedded type trees and includes a fallback layout for files from Unity 2021.3 with stripped trees. It decodes streamed frames into times, curve indices, and cubic coefficients. Dense samples, constant values, object-reference curves, binding tables, and events retain their Unity field names. Packed fields such as compressed rotations retain their arrays and parameters. The JSON represents clip data for inspection and tooling. Playback on a rig or scene requires resolving the clip's bindings and object references.

The export uses decimal strings for 64-bit fields, including path IDs, to preserve precision in JSON consumers. Nonfinite floats appear as `"Infinity"`, `"-Infinity"`, or `"NaN"`. [Unity animation curve API](https://docs.unity.com/en-us/engine/6000.0/script-reference/unityeditor/animationutility) · [AssetStudio clip layout reference](https://github.com/Perfare/AssetStudio/blob/master/AssetStudio/Classes/AnimationClip.cs)

## Local Steam verification

The installed Windows Unity build of *Blasphemous 2* was read from a Steam library on Linux, using temporary copies. The corpus contained 1,412 bundles and five standalone serialized files. The independent Unity reader enumerated 1,491,895 objects across 71 class IDs. Every raw entry matched by archive member, class ID, path ID, size, and MD5. All 1,417 inputs opened successfully, and the driver extraction pass completed without errors.

The GUI additionally exported exact bytes from the 203 objects in `decorationcherubs_assets_all.bundle`, the 711 objects in `z1024_scenes_all.bundle`, and the 67 objects in `resources.assets`. The last export included the original `resources.assets` and its `.resS` companion.

| Class | Serialized objects | Named exports before this conversion pass | Named exports now |
| --- | ---: | ---: | ---: |
| Sprite | 69,641 | 69,619 | 69,619 |
| Texture2D | 4,168 | 4,145 | 4,145 |
| Mesh | 254 | 249 | 249 |
| TextAsset | 159 | 153 | 159 |
| Font | 22 | 22 | 22 |
| AnimationClip | 6,864 | 0 | 6,864 |
| Shader | 115 | 0 | 0 |
| GameObject | 302,148 | 0 | 0 |
| MonoBehaviour | 476,958 | 0 | 0 |

The conversion pass checked all 6,864 JSON exports against the original clip IDs, names, and sample rates and counted 81,807 streamed frames with 75,211 keys. The GUI independently exported the 11 clips in `decorationcherubs_assets_all.bundle`. All six newly exposed bank payloads matched the corresponding TextAssets byte for byte. The exported English voiceover bank reopened with 596 sound entries.

The contract harness covers raw object paths and source files. The independent Python reader compares the names, sizes, and content hashes of raw and converted entries in the Unity fixtures. Other games and Unity versions are outside this coverage measurement.
