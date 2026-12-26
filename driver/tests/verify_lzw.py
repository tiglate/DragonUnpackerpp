#!/usr/bin/env python3
# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at http://mozilla.org/MPL/2.0/.
"""LZW decoder of the Vietcong archives (.cbf) against lzw_encoder.py: verify_lzw.py PLUGIN CLI

One archive with a file per case (repetitions, a code that is its own entry, clears, codes of more than 16 bits, several chunks,
damaged data), extracted with dudi7cli and compared byte by byte."""
import os
import random
import struct
import subprocess
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from lzw_encoder import compress, pack_codes


def archive(files):
    """[(name, size, chunks)] with chunks = [(unpacked size, packed bytes)]"""
    body, directory = b"", b""
    for name, size, chunks in files:
        data = b"".join(b"[..]" + struct.pack("<ii", len(packed), unpacked) + packed for unpacked, packed in chunks)
        directory += struct.pack("<qiqqiii", 64 + len(body), 0, 0, size, len(data), 1, 0x24) + name.encode() + b"\0"
        body += data
    offset = 64 + len(body)
    head = b"BIGF\0ZBL" + struct.pack("<qiqq", offset + len(directory), len(files), offset, len(directory)) + bytes(28)
    return head + body + directory


def main():
    plugin, cli = sys.argv[1:3]
    rnd = random.Random(1)
    text = b"".join(rnd.choice([b"alpha ", b"beta ", b"gamma\n", b"delta,"]) for _ in range(40000))
    noise = rnd.randbytes(200000)
    cases = []

    def case(name, data, clear_every=0):
        cases.append((name, data, [(len(data), compress(data, clear_every))]))

    case("one_byte", b"A")
    case("run", b"a" * 100000)  # nearly every code is the entry that it adds itself
    case("pairs", b"ab" * 5000)
    case("text", text)
    case("noise", noise)  # the most codes: 17 bits and more
    for count in (253, 254, 255, 256, 257, 765, 766, 767, 768, 769):  # around the changes of width
        case("width_%d" % count, noise[:count])
    for every in (1, 2, 3, 7, 8, 255, 256, 1000, 5000):
        case("clear_%d" % every, text[:60000], every)
    chunks = [text[i:i + 32768] for i in range(0, len(text), 32768)]
    cases.append(("chunks", text, [(len(c), compress(c)) for c in chunks]))
    cases.append(("clear_first", b"XYZ", [(3, pack_codes([256, 256, 88, 89, 90]))]))
    # damaged data: what was decoded before, then the zeros of the buffer
    cases.append(("bad_code", b"AB" + bytes(8), [(10, pack_codes([65, 66, 300, 67]))]))
    cases.append(("bad_first_code", bytes(4), [(4, pack_codes([257, 67]))]))
    cases.append(("cut", b"AB" + bytes(98), [(100, pack_codes([65, 66]))]))
    cases.append(("too_long", b"abab", [(4, compress(b"ab" * 50))]))
    cases.append(("no_data", bytes(5), [(5, b"")]))

    with tempfile.TemporaryDirectory() as directory:
        path, out = os.path.join(directory, "lzw.cbf"), os.path.join(directory, "out")
        os.mkdir(out)
        with open(path, "wb") as f:
            f.write(archive([(name, len(data), chunks) for name, data, chunks in cases]))
        subprocess.run([cli, plugin, path, "0-%d" % (len(cases) - 1), out], check=True, stdout=subprocess.DEVNULL)
        bad = []
        for index, (name, data, _) in enumerate(cases):
            with open(os.path.join(out, "%d_%s" % (index, name)), "rb") as f:
                if f.read() != data:
                    bad.append(name)
    print("Vietcong LZW: %d/%d OK" % (len(cases) - len(bad), len(cases)))
    if bad:
        sys.exit("wrong data: " + ", ".join(bad))


if __name__ == "__main__":
    main()
