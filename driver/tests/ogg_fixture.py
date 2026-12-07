"""Minimal synthetic Ogg pages used to exercise structural parsing."""

import struct


def page(serial, sequence, flags, granule, packets):
    data = b"".join(packets)
    lengths = bytes(map(len, packets))
    return struct.pack("<4sBBqIIIB", b"OggS", 0, flags, granule, serial, sequence, 0, len(lengths)) + lengths + data


def media(video=False):
    vorbis = b"\x01vorbis" + struct.pack("<IBIiiiBB", 0, 2, 44100, 0, 80000, 0, 0x88, 1)
    tags = b"\x03vorbis" + struct.pack("<I", 4) + b"test" + struct.pack("<II", 1, 10) + b"TITLE=Demo" + b"\x01"
    audio_begin = page(9, 0, 2, 0, [vorbis])
    audio_end = page(9, 1, 4, 44100, [tags, bytes(5)])
    if not video:
        return audio_begin + audio_end
    theora = bytearray(b"\x80theora" + bytes(35))
    theora[14:20] = bytes((0, 2, 128, 0, 0, 224))
    struct.pack_into(">II", theora, 22, 25, 1)
    return page(4, 0, 2, 0, [theora]) + audio_begin + page(4, 1, 4, 25, [bytes(4)]) + audio_end
