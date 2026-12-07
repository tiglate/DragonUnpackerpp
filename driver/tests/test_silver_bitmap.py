"""Exercise Silver's standalone bitmap and level-variant support through the driver."""

from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest

from silver_level_fixture import make_level, rnc_literals, words
from test_silver import png_pixels


class SilverBitmapTests(unittest.TestCase):
    def run_driver(self, name, data, expected_format="SILVERBITMAP"):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            source = root / name
            output = root / "output"
            output.mkdir()
            source.write_bytes(data)
            result = subprocess.run([CLI, PLUGIN, source, "all", output], capture_output=True, text=True, timeout=10)
            if expected_format is None:
                self.assertNotEqual(result.returncode, 0, result.stdout)
                return {}
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(result.stderr, "")
            header, *rows = result.stdout.splitlines()
            self.assertEqual(header, f"#{expected_format}\t{len(rows)}")
            files = {}
            for row in rows:
                index, _, size, _, path = row.split("\t")
                content = (output / (index + "_" + path.rsplit("/", 1)[-1])).read_bytes()
                self.assertEqual(len(content), int(size), path)
                files[path] = content
            return files

    def check_bitmap(self, files, header, palette, pixels, stored):
        self.assertEqual(files["chunks/header.bin"], header)
        self.assertEqual(files["chunks/palette.bin"], palette)
        self.assertEqual(files["chunks/pixels.bin" if pixels == stored else "chunks/pixel-stream.bin"], stored)
        self.assertEqual(png_pixels(files["bitmap.png"]), (2, 2, bytes((10, 20, 30, 100, 110, 120, 100, 110, 120, 10, 20, 30))))
        self.assertEqual(png_pixels(files["palette.png"])[:2], (256, 256))
        self.assertIn(b"Dimensions\t2 x 2 pixels", files["bitmap.txt"])
        self.assertIn(b"Row stride\t3 bytes", files["bitmap.txt"])
        self.assertIn(b"24\tPixel pointer slot\t0x00000000", files["bitmap.txt"])

    def test_raw_and_extensionless_layout(self):
        header, palette, pixels = make_level()[:3]
        for name in ("map.RAW", "credits"):
            with self.subTest(name=name):
                files = self.run_driver(name, header + palette + pixels)
                self.check_bitmap(files, header, palette, pixels, pixels)
                self.assertIn(b"Pixel encoding\tUncompressed", files["bitmap.txt"])
                self.assertNotIn("indices.bin", files)

    def test_alt_preserves_rnc_stream_and_decodes_indices(self):
        header, palette, pixels = make_level()[:3]
        packed = rnc_literals(pixels)
        files = self.run_driver("bridge.alt", header + palette + packed)
        self.check_bitmap(files, header, palette, pixels, packed)
        self.assertEqual(files["indices.bin"], pixels)
        self.assertIn(b"Pixel encoding\tRNC method 1", files["bitmap.txt"])
        self.assertIn(b"Packed CRC-16", files["bitmap.txt"])
        self.run_driver("bad.alt", header + palette + packed[:-1] + bytes([packed[-1] ^ 1]), None)

    def test_bitmap_rejects_malformed_layout(self):
        header, palette, pixels = make_level()[:3]
        source = header + palette + pixels
        for name, data in (
            ("unrelated.bin", source),
            ("truncated.raw", source[:-1]),
            ("empty.raw", header + palette),
            ("bad-image.raw", words(1) + source[4:]),
            ("bad-image.raw", source[:20] + words(1) + source[24:]),
            ("bad-image.raw", source[:12] + words(2) + source[16:]),
            ("wrong-size.alt", header + palette + rnc_literals(pixels + b"x")),
            ("trailing.alt", header + palette + rnc_literals(pixels) + b"x"),
        ):
            with self.subTest(name=name, size=len(data)):
                self.run_driver(name, data, None)

    def test_backup_variants_decode_silver_levels_without_changing_generic_rnc(self):
        level = b"".join(struct.pack("<I", len(part)) + part for part in make_level())
        packed = rnc_literals(level)
        for name in ("rep1.bak", "subarch.new", "subarch.old"):
            with self.subTest(name=name):
                files = self.run_driver(name, packed, "SILVERPAK")
                self.assertEqual(files[Path(name).stem + ".bin"], level)
                self.assertEqual(png_pixels(files["background.png"])[:2], (2, 2))
        payload = b"Not a Silver package"
        generic = self.run_driver("other.bak", rnc_literals(payload), "RNC1")
        self.assertEqual(generic, {"other.bin": payload})


if __name__ == "__main__":
    if len(sys.argv) != 3:
        raise SystemExit(f"Usage: {sys.argv[0]} <driver plugin> <dudi7cli>")
    PLUGIN, CLI = (Path(arg).resolve() for arg in sys.argv[1:])
    unittest.main(argv=sys.argv[:1])
