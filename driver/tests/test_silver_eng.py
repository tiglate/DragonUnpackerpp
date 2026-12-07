"""Exercise Silver dialogue and text companion files through the driver ABI."""

from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest


def words(*values):
    return struct.pack(f"<{len(values)}I", *values)


def encode(plain):
    return bytes(value ^ ((0x52 + 0x54 * offset) & 0xff) for offset, value in enumerate(plain))


def dialogue_fixture():
    events = words(2, 0, 0, 0, 0, 1) + b"EVENT\0STATE1\0TALK\0TALK\0"
    conversations = words(2, 0, 0, 0, 0) + b"TALK\0GREETING\0FOLLOWUP\0"
    lines = (b"GREETING\0DAVID\0RED\0wave\0Hello\xe9\rnext line\fNext page\0"
             b"FOLLOWUP\0VIVIENNE\0BLUE2\0\0All done!\x01\0")
    size = 32 + len(events) + len(conversations) + len(lines)
    return words(size, 1, 1, 2, 1, 0, 0, 0), events, conversations, lines


class SilverDialogue(unittest.TestCase):
    def extract(self, name, source, expected_format=None):
        with tempfile.TemporaryDirectory() as workspace:
            path = Path(workspace) / name
            path.write_bytes(source)
            output = path.parent / "out"
            output.mkdir()
            result = subprocess.run([CLI, PLUGIN, path, "all", output], capture_output=True, text=True, timeout=10)
            if expected_format is None:
                self.assertNotEqual(result.returncode, 0)
                return {}
            self.assertEqual(result.returncode, 0, result.stderr)
            header, *entries = result.stdout.splitlines()
            self.assertEqual(header, f"#{expected_format}\t{len(entries)}")
            files = {}
            for line in entries:
                index, _, length, _, filename = line.split("\t")
                data = (output / (index + "_" + filename.rsplit("/", 1)[-1])).read_bytes()
                self.assertEqual(len(data), int(length))
                files[filename] = data
            return files

    def test_dialogue_returns_all_groups_text_and_deobfuscated_bytes(self):
        parts = dialogue_fixture()
        plain = b"".join(parts)
        files = self.extract("speech.ENG", encode(plain), "SILVERENG")
        self.assertIn(b"System font flag\t1", files["header.txt"])
        self.assertIn(b"Name\tEVENT\nCondition\tSTATE1", files["events.txt"])
        self.assertIn(b"Conversation references\n0\tTALK\n1\tTALK", files["events.txt"])
        self.assertIn(b"Line references\n0\tGREETING\n1\tFOLLOWUP", files["conversations.txt"])
        self.assertIn(b"Speaker\tDAVID\nColour token\tRED\nAnimation\twave", files["dialogue.txt"])
        self.assertIn("Helloé\nnext line\n[Page break]\nNext page".encode(), files["dialogue.txt"])
        self.assertIn(b"All done!\\x01", files["dialogue.txt"])
        self.assertEqual(files["deobfuscated.bin"], plain)
        for name, part in zip(("header", "events", "conversations", "lines"), parts):
            self.assertEqual(files[f"chunks/{name}.bin"], part)

    def test_dialogue_rejects_out_of_range_sections_or_missing_terminators(self):
        plain = b"".join(dialogue_fixture())
        self.extract("truncated.eng", encode(plain[:-1]))
        self.extract("short.eng", encode(plain[:30]))
        self.extract("wrong.txt", encode(plain))
        for offset, value in ((4, 0xffffffff), (8, 0xffffffff), (12, 0xffffffff), (32, 0xffffffff), (0, 1)):
            broken = bytearray(plain)
            struct.pack_into("<I", broken, offset, value)
            self.extract("broken.eng", encode(broken))
        self.extract("unterminated.eng", encode(plain[:-1] + b"x"))
        self.extract("extra.eng", encode(words(len(plain) + 1) + plain[4:] + b"x"))

    def test_empty_tables(self):
        header = words(32, 0, 0, 0, 0, 0, 0, 0)
        files = self.extract("empty.eng", encode(header), "SILVERENG")
        self.assertEqual(files["deobfuscated.bin"], header)
        self.assertEqual(files["chunks/events.bin"], b"")

    def test_text_companions(self):
        source = b"TEST_A.DSF\r\n1\r\nS001_000\r\n"
        for name, contents in (("level.snd", source), ("disk.1", b"!\r\n"), ("disk.2", b"!\r\n"),
                               ("language", b"English\r\n")):
            self.assertEqual(self.extract(name, contents, "PLAINTEXT"), {name: contents})
        self.extract("binary.snd", b"\0\xff\0")
        self.extract("other.1", b"longer\r\n")
        self.extract("other.2", b"abc")


if __name__ == "__main__":
    PLUGIN, CLI = (str(Path(arg).resolve()) for arg in sys.argv[1:3])
    unittest.main(argv=[sys.argv[0]])
