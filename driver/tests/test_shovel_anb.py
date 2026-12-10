# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at http://mozilla.org/MPL/2.0/.

import json
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path


def fixture(distance=4, bad_frame=False):
    """An animation with one texture and two frames, using a wfLZ back-reference."""
    data = bytearray(struct.pack("<4sIIIQ", b"YCSN", 0, 1, 0, 0))

    def add(blob):
        data.extend(bytes((-len(data)) % 8))
        at = len(data)
        data.extend(blob)
        return at

    def node(kind, body=b""):
        return add(struct.pack("<IIQ", kind, 0, 0) + body)

    def children(at, *offsets):
        table = add(struct.pack(f"<{len(offsets)}Q", *offsets))
        struct.pack_into("<IQ", data, at + 4, len(offsets), table)

    root = node(0)
    animation = node(13, struct.pack("<IIIIQ", 1, 2, 1, 4294967295, 0))
    children(root, animation)
    sequence = node(12, struct.pack("<II", 987, 2))
    first = node(11, struct.pack("<If", 0, 0.25))
    second = node(11, struct.pack("<If", 1, 0.5))
    children(sequence, first, second)

    frame = node(10, bytes(16))
    empty_frame = node(10, bytes(16))
    empty_texture = node(1, struct.pack("<IIIIQ", 0, 0, 32, 0, 0))
    children(empty_frame, empty_texture)

    rgba = bytes((255, 32, 64, 255))
    commands = rgba + struct.pack("<HBB", distance, 8, 0) + bytes(4)
    stream = struct.pack("<4sIIHBB", b"WFLZ", len(commands), 16, 0, 0, 4) + commands
    stored = add(struct.pack("<II", 0xFFFFFF, len(stream)) + stream)
    texture = node(1, struct.pack("<IIIIQ", 2, 2, 32, 0, stored))
    children(frame, texture)
    children(animation, sequence, frame, len(data) + 0x100 if bad_frame else empty_frame)
    return bytes(data)


class ShovelAnbTests(unittest.TestCase):
    def extract(self, data, path):
        source = path / "test.anb"
        source.write_bytes(data)
        cmd = [CLI, PLUGIN, str(source), "0-9999", str(path)]
        return subprocess.run(cmd, text=True, capture_output=True, check=False)

    def test_animation_and_texture(self):
        for bad_frame in (False, True):
            with self.subTest(bad_frame=bad_frame), tempfile.TemporaryDirectory() as directory:
                path = Path(directory)
                data = fixture(bad_frame=bad_frame)
                result = self.extract(data, path)
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertEqual(result.stderr, "")
                self.assertTrue(result.stdout.startswith("#SHOVELANB\t3\n"))
                tga = (path / "0_frame_0.tga").read_bytes()
                self.assertEqual(tga[:18], struct.pack("<BBB9xHHBB", 0, 0, 2, 2, 2, 32, 0x28))
                self.assertEqual(tga[18:], bytes((64, 32, 255, 255)) * 4)
                animation = json.loads((path / "1_animation.json").read_text())
                self.assertTrue(animation["sharedTexture"])
                self.assertIsNone(animation["paletteIndex"])
                self.assertEqual(animation["textures"], [
                    {"frame": 0, "path": "textures/frame_0.tga", "width": 2, "height": 2}
                ])
                self.assertEqual(animation["sequences"][0]["frames"], [
                    {"frame": 0, "delay": 0.25}, {"frame": 1, "delay": 0.5}
                ])
                self.assertEqual((path / "2_test.anb").read_bytes(), data)

    def test_invalid_back_reference(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory)
            data = fixture(distance=5)
            result = self.extract(data, path)
            self.assertIn("Invalid wfLZ texture stream", result.stderr)
            self.assertEqual((path / "0_frame_0.tga").read_bytes(), b"")
            self.assertEqual((path / "2_test.anb").read_bytes(), data)

    def test_magic_without_valid_root(self):
        with tempfile.TemporaryDirectory() as directory:
            result = self.extract(b"YCSN\0" + bytes(79), Path(directory))
            self.assertNotEqual(result.returncode, 0, result.stdout)


if __name__ == "__main__":
    PLUGIN, CLI = sys.argv[1:]
    unittest.main(argv=[sys.argv[0]])
