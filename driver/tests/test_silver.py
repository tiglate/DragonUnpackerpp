"""Exercise Silver decoders through the driver ABI using generated fixtures."""

import base64
import csv
import json
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest
import zlib

from silver_level_fixture import make_level, rnc_literals
from silver_sprite_fixture import indexed_sprite, make_sprite


def words(*values):
    return struct.pack(f"<{len(values)}I", *values)


def chunk(kind, contents):
    return words(kind, len(contents)) + contents


def polygon(flags, material, corners):
    return bytes((flags, 0, len(corners), material)) + words(0) + b"".join(
        struct.pack("<II4H", vertex, 0, color, u, 0, v) for vertex, color, u, v in corners
    )


def make_chr(kind=1, compact=False, empty=False, texture=True, hierarchy=True, invalid_vertex=False,
             cycle=False, float_nan=False, points=((0, 0, 0), (2, 0, 0), (2, 3, 0), (0, 3, 0))):
    if kind == 3 and not compact:
        coordinates = b"".join(struct.pack("<3i", *(v * 65536 for v in p)) for p in points)
    else:
        if float_nan:
            points = ((float("nan"), 0, 0), *points[1:])
        coordinates = b"".join(struct.pack("<3f", *p) for p in points)
    textured = polygon(2, 0, [(index, 0, u, v) for index, (u, v) in
                               enumerate(((0, 0), (1, 0), (1, 1), (0, 1), (0, 0))[:len(points)])])
    palette = polygon(8, 1, [(0, 7, 0, 0), (2, 99, 0, 0), (9 if invalid_vertex else 3, 0, 0, 0)])
    mesh = words(kind, 99, 0, len(points), 1, 2) + bytes(84) + coordinates + bytes(12) + textured + palette
    meshes = words(0, 10) if empty else words(1, 10) + chunk(0x7F02, mesh)
    offsets = words(2, 2, 2)
    if empty:
        nodes = words(0, 0)
        groups = b""
    elif compact:
        nodes = struct.pack("<Hh3i", 1, 0, 0, 2 * 65536, 0)
        groups = words(1, 10)
    elif hierarchy:
        child = struct.pack("<i3i", 0, -32768, 0, 0)
        nodes = words(0, 3) + struct.pack("<i3f", 1 if cycle else 0, 0, 2, 0) + child
        nodes += struct.pack("<i3f", -1, 0, 0, 0)
        groups = words(0, 2, 1, 10, 0)
    else:
        nodes = words(0, 0)
        groups = b""
    height = 2 if texture and not empty else 0
    image = words(0, 256, height, 1, height * 256, 256, 48 + height * 4) + bytes(12)
    if height:
        pixels = bytearray(504)
        pixels[2:4] = bytes((4, 5))
        pixels[258] = 7
        image += bytes(8 + height * 4) + pixels
    return chunk(0x8000, chunk(0x8001, b"".join(
        chunk(tag, data) for tag, data in zip(
            (0x7F01, 0x7F03, 0x7F04, 0x7F05, 0x7F06), (offsets, meshes, image, nodes, groups)
        )
    )))


def sct_block(*body):
    return words(0xFFFFFFFC, len(body) + 2, *body)


