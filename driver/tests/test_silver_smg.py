"""Exercise Silver indexed animations through the driver ABI."""

import ctypes
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest


def packed_block(data):
    """An LZ4 block consisting of one literal run."""
    header = bytearray((min(15, len(data)) << 4,))
    if len(data) >= 15:
        count, remainder = divmod(len(data) - 15, 255)
        header.extend(bytes((255,)) * count)
        header.append(remainder)
    packed = header + data
    return struct.pack("<I", len(packed)) + packed


def fixture():
    palette = bytes((0, 0, 0, 255, 200, 100)) + bytes(762)
    palette_delta = bytes((0, 0, 0, 2, 40, 100)) + bytes(762)
    pixels = bytes((255, 1, 0, 2, 1, 255))
    pixel_delta = bytes((2, 0, 1, 255, 1, 2))
    first = packed_block(palette) + packed_block(pixels)
    second = packed_block(palette_delta) + packed_block(pixel_delta)
    loop = packed_block(bytes(768)) + packed_block(bytes(6))
    return struct.pack("<4I", 3, 2, 2, 1), first, second, loop


class SilverSmg(unittest.TestCase):
    def setUp(self):
        workspace = tempfile.TemporaryDirectory()
        self.addCleanup(workspace.cleanup)
        self.path = Path(workspace.name) / "sample.smg"
        self.out = self.path.parent / "out"
        self.out.mkdir()

    def extract(self, expect=True):
        result = subprocess.run([CLI, PLUGIN, self.path, "all", self.out], capture_output=True, text=True, timeout=10)
        if not expect:
            self.assertNotEqual(result.returncode, 0)
            return {}
        self.assertEqual(result.returncode, 0, result.stderr)
        metadata, *rows = result.stdout.splitlines()
        self.assertEqual(metadata, f"#SILVERSMG\t{len(rows)}")
        return {name: (self.out / (i + "_" + name.rsplit("/", 1)[-1])).read_bytes()
                for i, _, _, _, name in (row.split("\t") for row in rows)}

    def test_indexed_frames_deltas_loop_and_raw_chunks(self):
        parts = fixture()
        self.path.write_bytes(b"".join(parts))
        output = self.extract()
        self.assertIn(b"3 x 2", output["animation.txt"])
        self.assertIn(b"Extra loop frame\tPresent", output["animation.txt"])
        self.assertEqual(output["chunks/header.bin"], parts[0])
        for tag, raw in zip(("frame-0000", "frame-0001", "loop-frame"), parts[1:]):
            self.assertEqual(output[f"chunks/{tag}.bin"], raw)
        first = output["frames/frame-0000.tga"]
        second = output["frames/frame-0001.tga"]
        self.assertEqual(first[:18], bytes.fromhex("000101000000011800000000030002000820"))
        self.assertEqual(first[21:24], bytes((100, 200, 255)))
        self.assertEqual(second[21:24], bytes((200, 240, 1)))
        self.assertEqual(first[786:], bytes((255, 1, 0, 2, 1, 255)))
        self.assertEqual(second[786:], bytes((1, 1, 1, 1, 2, 1)))
        self.assertEqual(output["frames/loop-frame.tga"], second)
        self.assertIn(b"frame,palette_offset,palette_size,pixels_offset,pixels_size\n0,20,", output["frames.csv"])

    def test_missing_declared_loop_frame_still_exposes_primary_frames(self):
        self.path.write_bytes(b"".join(fixture()[:-1]))
        output = self.extract()
        self.assertIn(b"Declared, absent at end of file", output["animation.txt"])
        self.assertNotIn("frames/loop-frame.tga", output)

    def test_without_loop_frame(self):
        _, first, *_ = fixture()
        self.path.write_bytes(struct.pack("<4I", 3, 2, 1, 0) + first)
        self.assertIn(b"Extra loop frame\tNot declared", self.extract()["animation.txt"])

    def test_invalid_headers_and_truncated_blocks(self):
        header, first, second, loop = fixture()
        bad = (header[:12], struct.pack("<4I", 0, 2, 1, 0) + first,
               struct.pack("<4I", 3, 2, 1, 2) + first,
               struct.pack("<4I", 3, 2, 0xffffffff, 0) + first,
               header + first + second + loop[:-1], header + first + second + loop + bytes(1),
               header + struct.pack("<I", 0xffffffff) + first, header + first + second + bytes(3))
        for sample in bad:
            self.path.write_bytes(sample)
            self.extract(expect=False)

    def test_rewind_and_return_to_a_frame_on_same_open_archive(self):
        self.path.write_bytes(b"".join(fixture()))
        driver = ctypes.CDLL(PLUGIN)
        handle = ctypes.c_void_p()
        callback = ctypes.CFUNCTYPE(ctypes.c_int64, ctypes.c_void_p, ctypes.c_void_p, ctypes.c_int64)
        driver.Dudi7_Open.argtypes = [ctypes.c_char_p, ctypes.c_int32, ctypes.POINTER(ctypes.c_void_p)]
        driver.Dudi7_Extract.argtypes = [ctypes.c_void_p, ctypes.c_int64, callback, ctypes.c_void_p]
        driver.Dudi7_Close.argtypes = [ctypes.c_void_p]
        self.assertEqual(driver.Dudi7_Open(bytes(self.path), 0, ctypes.byref(handle)), 0)
        self.addCleanup(driver.Dudi7_Close, handle)
        for index, expected in ((3, 1), (2, 255), (3, 1), (3, 1)):
            chunks = []

            @callback
            def write(_, data, length):
                chunks.append(ctypes.string_at(data, length))
                return length

            self.assertEqual(driver.Dudi7_Extract(handle, index, write, None), 0)
            self.assertEqual(b"".join(chunks)[786], expected)

    def test_corrupt_pixel_delta_can_still_be_extracted_raw(self):
        _, first, *_ = fixture()
        source = struct.pack("<4I", 3, 2, 1, 0) + first[:-11] + struct.pack("<I", 7) + bytes(7)
        self.path.write_bytes(source)
        result = subprocess.run([CLI, PLUGIN, self.path, "all", self.out], capture_output=True, text=True, timeout=10)
        self.assertIn("Invalid LZ4 delta", result.stderr)
        self.assertEqual((self.out / "4_frame-0000.bin").read_bytes(), source[16:])


if __name__ == "__main__":
    PLUGIN, CLI = (str(Path(arg).resolve()) for arg in sys.argv[1:3])
    unittest.main(argv=[sys.argv[0]])
