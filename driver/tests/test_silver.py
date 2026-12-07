"""Exercise Silver decoders through the driver ABI using generated fixtures."""

import base64
import json
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest
import zlib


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
            assert (depth, colors) == (8, 2)
        elif kind == b"IDAT":
            data += payload
        pos += 12 + size
    rows = zlib.decompress(data)
    stride = 1 + 3 * width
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


if __name__ == "__main__":
    PLUGIN, CLI = (str(Path(arg).resolve()) for arg in sys.argv[1:3])
    unittest.main(argv=[sys.argv[0]])