def sct_parts(code, entries, data=b"", relocations=b"", prefix=True):
    entry_offset = 32 + len(code)
    data_offset = entry_offset + len(entries)
    reloc_offset = data_offset + len(data)
    end = reloc_offset + len(relocations)
    header = words(len(entries) // 4, 32, entry_offset, len(data), data_offset, len(relocations) // 4, reloc_offset, end)
    if prefix:
        header = words(0x1234) + header
    return header, code, entries, data, relocations


def make_sct(prefix=True, empty_data=False):
    code = sct_block(1, 2) if empty_data else sct_block(0, 3, 42, 1, 0xFFFFFFFD, 1, 0, 7, 1)
    entries = words(0, len(code) // 4)
    data = b"" if empty_data else words(0) + b"Idle\0\0\0\0"
    relocations = b"" if empty_data else words(0x4000000A, 0x80000000)
    return sct_parts(code + sct_block(1, 2), entries, data, relocations, prefix)


def make_anm(fixed=False, empty=False, mixed=False):
    if empty:
        return words(1, 1, 1, 2) + bytes(40), b"", b""

    def components(*values):
        if fixed:
            return struct.pack(f"<{len(values)}i", *(int(v * 65536) for v in values))
        return struct.pack(f"<{len(values)}f", *values)

    translation = bytes((0, 1, 2, 0)) + words(0) + components(1.5, -2, 0)
    translation += words(5) + components(0, 4, 2)
    rotation = bytes((1, 1, 1, 0)) + words(0) + components(1, 0, 0)
    rotation += words(90 * 256) + components(0.5, 0, 0, 0.875)
    scale = bytes((2, 1, 1, 0)) + words(5) + components(1, 1, 1)
    if mixed:
        scale = scale[:8] + words(65536) + scale[12:]
    # The data blocks are stored in a different order from the directories.
    return (words(0, 5, 1, 2, 1, 1, 1) + bytes(28),
            words(len(scale) + len(rotation), len(scale), 0),
            scale + rotation + translation)


def make_as(mapped=True):
    uv = " U:0.25 V:0.5" if mapped else ""
    return ("Origin 1 2 3\r\n"
            'Named object: "Test part"\r\n'
            "Tri-mesh, Vertices: 3     Faces: 1\r\n" +
            ("Mapped\r\n" if mapped else "") +
            "Vertex list:\r\n"
            f"Vertex 0: X:1 Y:2 Z:3{uv}\r\n"
            f"Vertex 1: X:3 Y:2 Z:3{uv}\r\n"
            f"Vertex 2: X:1 Y:2 Z:4{uv}\r\n"
            "Face list:\r\n"
            "Face 0: A:0 B:1 C:2 AB:1 BC:1 CA:1\r\n"
            'Material:"Test surface"\r\n' +
            ("Smoothing: 1\r\n" if mapped else "")).encode()


def make_s3d(vertex=0, empty=False, blocks=(words(17, 0xffffffff) + b"\x01\x02", words(31))):
    points = struct.pack("<9i", 0, 0, 0, int(1.5 * 65536), 0, 0, 0, -65536, 0)
    face = polygon(2, 0, [(vertex, 0, 0, 0), (1, 0, 0, 0), (2, 0, 0, 0)])
    mesh = words(3, 125, 0, 3, 1, 0 if empty else 1) + bytes(84) + points + bytes(12)
    if not empty:
        mesh += face
    tail = words(1, 0, 1, 4, *(len(block) for block in blocks)) + bytes(36)
    tail += words(0x18000, 0xffff8000) + b"".join(blocks)
    return words(4 + len(mesh) + len(tail)) + mesh, tail


def data_uri(text):
    return base64.b64decode(text.split(",", 1)[1], validate=True)


def png_pixels(image):
    assert image[:8] == b"\x89PNG\r\n\x1a\n"
    pos = 8
    data = bytearray()
    while pos < len(image):
        size, kind = struct.unpack_from(">I4s", image, pos)
        payload = image[pos + 8:pos + 8 + size]
        assert zlib.crc32(kind + payload) == struct.unpack_from(">I", image, pos + 8 + size)[0]
        if kind == b"IHDR":
            width, height, depth, colors = struct.unpack_from(">IIBB", payload)
            assert depth == 8 and colors in (2, 6)
        elif kind == b"IDAT":
            data += payload
        pos += 12 + size
    rows = zlib.decompress(data)
    stride = 1 + (4 if colors == 6 else 3) * width
    assert len(rows) == stride * height and not any(rows[::stride])
    return width, height, b"".join(rows[y * stride + 1:(y + 1) * stride] for y in range(height))


class SilverFormats(unittest.TestCase):
    def setUp(self):
        work = tempfile.TemporaryDirectory()
        self.addCleanup(work.cleanup)
        self.root = Path(work.name)
        self.input = self.root / "silver" / "chars" / "model"
        self.input.mkdir(parents=True)
        self.output = self.root / "output"
        self.output.mkdir()

    def run_driver(self, name, payload, format_id=None):
        for previous in self.output.iterdir():
            previous.unlink()
        file = self.input / name
        file.write_bytes(payload)
        result = subprocess.run([CLI, PLUGIN, file, "all", self.output], capture_output=True, text=True, timeout=10)
        if format_id is None:
            self.assertNotEqual(result.returncode, 0, result.stdout)
            return {}
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stderr, "")
        header, *rows = result.stdout.splitlines()
        self.assertEqual(header, f"#{format_id}\t{len(rows)}")
        files = {}
        for row in rows:
            index, _, length, _, filename = row.split("\t")
            extracted = (self.output / (index + "_" + filename.rsplit("/", 1)[-1])).read_bytes()
            self.assertEqual(len(extracted), int(length))
            files[filename] = extracted
        return files

    def test_sprite_indexed_frames_animation_and_palette(self):
        source = indexed_sprite()
        (self.root / "fixed.pal").write_bytes(bytes((32, 48, 64, 23, 45, 67, 21, 43, 65)) + bytes(759))
        files = self.run_driver("sprites.SPR", source, "SILVERSPR")
        raw = ("header", "frame-table", "animations", "frame-000")
        self.assertEqual(b"".join(files[f"chunks/{name}.bin"] for name in raw), source)
        clear, index0 = bytes(4), bytes((0, 0, 0, 255))
        index1, index2 = bytes((23, 45, 67, 255)), bytes((21, 43, 65, 255))
        self.assertEqual(png_pixels(files["frames/frame-000.png"]), (3, 2, clear + index1 + index0 + index2 + index1 + index2))
        self.assertIn(b"Palette\tfixed.pal", files["sprites.txt"])
        self.assertIn(b"0,3,2,-2,1,120,16\n", files["frames.csv"])
        for line in (b"Frame interval (game ticks)\t4", b"0\tFrame\t0", b"1\tRandom frame", b"2\tJump to word\t0",
                     b"4\tCommand 2\t123", b"7\tCommand 5\t-100", b"10\tStop"):
            self.assertIn(line, files["animations.txt"])

    def test_sprite_blend_map_and_raw_texture(self):
        mask = b"\x09\x00\x02\x00\xff\x02\x01\x00\x03"
        blend = make_sprite(1, mask + bytes((0, 1, 10, 0, 5, 20)) + b"kept")
        files = self.run_driver("blend.spr", blend, "SILVERSPR")
        self.assertIn(b"Background-dependent blend effect", files["sprites.txt"])
        clear, white = bytes(4), b"\xff\xff\xff"
        self.assertEqual(png_pixels(files["frames/frame-000.png"]),
                         (3, 2, clear + white + b"\x0c" + white + b"\x7f" + clear + white + b"\x3f" + white + b"\xff"))
        self.assertTrue(files["chunks/frame-000.bin"].endswith(b"kept"))
        self.assertNotIn("animations.txt", files)
        fixture = make_sprite(2, bytes((0, 8, 64, 255, 0, 2)))
        files = self.run_driver("texture.spr", fixture, "SILVERSPR")
        self.assertIn(b"Grayscale fallback", files["sprites.txt"])
        texture = bytes((0, 0, 0, 0, 8, 8, 8, 255, 64, 64, 64, 255, 255, 255, 255, 255, 0, 0, 0, 0, 2, 2, 2, 255))
        self.assertEqual(png_pixels(files["frames/frame-000.png"]), (3, 2, texture))

    def test_sprite_reports_animation_references_to_absent_frames(self):
        source = bytearray(make_sprite(2, bytes(6), (3, -4)))
        struct.pack_into("<I", source, 64, 3)
        files = self.run_driver("missing.spr", source, "SILVERSPR")
        self.assertIn(b"Start frame\t3 (missing from this bank)", files["animations.txt"])
        self.assertIn(b"0\tMissing frame\t3", files["animations.txt"])

    def test_sprite_rejects_damaged_tables_and_rows(self):
        source = indexed_sprite()
        for name, data in (("bad.dat", source), ("short.spr", source[:20]), ("short.spr", source[:-1]),
                           ("bad.spr", make_sprite(2, bytes(5))), ("bad.spr", make_sprite(1, b"\x08\0")),
                           ("bad.spr", make_sprite(0, struct.pack("<HH", 3, 2) + b"\x01\x00\x02")),
                           ("bad.spr", make_sprite(2, bytes(6), (-1,))),
                           ("bad.spr", make_sprite(2, bytes(6), (-8,)))):
            self.run_driver(name, data)
        for offset, value in ((8, 3), (12, 0xffffffff), (20, 0xffffffff), (32, 0xffffffff), (116, 0xffffffff)):
            bad = bytearray(source)
            struct.pack_into("<I", bad, offset, value)
            self.run_driver("bad.spr", bad)

    def test_level_pak_decodes_previews_and_preserves_all_sections(self):
        names = ("bitmap-header", "palette", "background-indices", "occlusion", "geometry", "camera", "color-lookup")
        sections = [words(len(data)) + data for data in make_level()]
        unpacked = b"".join(sections)
        files = self.run_driver("room.PAK", rnc_literals(unpacked), "SILVERPAK")
        self.assertEqual(files["room.bin"], unpacked)
        self.assertEqual([files[f"chunks/{name}.bin"] for name in names], sections)
        self.assertEqual(png_pixels(files["background.png"]), (2, 2, bytes((10, 20, 30, 100, 110, 120, 100, 110, 120, 10, 20, 30))))
        self.assertEqual(png_pixels(files["occlusion.png"]), (2, 2, b"\xff" * 3 + bytes(3) + b"\xff" * 6))
        width, height, palette = png_pixels(files["palette.png"])
        self.assertEqual((width, height), (256, 256))
        self.assertEqual(palette[48:51], bytes((10, 20, 30)))
        width, height, colors = png_pixels(files["color-lookup.png"])
        self.assertEqual((width, height), (512, 512))
        self.assertEqual(colors[:9], bytes((0, 0, 0, 10, 20, 30, 100, 110, 120)))
        self.assertEqual(files["navigation.obj"].splitlines()[1:], [b"v 0 0 0", b"v 1 0 0", b"v 0 2 0", b"f 1 2 3"])
        self.assertIn(b"Eye Y\t2\n", files["camera.txt"])
        self.assertIn(b"Target Z\t6\n", files["camera.txt"])
        self.assertIn(b"Background\t2 x 2 pixels", files["level.txt"])
        self.assertIn(b"Additional occlusion regions\t1", files["level.txt"])
        self.assertIn(b"World boundary polygons omitted from OBJ\t1", files["level.txt"])

    def test_level_pak_variants_and_generic_rnc_fallback(self):
        def wrap(parts):
            return b"".join(words(len(data)) + data for data in parts)

        empty = wrap(make_level(with_face=False))
        files = self.run_driver("empty.pak", rnc_literals(empty), "SILVERPAK")
        self.assertNotIn("navigation.obj", files)
        self.assertIn(b"Navigation polygons\t0", files["level.txt"])
        parts = make_level()
        corrupt = [empty[:-1], wrap([parts[0][:40], *parts[1:]]), wrap([bytes(44), *parts[1:]])]
        for index, offset, word in ((3, 56, 9999), (3, 68, 9999), (4, 0x430, 2), (5, 0, 0x7fc00000)):
            altered = parts.copy()
            altered[index] = bytearray(altered[index])
            struct.pack_into("<I", altered[index], offset, word)
            corrupt.append(wrap(altered))
        for sample in (b"ordinary compressed data", *corrupt):
            self.assertEqual(self.run_driver("fallback.pak", rnc_literals(sample), "RNC1"), {"fallback.bin": sample})
        self.assertEqual(self.run_driver("room.rnc", rnc_literals(empty), "RNC1"), {"room.bin": empty})

    def test_gbl_global_reference_positions(self):
        header = words(2, 0, 0)
        records = words(3, 2) + struct.pack("<6f", 1.5, -2, 8, 0, 10, 0) + words(5, 0)
        files = self.run_driver("template.GBL", header + records, "SILVERGBL")
        self.assertIn(b"Templates\t2", files["templates.txt"])
        self.assertIn(b"0\t3\t2\t12\n1\t5\t0\t44\n", files["templates.txt"])
        self.assertEqual(files["positions.csv"], b"template_index,template_id,node,x,y,z\n0,3,0,1.5,-2,8\n0,3,1,0,10,0\n")
        self.assertEqual(files["header.bin"], header)
        self.assertEqual(files["templates.bin"], records)
        empty = self.run_driver("empty.gbl", words(0), "SILVERGBL")
        self.assertEqual(empty["templates.bin"], b"")

    def test_gbl_rejects_invalid_layout(self):
        header = words(1, 0, 0, 1)
        for invalid in (b"\0", words(100, 0), header, header + words(0x7fc00000, 0, 0),
                        header + words(0, 0, 0, 42), words(2, 0, 0, 0, 1, 0, 0, 0)):
            self.run_driver("bad.gbl", invalid)
        self.run_driver("wrong.bin", header + words(0, 0, 0))

    def test_studio_project_objects_animation_and_raw_chunks(self):
        def part(tag, data):
            return struct.pack("<HI", tag, len(data) + 6) + data

        vertices = part(0x4110, struct.pack("<H9f", 3, 0, 0, 0, 3, 0, 0, 0, 2, 0))
        faces = part(0x4120, struct.pack("<5H", 1, 0, 1, 2, 7))
        mesh = part(0x4100, faces + vertices)
        scene = part(0x3d3d, part(0x4000, b"Body\0" + mesh) + part(0x4000, b"Wing\0" + mesh) +
                     part(0x4000, b"Camera\0" + part(0x4700, b"")) + part(0x4000, b"Light\0" + part(0x4600, b"")))
        node = part(0xb010, b"Body\0" + struct.pack("<HHh", 0, 0, -1)) + part(0xb030, struct.pack("<H", 2))
        track = part(0xb020, bytes(10) + words(1) + struct.pack("<IH4f", 7, 2, 0.5, 1, 2, 3))
        motion = part(0xb000, part(0xb008, words(1, 12)) + part(0xb009, words(7)) + part(0xb002, node + track))
        settings = part(0xc010, b"C:\\MESHES\0")
        project = part(0xc23d, settings + scene + motion)
        files = self.run_driver("sample.PRJ", project, "STUDIOPRJ")
        self.assertEqual(files["header.bin"] + files["chunks/0-c010.bin"] + files["chunks/1-3d3d.bin"] +
                         files["chunks/2-b000.bin"], project)
        for entry in (b"C:\\MESHES", b"Body\tMesh\t3\t1", b"Camera\tCamera", b"Light\tLight", b"Last frame\t12",
                      b"Current frame\t7", b"0\tBody\t2\t-1"):
            self.assertIn(entry, files["project.txt"])
        self.assertIn(b"f 1 2 3\no Wing\n", files["sample.obj"])
        self.assertTrue(files["sample.obj"].endswith(b"f 4 5 6\n"))
        self.assertEqual(files["keyframes.csv"].splitlines()[1], b"0,b020,7,2,,0.5,,,,1,2,3,")
        bare = self.run_driver("bare.prj", part(0xc23d, part(0x7777, b"\x80\0")), "STUDIOPRJ")
        self.assertEqual(set(bare), {"project.txt", "header.bin", "chunks/0-7777.bin"})

        for bad in (project[:-1], part(0xc23d, b"?"), part(0xc23d, struct.pack("<HI", 1, 4)),
                    part(0xc23d, part(0x3d3d, part(0x4000, b"unterminated"))),
                    part(0xc23d, scene.replace(struct.pack("<5H", 1, 0, 1, 2, 7), struct.pack("<5H", 1, 0, 1, 3, 7))),
                    part(0xc23d, part(0xb000, part(0xb002, part(0xb020, bytes(10) + words(1)))))):
            self.run_driver("bad.prj", bad)

    def test_plain_ascii_companion_files(self):
        content = b"Line one\t123\r\nLine two\r\n" * 240
        for name in ("script.bat", "build.err", "state.rst", "notes.txt", "plop"):
            files = self.run_driver(name, content, "PLAINTEXT")
            self.assertEqual(files, {name: content})
        self.assertEqual(self.run_driver("short.txt", b"ASCII", "PLAINTEXT"), {"short.txt": b"ASCII"})
        for name, data in (("invalid.txt", content + bytes(1)), ("empty.txt", b""), ("unknown", b"single line"),
                           ("unknown.bin", content)):
            self.run_driver(name, data)

    def test_chr_geometry_png_and_attachments(self):
        palette = bytearray(768)
        palette[0:3] = b"\x01\x02\x03"
        palette[12:15] = b"\x11\x22\x33"
        palette[21:24] = b"\x77\x88\x99"
        (self.root / "fixed.pal").write_bytes(palette)
        (self.input / "fixed.pal").write_bytes(b"invalid palette")
        source = make_chr()
        files = self.run_driver("test.CHR", source, "SILVERCHR")
        self.assertEqual(len(files), 8)
        model = json.loads(files["test.gltf"])
        mesh = model["meshes"][0]["primitives"][0]["attributes"]
        buffer = data_uri(model["buffers"][0]["uri"])

        def accessor(name, width):
            acc = model["accessors"][mesh[name]]
            view = model["bufferViews"][acc["bufferView"]]
            return list(struct.iter_unpack(f"<{width}f",
                                            buffer[view["byteOffset"]:view["byteOffset"] + view["byteLength"]]))

        self.assertEqual(accessor("POSITION", 3)[:6], [
            (0, 0, 0), (2, 3, 0), (2, 0, 0), (0, 0, 0), (0, 3, 0), (2, 3, 0)
        ])
        self.assertEqual(accessor("TEXCOORD_0", 2)[6], (2.5 / 256, 0.75))
        self.assertEqual(accessor("TEXCOORD_0", 2)[7], (2.5 / 256, 0.25))
        self.assertEqual(model["nodes"][0], {"translation": [0, 2, 0], "children": [1]})
        self.assertEqual(model["nodes"][1], {"translation": [-0.5, 0, 0], "children": [3]})
        self.assertEqual(model["nodes"][3], {"mesh": 0})
        self.assertEqual(model["scenes"][0]["nodes"], [0, 2])
        self.assertTrue(files["test.obj"].startswith(b"v -0.5 2 0\n"))
        self.assertIn(b"f 7 8 9\n", files["test.obj"])
        self.assertEqual(data_uri(model["images"][0]["uri"]), files["test.png"])
        width, height, rgb = png_pixels(files["test.png"])
        self.assertEqual((width, height), (256, 2))
        self.assertEqual(rgb[:9], b"\0\0\0" * 2 + b"\x11\x22\x33")
        self.assertEqual(rgb[258 * 3:259 * 3], b"\x77\x88\x99")
        self.assertEqual(rgb[-24:], bytes(24))
        self.assertEqual(files["chunks/materials.bin"], words(2, 2, 2))

    def test_chr_fixed_and_compact_coordinates(self):
        for compact in (False, True):
            with self.subTest(compact=compact):
                files = self.run_driver("model.chr", make_chr(kind=3, compact=compact), "SILVERCHR")
                _, _, rgb = png_pixels(files["model.png"])
                self.assertEqual(rgb[6:9], bytes((4, 4, 4)))
                self.assertIn(b"v 2 5 0\n" if compact else b"v 1.5 5 0\n", files["model.obj"])

    def test_chr_without_texture_or_hierarchy_and_empty_chr(self):
        files = self.run_driver("model.chr", make_chr(texture=False, hierarchy=False), "SILVERCHR")
        self.assertEqual(json.loads(files["model.gltf"])["nodes"], [{"mesh": 0}])
        self.assertNotIn("model.png", files)
        files = self.run_driver("model.chr", make_chr(empty=True), "SILVERCHR")
        self.assertEqual(set(files), {"chunks/materials.bin", "chunks/meshes.bin", "chunks/texture.bin",
                                     "chunks/nodes.bin", "chunks/mesh-groups.bin"})

    def test_chr_triangulates_concave_polygon(self):
        points = ((0, 0, 0), (2, 0, 0), (2, 2, 0), (1, 0.5, 0), (0, 2, 0))
        files = self.run_driver("concave.chr", make_chr(hierarchy=False, points=points), "SILVERCHR")
        vertices = [tuple(map(float, line.split()[1:])) for line in files["concave.obj"].splitlines()
                    if line.startswith(b"v ")]
        areas = []
        for i in (0, 3, 6):
            a, b, c = vertices[i:i + 3]
            areas.append(((b[0] - a[0]) * (c[1] - a[1]) - (b[1] - a[1]) * (c[0] - a[0])) / 2)
        self.assertTrue(all(area < 0 for area in areas))
        self.assertEqual(sum(areas), -2.5)

    def test_chr_rejects_bad_lengths_indices_and_hierarchy(self):
        source = make_chr()
        too_large = bytearray(source)
        struct.pack_into("<I", too_large, 20, 0xFFFFFFFF)
        for data in (b"bad", source[:-1], bytes(too_large), make_chr(invalid_vertex=True), make_chr(cycle=True),
                     make_chr(float_nan=True)):
            with self.subTest(size=len(data)):
                self.run_driver("bad.chr", data)

    def test_sct_sections_round_trip_and_disassembly(self):
        for prefix, empty in ((True, False), (False, False), (True, True)):
            with self.subTest(prefix=prefix, empty=empty):
                parts = make_sct(prefix, empty)
                files = self.run_driver("script.SCT", b"".join(parts), "SILVERSCT")
                names = ("header.bin", "bytecode.bin", "entry-points.bin", "data.bin", "relocations.bin")
                self.assertEqual(tuple(files[name] for name in names), parts)
                self.assertIn(b"0\t0\n1\t" + (b"16" if empty else b"44") + b"\n", files["script.txt"])
                self.assertIn(b"0\t0\n", files["decoded/entry-points.txt"])
                self.assertRegex(files["decoded/header.txt"],
                                 rb"Bytecode +%d +%d\n" % (len(parts[0]), len(parts[1])))
                self.assertEqual(b"Leading word\t4660\n" in files["decoded/header.txt"], prefix)
                self.assertIn(b"return", files["script.txt"])
                self.assertNotIn(b"Undecoded", files["script.txt"])
                if empty:
                    self.assertIn(b"Data section is empty.", files["data.txt"])
                    self.assertIn(b"No relocations.", files["decoded/relocations.txt"])
                else:
                    self.assertIn(b'native[42](data+0x4 ("Idle"))', files["script.txt"])
                    self.assertRegex(files["decoded/relocations.txt"], rb'bytecode +40 +data +data\+0x4 \("Idle"\)')
                    self.assertRegex(files["data.txt"], rb'data\+0x4  1701602377\n')
                    self.assertRegex(files["data.txt"], rb"data +0 +bytecode +code\+0x0")

    def test_sct_disassembles_control_flow_and_operands(self):
        def expr(count, *tokens):
            return (0xFFFFFFFD, count, *tokens)

        switch = (1, 9, 1, 0xFFFFFFFF, 17, *([0] * 63), 552, *([0] * 63),
                  *expr(1, 2, 17), 0xFFFFFFFC, 4, 1, 8)
        code = sct_block(0, 1, 0,
                         0, 4, 3, 12, 4, 7, 0,
                         0, 5, 0, *expr(1, 2, 1), 7, 3, *expr(3, 2, 3, 3, 3, 2, 5),
                         0, 6, 0, 7, 2, *expr(1, 0, 0x80000002, 0, 12, 4),
                         0, 9, 0, 2, 7, 6, *expr(1, 0, 8, 54, 0),
                         1, 0, *expr(3, 0, 4, 3, 12, 4, 4, 4, 2, 9), 0xFFFFFFFC, 4, 1, 2,
                         1, 1, 0xFFFFFFFC, 4, 1, 2,
                         0, 6, 0, 7, 2, *expr(2, 1, 14, 0, 0x40000006, 4),
                         1, 7, *expr(2, 0, 9, 0, 3, 6, 0, *expr(1, 0, 0x20000005, 0, *expr(1, 2, 3))),
                         0xFFFFFFFC, 4, 1, 2, *switch)
        files = self.run_driver("control.sct", b"".join(sct_parts(code, words(0))), "SILVERSCT")
        for expected in (b"call entry 0", b"object[3].field[0xc]:4++", b"0x0[1] += 3 * 5", b"*(0x0) = -global[12]:4",
                         b"(*(0x0))[2] &= &native[54]", b"if (object[3].field[0xc]:4 < 9)", b"else",
                         b"*(0x0) = int ~*(0x4)", b"while ((*(0x0))[3] && (!0x0[3]))",
                         b"switch (17)", b"case 17 -> code+", b"break"):
            self.assertIn(expected, files["script.txt"])
        self.assertNotIn(b"Undecoded", files["script.txt"])

    def test_sct_reads_animation_names_and_slots(self):
        code = sct_block(0, 2, 0, 15, 4, 7, 2, 0xFFFFFFFD, 1, 0, 7, 0,
                         0, 2, 0, 69, 4, 7, 2, 0xFFFFFFFD, 1, 0, 7, 17)
        data = (words(10, 0, 3, 4, 5) + bytes(20) + b"Idle\0\0\0\0" + b"Run\0" +
                words(9, 12, 0, 0) + words(13) + bytes(139 * 4))
        relocations = words(0xC0000000, 0xC000000E, 0xC0000011, 0x4000000D, 0x40000019)
        files = self.run_driver("animations.sct", b"".join(sct_parts(code, words(0), data, relocations)), "SILVERSCT")
        catalog = files["animations.txt"]
        self.assertIn(b"0       Idle.anm", catalog)
        self.assertIn(b"0     Run.anm", catalog)
        self.assertIn(b"animation_slots:4 = data+0x44", files["script.txt"])

        bad_data = bytearray(data)
        bad_data[40] = 0xFF
        files = self.run_driver("animations.sct", b"".join(sct_parts(code, words(0), bad_data, relocations)), "SILVERSCT")
        self.assertNotIn("animations.txt", files)

    def test_sct_preserves_raw_words_for_invalid_instructions_and_recovers_at_the_next_entry(self):
        code = sct_block(0, 88, 0xBAADC0DE) + sct_block(1, 2)
        files = self.run_driver("unknown.sct", b"".join(sct_parts(code, words(0, 5))), "SILVERSCT")
        self.assertIn(b".words 0x0 0x58 0xbaadc0de", files["script.txt"])
        self.assertIn(b"entry 1 (code+0x14)", files["script.txt"])
        self.assertIn(b"return", files["script.txt"])
        overlong = words(0xFFFFFFFC, 99, 1, 2)
        files = self.run_driver("overlong.sct", b"".join(sct_parts(overlong, words(0))), "SILVERSCT")
        self.assertIn(b"Declared block extends past this entry", files["script.txt"])
        self.assertIn(b"return", files["script.txt"])

    def test_sct_entry_inside_another_block_is_listed_in_place(self):
        code = sct_block(1, 0, 0xFFFFFFFD, 1, 2, 1, 0xFFFFFFFC, 8, 0xFFFFFFFC, 4, 1, 2, 1, 2)
        files = self.run_driver("shared.sct", b"".join(sct_parts(code, words(0, 10))), "SILVERSCT")
        self.assertIn(b"1\t40\n", files["script.txt"])
        self.assertEqual(files["script.txt"].count(b"entry 1"), 1)
        self.assertIn(b"if (1)", files["script.txt"])
        self.assertNotIn(b"Undecoded", files["script.txt"])

    def test_sct_rejects_wrong_extension_and_out_of_range_tables(self):
        parts = make_sct()
        source = b"".join(parts)
        self.run_driver("script.bin", source)
        for offset, value in ((12, 0xFFFFFFFF), (len(parts[0]) + len(parts[1]), 0xFFFFFFFF),
                              (len(source) - 4, 0x80000003)):
            with self.subTest(offset=offset):
                malformed = bytearray(source)
                struct.pack_into("<I", malformed, offset, value)
                self.run_driver("bad.sct", malformed)
        self.run_driver("bad.sct", source[:-1])

    def test_large_sct_keeps_binary_sections_available(self):
        data = bytes(1024 * 1024)
        source = b"".join(sct_parts(sct_block(1, 2), words(0), data))
        files = self.run_driver("large.sct", source, "SILVERSCT")
        self.assertEqual(files["data.bin"], data)
        self.assertIn(b"exceeds the disassembly size limit", files["script.txt"])

    def test_anm_decodes_float_and_fixed_tracks_and_reconstructs_the_source(self):
        for fixed in (False, True):
            with self.subTest(fixed=fixed):
                parts = make_anm(fixed=fixed)
                files = self.run_driver("motion.ANM", b"".join(parts), "SILVERANM")
                self.assertEqual(tuple(files[name] for name in ("header.bin", "track-offsets.bin", "keyframes.bin")), parts)
                self.assertIn(b"16.16 fixed point" if fixed else b"IEEE float", files["animation.txt"])
                self.assertIn(b"Frame count\t5", files["animation.txt"])
                self.assertIn(b"Loop flag\t1", files["animation.txt"])
                self.assertEqual(list(csv.reader(files["translation.csv"].decode().splitlines()))[1:],
                                 [["0", "1", "0", "1.5", "-2", "0"], ["0", "1", "5", "0", "4", "2"]])
                self.assertIn(b"0,1,0,1,0,0,90,0.5,0,0,0.875\n", files["rotation.csv"])
                self.assertIn(b"0,1,5,1,1,1\n", files["scale.csv"])
                self.assertRegex(files["animation.txt"], rb"Keyframes +68 +96\n")
                self.assertRegex(files["decoded/track-offsets.txt"], rb"translation +0 +1 +2 +128 +60\n")
                self.assertRegex(files["decoded/track-offsets.txt"], rb"rotation +0 +1 +1 +88 +20\n")
                preview = files["decoded/keyframes.txt"]
                self.assertIn(b"Translation\n\nTrack 0, node 1", preview)
                self.assertRegex(preview, rb"0 +90 +\(1, 0, 0\)\n")
                self.assertIn(b"Quaternion    (0.5, 0, 0, 0.875)", preview)

    def test_anm_aliases_and_extensionless_animations(self):
        source = b"".join(make_anm())
        original = self.run_driver("motion.anm", source, "SILVERANM")
        for name in ("motion.AN2", "l", "y"):
            self.assertEqual(self.run_driver(name, source, "SILVERANM"), original)
        self.run_driver("motion.bin", source)
        self.run_driver("y", source[:-1])

    def test_anm_empty_and_unresolved_encoding(self):
        files = self.run_driver("empty.anm", b"".join(make_anm(empty=True)), "SILVERANM")
        self.assertEqual(set(files), {"animation.txt", "header.bin", "track-offsets.bin", "keyframes.bin",
                                     "decoded/track-offsets.txt", "decoded/keyframes.txt"})
        self.assertIn(b"translation tracks\t0", files["animation.txt"])
        self.assertIn(b"No tracks.", files["decoded/track-offsets.txt"])
        self.assertIn(b"No keyframes.", files["decoded/keyframes.txt"])
        files = self.run_driver("mixed.anm", b"".join(make_anm(mixed=True)), "SILVERANM")
        self.assertIn(b"shown in hex", files["animation.txt"])
        self.assertIn(b"0,1,5,0x00010000,0x3f800000,0x3f800000\n", files["scale.csv"])
        self.assertIn(b"shown in hex", files["decoded/keyframes.txt"])

    def test_anm_preserves_frame_major_records_and_unused_track_bytes(self):
        header = words(0, 2, 20, 6, 0)
        node = bytes((1,)) + struct.pack("<9i", 0x10000, -0x8000, 0, 1, 0, 0, 0, 0, 0)
        frames = words(0, 1, 2, 3, 4, 5, 6, 7) + node + bytes(37 * 19) + words(5) + bytes(768)
        files = self.run_driver("frame-major.anm", header + frames, "SILVERANM")
        self.assertEqual(files["header.bin"], header)
        self.assertEqual(files["keyframes.bin"], frames)
        self.assertEqual(files["frames.csv"], b"frame,file_offset\n0,20\n5,792\n")
        self.assertIn(b"0,24,1,2,3,4,5,6,7\n", files["frame-prefixes.csv"])
        self.assertIn(b"0,0,52,1,1,-0.5,0,1.52587891e-05,0,0,0,0,0\n", files["frame-records.csv"])
        self.assertEqual(len(files["frame-records.csv"].splitlines()), 41)
        self.run_driver("bad.anm", header + frames[:-1])
        self.run_driver("bad.anm", header + frames[:772] * 2)

        header, directory, keys = make_anm()
        keys = keys[:3] + b"X" + keys[4:]
        files = self.run_driver("track-flags.anm", header + directory + keys, "SILVERANM")
        self.assertIn(b"0,1,5,1,1,1", files["scale.csv"])

    def test_anm_rejects_invalid_track_bounds_and_frames(self):
        parts = make_anm()
        source = b"".join(parts)
        self.run_driver("wrong.bin", source)
        self.run_driver("short.anm", source[:-1])
        self.run_driver("empty.anm", bytes(56))
        for offset, value in ((56, 0xffffffff), (56, 0), (20, 0xffffffff), (36, 1),
                              (12, 0), (72, 6), (len(source) - 16, 0)):
            with self.subTest(offset=offset):
                invalid = bytearray(source)
                struct.pack_into("<I", invalid, offset, value)
                self.run_driver("damaged.anm", invalid)

    def test_as_exports_geometry_and_source_with_optional_uvs(self):
        for mapped in (False, True):
            with self.subTest(mapped=mapped):
                source = make_as(mapped)
                files = self.run_driver("shape.AS", source, "SILVERAS")
                obj = files["shape.obj"]
                self.assertEqual(files["shape.txt"], source)
                self.assertIn(b"# Original origin (Z-up): 1 2 3\n", obj)
                self.assertIn(b"o Test part\nv 1 3 -2\n", obj)
                self.assertIn(b"usemtl Test surface\n", obj)
                if mapped:
                    self.assertIn(b"vt 0.25 0.5\n", obj)
                    self.assertIn(b"s 1\nf 1/1 2/2 3/3\n", obj)
                else:
                    self.assertNotIn(b"vt ", obj)
                    self.assertIn(b"f 1 2 3\n", obj)

        source = make_as().replace(b"Smoothing: 1", b"Smoothing: 1, 2")
        files = self.run_driver("shape.as", source, "SILVERAS")
        self.assertIn(b"# Source smoothing groups: 1, 2\ns off\n", files["shape.obj"])

    def test_as_rejects_unrelated_scripts_and_invalid_geometry(self):
        source = make_as()
        for invalid in (b"package { class Script {} }", source.replace(b"B:1", b"B:3"),
                        source.replace(b"X:1", b"X:nan"), source.replace(b" U:0.25", b""),
                        source.replace(b"Vertex 1:", b"Vertex 4:"), source.replace(b'Named object: "', b'Named object: '),
                        source + b"unexpected line"):
            self.run_driver("bad.as", invalid)

    def test_s3d_exports_mesh_and_separates_deformation(self):
        parts = make_s3d()
        files = self.run_driver("shape.S3D", b"".join(parts), "SILVERS3D")
        self.assertEqual((files["mesh.bin"], files["deformation.bin"]), parts)
        self.assertEqual(files["shape.obj"], b"v 0 0 0\nv 0 -1 0\nv 1.5 0 0\nf 1 2 3\n")
        self.assertIn(b"Mesh ID\t125", files["shape.txt"])
        self.assertIn(b"Vertex count\t4", files["shape.txt"])
        self.assertIn(b"Word array counts\t1, 0, 1", files["shape.txt"])
        report = files["deformation.txt"]
        first_block = len(parts[0]) + 68
        self.assertIn(b"Table 1 (1 values)\n0\t1.5\n\nTable 2 (0 values)", report)
        self.assertIn(b"Table 3 (1 values)\n0\t-0.5", report)
        self.assertIn(f"{first_block}\t0x00000011\t17".encode(), report)
        self.assertIn(f"{first_block + 4}\t0xffffffff\t-1".encode(), report)
        self.assertIn(f"Trailing bytes at {first_block + 8} (hex) 01 02".encode(), report)
        self.assertIn(f"{first_block + 10}\t0x0000001f\t31".encode(), report)
        files = self.run_driver("empty.s3d", b"".join(make_s3d(empty=True, blocks=(b"", b""))), "SILVERS3D")
        self.assertNotIn("empty.obj", files)
        self.assertEqual(files["deformation.txt"].count(b"Byte size\t0\n"), 2)

    def test_s3d_rejects_invalid_geometry_and_deformation_lengths(self):
        parts = make_s3d()
        source = b"".join(parts)
        self.run_driver("wrong.bin", source)
        self.run_driver("short.s3d", source[:-1])
        self.run_driver("tiny.s3d", source[:20])
        self.run_driver("vertex.s3d", b"".join(make_s3d(vertex=3)))
        for offset, value in ((4, 1), (16, 0xffffffff), (len(parts[0]) + 16, 0xffffffff)):
            invalid = bytearray(source)
            struct.pack_into("<I", invalid, offset, value)
            self.run_driver("damaged.s3d", invalid)


if __name__ == "__main__":
    PLUGIN, CLI = (str(Path(arg).resolve()) for arg in sys.argv[1:3])
    unittest.main(argv=[sys.argv[0]])
