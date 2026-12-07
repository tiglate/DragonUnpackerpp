"""Exercise Ogg and Windows shortcut extraction through the driver."""

import struct
import sys
import unittest

from ogg_fixture import media
import test_silver


class MediaFormats(test_silver.SilverFormats):
    def test_standalone_media(self):
        for name, video in (("audio.ogg", False), ("video.ogv", True)):
            original = media(video)
            files = self.run_driver(name, original, "OGGMEDIA")
            self.assertEqual(files[name], original)
            for text in (b"Codec\tVorbis", b"Channels\t2", b"Sample rate\t44100", b"Comment\tTITLE=Demo"):
                self.assertIn(text, files["streams.txt"])
            self.assertEqual(len(files["pages.csv"].splitlines()), 5 if video else 3)
            if video:
                self.assertIn(b"Codec\tTheora\nPicture\t640 x 224\nFrame rate\t25/1", files["streams.txt"])
            self.run_driver(name, original[:-1])

    def test_shortcut_network_and_relative_paths(self):
        header = bytes.fromhex("4c0000000114020000000000c000000000000046") + struct.pack("<I", 0x8b) + bytes(52)
        items = struct.pack("<HHBH", 5, 3, 0x31, 0)
        share = b"\\\\example\\archive\0"
        device = b"R:\0"
        network = struct.pack("<5I", 20 + len(share) + len(device), 3, 20, 20 + len(share), 0x20000) + share + device
        suffix = b"folder\0"
        info = struct.pack("<7I", 28 + len(network) + len(suffix), 28, 2, 0, 0, 28, 28 + len(network)) + network + suffix
        relative = struct.pack("<H", 1) + ".".encode("utf-16-le")
        extra = struct.pack("<4I", 12, 0xa0000055, 9, 0)
        source = header + items + info + relative + extra
        files = self.run_driver("shortcut.lnk", source, "SHELLLINK")
        self.assertEqual(b"".join(data for name, data in files.items() if name.endswith(".bin")), source)
        for row in (b"Network share\t\\\\example\\archive", b"Network device\tR:", b"Path suffix\tfolder",
                    b"Relative path\t.", b"78\t3\t49", b"Extra block\t2684354645\t12 bytes"):
            self.assertIn(row, files["shortcut.txt"])
        for bad in (source[:-1], header + bytes(4), source + bytes(1)):
            self.run_driver("broken.lnk", bad)


if __name__ == "__main__":
    test_silver.PLUGIN, test_silver.CLI = sys.argv[1:3]
    suite = unittest.TestSuite((MediaFormats("test_standalone_media"), MediaFormats("test_shortcut_network_and_relative_paths")))
    raise SystemExit(not unittest.TextTestRunner(verbosity=2).run(suite).wasSuccessful())
