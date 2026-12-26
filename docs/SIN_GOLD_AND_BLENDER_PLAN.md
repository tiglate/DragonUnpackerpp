# SiN Gold asset coverage and Blender export

## Objective and acceptance

Support every asset in the installed SiN Gold distribution, including the base
game, CTF, Wages of SiN, loose resources and the bundled SDK. The audit must
verify decoding, not just successful archive extraction. Preserve the original
bytes and report unsupported or partially interpreted fields explicitly.

Provide a consistent Blender-compatible export action for every 3D model
format that the application decodes. Export complete decoded geometry and
available UVs, normals, textures, materials, hierarchy, skeleton and animations.
Use self-contained glTF 2.0 for rich scenes and OBJ as a static mesh alternative.
Existing OBJ/glTF outputs must remain directly extractable.

## 1. Inventory and coverage ledger

The installation at `/path/to/Sin Gold` contains four SPAK
archives with 16,920 entries, 2,615 loose files (including the archives), and
12 SDK ZIP archives. The counts below are the initial archive inventory.

| Family | Entries | Current evidence and remaining work |
| --- | ---: | --- |
| WAV | 5,739 | Verify RIFF headers, codecs, playback compatibility and malformed cases. |
| SWL | 4,666 | Decode native wall textures, palettes, mip levels and surface properties. |
| SAM / SBM | 2,891 | Existing mesh and vertex animation decoding; audit every pair and cross-archive dependency, materials, animation and tags. |
| TGA / MED / GIF / PSD | 1,790 | Audit TGA variants and image aliases, GIF and layered PSD decoding. |
| DEF | 720 | Parse model definitions, references, skins, animation names and commands. |
| SCR / MNU / HDH / HDL / IMH / IML / MSF / numbered menus / CFG / text | 711 | Identify encodings and syntax; render structured scripts/layouts and validate references. |
| BSP | 115 | Existing static geometry; decode all 20 lumps, materials, lightmaps, brush submodels, entities and export a complete scene. |
| PAL | 93 | Existing swatches; expose all lookup tables and verify color values. |
| PTH | 76 | Existing graph; verify all nodes, links, fields and versions. |
| SPR | 55 | Decode sprite descriptors and referenced frames, timing, offsets and animation preview. |
| MUS | 50 | Inspect local music-control descriptors and references. Preserve supplied audio resources and support their existing playback path. |
| DM2 | 6 | Existing packet/frame report; extend protocol decoding to state updates, events and referenced assets. |
| FLT / ASI | 7 | Miles plugin metadata decoder already present; audit recognized binaries and resource tables without executing plugins. |
| Extensionless | 1 | Identify by content and route through the appropriate decoder. |

Maintain a machine-readable ledger keyed by archive path and member name
or loose relative path, with size, detected format, decode result, decoded
outputs, dependency resolution, and reason for any failure. Count zero-length
and duplicate entries independently. Enumerate ZIP members and nested
containers without following external references or modifying the installation.

Distinguish runtime assets, SDK assets (including maps, editor models and
documentation), executable/library containers, installation metadata and saved
game state. For executables, provide structural inspection and embedded
resource extraction. For proprietary save-state formats, verify fields against
the engine serializer. For documents, use appropriate viewers or conversion
and preserve unrelated file types and embedded resources.

## 2. Native format investigation

Group samples by signature, version and record layout, including files with
misleading extensions. Compare representative samples across all three game
variants. Use the installed SDK and static analysis of the shipped engine,
renderer and game modules to corroborate record offsets and semantics.
Keep evidence notes with source locations and sample coverage. Reject invalid
offsets, counts, nonfinite coordinates and truncated payloads. Use bounded
decoding and make unknown record variants visible.

Prioritize SWL and SPR because they account for the largest unsupported
binary asset family. Then cover layout/definition formats, media aliases
and the remaining SDK/loose formats. Resolve archive overlay precedence
and companion resources through the same archive abstraction used by the
viewer, including base fallbacks for expansion and CTF assets.

## 3. Unified model export

1. Inventory all existing 3D decoding paths: SiN SBM/SAM, SiN RBSP, Descent 3
   OOF, generated Unity mesh OBJ, Silver OBJ/glTF, Requiem OBJ/glTF and other
   model entries identified by the driver or Viewer.
2. Add an export interface available for decoded static meshes, posed models
   and rigged scenes, with a sensible default filename and atomic writes.
3. Reuse existing model representations and serializers. Preserve original
   generated OBJ/glTF data when available, since previews may omit attributes.
   Resolve referenced buffers, textures and materials when exporting a scene.
4. Extend rich-scene conversion to preserve subobjects, transforms, UVs,
   normals, texture channels, materials, skeletons and animation tracks when
   present. Report any unsupported channels or deformation types.
5. Integrate the same capability with extraction/conversion for model entries
   and multi-selection where the model has the necessary dependencies.
6. Add focused synthetic fixtures and verify output with Blender background
   imports where Blender is available. Compare vertex/index counts, material
   slots, texture references, transforms and animation lengths against the
   decoded source. For every supported game family, include representative
   models in the interoperability matrix.

## 4. Complete SiN model and world reconstruction

Audit SBM/SAM pair selection and DEF bindings, including textures and skins
located in related archives. Validate every vertex, triangle and animation
frame against the source. Include model attachment/tag information and export
full animation clips. Extend RBSP export from its static preview geometry to
world and brush submodels, texture mapping, lightmaps, entities and transforms.
Preserve all parsed data in reports and model outputs.

## 5. Verification and release criteria

- Run the inventory and decoder audit across all four SPAK archives, all ZIP
  members and all loose files. Record complete, partial, unsupported, corrupt
  and dependency-missing statuses separately.
- For each asset class, verify both the low-level decoder and the application's
  actual archive/standalone preview and extraction routes. Exercise large and
  malformed inputs, cancellation, memory limits and cross-platform paths.
- Run existing driver and app suites and focused regression tests for new
  format variants. Verify Blender imports with representative fixtures.
- Treat coverage as complete only when every asset has a verified semantic
  decoding route and any unresolved fields, dependencies or runtime behavior
  are documented. Publish current counts from the ledger after each milestone.

## Implementation order

1. Baseline inventory, repeatable audit and common export entry point.
2. SWL and SPR, then script/layout and loose-file decoding.
3. Dependency resolution, full SiN models and expanded BSP decoding/export.
4. General Blender export coverage across every existing model decoder.
5. DM2 state decoding, remaining SDK/save-state and container resources.
6. Full corpus verification, correction of all failures, and final coverage report.

