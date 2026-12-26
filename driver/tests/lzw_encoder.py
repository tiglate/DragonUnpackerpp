# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at http://mozilla.org/MPL/2.0/.
"""Encoder of the LZW variant of Vietcong (the format is described in driver/cpp/src/codecs/Unlzw.h), for the fixtures and tests."""

CLEAR = 256
FIRST_ENTRY = 257


def codes_of(data, clear_every=0):
    """The codes of the data, with a clear after each clear_every codes (0: never)"""
    table, since_clear, current = {}, 0, b""
    for value in data:
        extended = current + bytes([value])
        if len(extended) == 1 or extended in table:
            current = extended
            continue
        yield table[current] if len(current) > 1 else current[0]
        table[extended] = FIRST_ENTRY + since_clear
        since_clear += 1
        current = bytes([value])
        if clear_every and since_clear == clear_every:
            yield CLEAR
            table, since_clear = {}, 0
    if current:
        yield table[current] if len(current) > 1 else current[0]


def pack_codes(codes):
    out, acc, bits = bytearray(), 0, 0
    width, since_clear = 9, 0
    for code in codes:
        acc |= code << bits
        bits += width
        if code == CLEAR:
            bits = (bits + 7) // 8 * 8
            width, since_clear = 9, 0
        else:
            since_clear += 1
            # the reader has one entry less than codes: the first code adds none
            if (FIRST_ENTRY + since_clear - 1 + 1) >> width:
                width += 1
        while bits >= 8:
            out.append(acc & 255)
            acc >>= 8
            bits -= 8
    if bits:
        out.append(acc & 255)
    return bytes(out)


def compress(data, clear_every=0):
    return pack_codes(codes_of(data, clear_every))
