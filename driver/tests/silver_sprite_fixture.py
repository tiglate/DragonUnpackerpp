"""Small synthetic sprite banks with the file layout used by Silver."""

import struct


def make_sprite(kind, frame, commands=()):
    header = struct.pack("<6I", 11, kind, 1, 0, bool(commands), 0)
    descriptor = struct.pack("<3I2i", len(frame), 3, 2, -2, 1)
    animation = b""
    if commands:
        animation = struct.pack("<6I", 0, 1, 4, len(commands), 0, 0)
        animation += struct.pack(f"<{len(commands)}i", *commands)
    payload = header + descriptor + animation + struct.pack("<I", len(frame)) + frame
    return struct.pack("<I", len(payload)) + payload


def indexed_sprite():
    rows = b"\x04\x00\xff\x02\x01\x00\x04\x00\x03\x02\x01\x02"
    commands = (0, -7, -1, 5, -2, 123, -3, -5, -100, -6, -4)
    return make_sprite(0, struct.pack("<HH", 3, 2) + rows, commands)
