# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at http://mozilla.org/MPL/2.0/.

"""Check CLI discovery and GUI extraction of an asset in a decoded entry."""

import gzip
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import zipfile
import zlib


def png_chunk(tag, data):
    return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data))


def run(app, directory, *arguments):
    result = subprocess.run([app, *arguments], cwd=directory, capture_output=True, timeout=30)
    if result.returncode != 0:
        raise RuntimeError(result.stderr.decode(errors="replace"))
    return result


def main(app):
    pixel = b"\0\x20\x40\x60\xff"
    image = (b"\x89PNG\r\n\x1a\n"
             + png_chunk(b"IHDR", struct.pack(">IIBBBBB", 1, 1, 8, 6, 0, 0, 0))
             + png_chunk(b"IDAT", zlib.compress(pixel))
             + png_chunk(b"IEND", b""))
    payload = b"Q" * 80 + image
    with tempfile.TemporaryDirectory(prefix="dup-rip-") as temporary:
        directory = Path(temporary)
        archive = directory / "pack.zip"
        with zipfile.ZipFile(archive, "w", compression=zipfile.ZIP_DEFLATED) as zip_file:
            zip_file.writestr("maps/mystery.bin", payload)
            zip_file.writestr("maps/cover.PNG", image)
        assert image not in archive.read_bytes()

        raw = run(app, directory, f"--hyperripper={archive}", "--rip-raw")
        assert b"PNG\t" not in raw.stdout, raw.stdout
        scan = run(app, directory, f"--hyperripper={archive}", "--rip-diagnostics")
        assert scan.stdout.count(b"PNG\t") == 1 and b"maps\\mystery.bin\\PNG@80.png" in scan.stdout, scan.stdout
        assert b"Archive driver opened ZIP" in scan.stderr, scan.stderr

        streams = directory / "streams.dat"
        streams.write_bytes(b"R" * 120 + gzip.compress(zlib.compress(payload)))
        deep = run(app, directory, f"--hyperripper={streams}", "--rip-deep", "--rip-diagnostics")
        assert b"gzip@120\\zlib@0\\PNG@80.png" in deep.stdout, deep.stdout
        assert b"2 streams decoded" in deep.stderr, deep.stderr

        output = directory / "output"
        run(app, directory, f"--settings={directory / 'settings.ini'}", f"--rip={archive}",
            f"--extract-all={output}", "--quit")
        extracted = [path for path in output.rglob("*") if path.is_file() and path.suffix.lower() == ".png"]
        assert sorted(path.name for path in extracted) == ["PNG@80.png", "cover.PNG"], extracted
        assert all(path.read_bytes() == image for path in extracted), extracted


if __name__ == "__main__":
    main(sys.argv[1])
