"""Synthetic Silver level data and a literal-only RNC method-1 writer for tests."""

import struct


def words(*values):
    return struct.pack(f"<{len(values)}I", *values)


def rnc_literals(data):
    """Make a method-1 stream using only literal blocks and one Huffman leaf per block."""
    packed = bytearray()
    bit = 16
    word = 0

    def bits(value, count):
        nonlocal bit, word
        for i in range(count):
            if bit == 16:
                word = len(packed)
                packed.extend(b"\0\0")
                bit = 0
            packed[word + bit // 8] |= ((value >> i) & 1) << (bit % 8)
            bit += 1

    def crc(payload):
        result = 0
        for value in payload:
            result ^= value
            for _ in range(8):
                result = (result >> 1) ^ (0xa001 if result & 1 else 0)
        return result

    bits(0, 2)
    for start in range(0, len(data), 16000):
        literal = data[start:start + 16000]
        symbol = len(literal).bit_length() if len(literal) > 1 else len(literal)
        bits(symbol + 1, 5)
        for leaf in range(symbol + 1):
            bits(int(leaf == symbol), 4)
        bits(0, 10)
        bits(1, 16)
        bits(0, 1)
        if symbol > 1:
            bits(len(literal), symbol - 1)
        packed.extend(literal)
    return struct.pack(">4sIIHHBB", b"RNC\x01", len(data), len(packed), crc(data), crc(packed), 0, 1) + packed


def make_level(with_face=True):
    bitmap = words(0, 2, 2, 1, 6, 3, 0, 0, 0, 0, 0)
    palette = bytes((0, 0, 0, 10, 20, 30, 100, 110, 120)) + bytes(759)
    pixels = bytes((1, 2, 255, 2, 1, 255))
    mask = struct.pack("<hh", -1, 0) + bytes((254, 30, 1, 254, 29)) + bytes((32,)) * 30
    depth_list = words(1, 0x10000, 0)
    grid = words(1, 1, 32, 256, 0, 0, 0, 1) + bytes(20)
    grid += words(8, 0, len(depth_list), 2 * len(depth_list)) + depth_list * 2 + words(len(mask)) + mask
    geometry = bytearray(0x46c)
    if with_face:
        struct.pack_into("<I", geometry, 0x20, 2)
        struct.pack_into("<I", geometry, 0x430, 6)
        face = bytearray(48)
        struct.pack_into("<H", face, 44, 3)
        boundary = face.copy()
        boundary[37] = 0x11
        geometry += words(6) + struct.pack("<6H", 3, 4, 5, 0, 1, 2) + words(0) + boundary + face + words(0)
        geometry += struct.pack("<18f", 0, 0, 0, 1, 0, 0, 0, 2, 0, 12, 0, 0, 12, 30, 0, 12, 0, 30)
    else:
        geometry += words(0, 0, 0)
    camera = struct.pack("<11f", 24, 1, 2, 3, 4, 5, 6, 7, 0, 1000, 45) + bytes(68)
    colors = bytes((0, 1, 2)) + bytes(64**3 - 3)
    return [bitmap, palette, pixels, grid, geometry, camera, colors]
