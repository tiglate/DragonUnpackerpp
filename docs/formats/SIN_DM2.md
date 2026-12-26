# SiN demo recordings (`.dm2`, protocol 4)

Worked out from the message parser of the game (`sin.exe` of SiN Gold, disassembled) and checked with its six demos.
Everything is little-endian. A file is a list of packets, each with an `int32` size, closed by a size of -1. A packet is a
list of messages: a byte with the type and its data, until the end of the packet. `string`: bytes up to a zero.

The driver writes `player.csv` (the player in each frame), `entities.csv` (a row when an entity appears, changes or goes
away) and `events.json` (all the other messages, with the frame before them; `null` before the first frame).

Units: *position* `int16` / 8; *angle* `int16` * 360 / 65536; *small angle* `int8` * 360 / 256; *fraction* `uint8` / 255.

## Messages

| Type | Data |
| ---: | --- |
| 3 | temporary effect: see below |
| 4, 6, 12, 16 | `string`: layout, console command (dialogue, overlays), command, centre print |
| 5 | inventory: `int16` count, then pairs of `int16` |
| 7 | nothing |
| 10 | sound: see below |
| 11 | print: `uint8` level, `string` |
| 13 | server data: `int32` protocol, `int32` count, `uint8` mode, `string` directory, `int16` player, `string` level |
| 14 | configuration string: `int16` number, `string` |
| 15 | baseline: an entity update from the initial state |
| 21 | frame |
| 24, 25 | one console, one surface |

8, 9, 17 (disconnect, reconnect, download) are not decoded: they are not in the demos. The game rejects the other types.

Configuration strings: 32 + n is the name of model n, 672 + n of sound n, 1184 + n of image n; 1440 light styles, 1696 items,
1952 players, 2208 the level.

## Frame

`int32` number, `int32` number of the frame that it completes (-1: none; the game keeps 16), `uint8`, `uint8` n and n bytes of
visible areas; then 18 and the player, 22 and consoles up to an `int16` 0, 23 and surfaces up to an `int16` -1, 19 and
entity updates up to the entity number 0.

## Player

`uint16` bits, then in this order: 1 movement type `uint8`; 2 position; 4 velocity (3 positions); 0x40 time `uint8`; 8 flags
`uint8`. If bit 7 of the flags is set, **also when they come from the earlier frame**, a `uint8` with their bits 8-15.
0x20 `uint16`: gravity (13 bits) and its axes (3 bits); 0x10 delta angles; 0x800 view offset `int8`, `int8`, `int16` / 4, in
the order of the gravity axes; 0x1000 view angles; 0x4000 kick angles, 3 `int8` / 4; 0x2000 music mood (low 4 bits) and
fallback mood; 0x80 gun offset and gun angles, 6 `int8` / 4 (which is which is assumed); 0x100 blend, 4 fractions; 0x200
field of view `uint8`; 0x400 render flags `uint8`. Always at the end: `uint32` mask and an `int16` for each statistic in it.

## Entity update

The bits are 1 to 4 bytes: bit 7 of each says that another follows. The number is `int16` with 0x100, else `uint8`.
Bit 0x40 removes the entity. An entity that is not in the completed frame starts from its baseline. The initial state is
all zeros but scale 1, alpha 1 and render effects 64. In this order:

| Bit | Data |
| --- | --- |
| 0x800, 0x100000 | low byte of the model, of the second model |
| 0x200000, 0x400000 | high byte of the model, of the second model |
| 0x10 | animation frame `uint8` |
| 0x20000 | animation frame `uint8`, animation `uint8` |
| 0x4000 | scale `uint16` / 256 |
| 0x20000000 | alpha, fraction |
| 0x40000000 | colour, 3 fractions; radius `int16` |
| 0x10000000 | parent entity `int16`; `uint16` tag (4 high bits) and 12 more bits; 3 small angles |
| 0x2000 | `uint8` count and a byte for each surface group of the model |
| 0x20 | 2 `uint8`, meaning unknown (`fieldD0`, `fieldD4`: only on weapon models) |
| 0x10000 / 0x2000000 / both | skin `uint8` / `int16` / `uint32` |
| 0x80000 | effects `uint8`; + `uint8` if bit 7 is set; + `uint16` if then bit 15 is set |
| 0x40000 | render effects `int16` |
| 1, 2, 0x200 | position x, y, z |
| 0x400, 4, 8 | angles: *angle* if the effects have bit 0x10, else *small angle* |
| 0x1000000 | old position |
| 0x4000000 | loop sound `int16`: number and flags (0x8000 in all the ones seen) |
| 0x8000000 | solid `uint32`: the packed box, or 31 for a brush model |
| 0x80000000 | `int8`, meaning unknown (`fieldDC`: always 0 in the demos) |
| 0x1000 | `uint8` frame to animate from, for this update only |

The second model is the one seen in the hand of a character: an attached weapon has the first person model (`view_*.def`) as
the model and the one of the world as the second. The tag is the position of a group in the SBM file, and the 12 more bits
are the number of a triangle of the group; [`SIN_MODELS.md`](SIN_MODELS.md) tells how it places the other model.

## Sound

`uint8` bits, `int16` sound; 1 volume `uint8` / 63; 2 attenuation `uint8` / 63; 0x10 delay `uint8` / 1000; 8 `uint16` entity * 8 +
channel; 4 position; 0x20 and 0x40 `uint8` / 63; 0x80 `uint8` (meaning of these three unknown).

## Temporary effects

`uint8` type and a fixed number of bytes that starts with a position (types 0 to 25: 8, 10, 10, *, -, 13, *, 9, 12, 6, *, 8, 7,
10, 7, 6, 9, 15, 7, 16, 8, 7, 7, 12, 12, 17), except type 4, which is an error, and the ones with bits first:

- 3: `uint16`; 1 position; 2, 4, 8, 0x10, 0x20, 0x40, 0x100, 0x200 a byte; 0x80 two bytes.
- 6: `uint8`; 1 and 2 a position; 4, 0x10, 0x80 a byte; 8, 0x20, 0x40 two bytes; and two bytes more.
- 10: `uint8`, two positions, two bytes; 1 and 4 a byte; 8 two bytes.

What each type looks like was not studied: the driver writes its number, position and the other bytes in hexadecimal.
Only 0, 1, 3, 7 and 14 are in the demos.

## Checks

- The 5,757 packets of the six demos are read to their last byte.
- The parser of the game was run in a CPU emulator with the same data: the 2,888 baselines, 5,625 player states and 335,279
  entity states have the same values in every field. Also 9,000 random entity updates and 13,500 random player states, for the bits that the
  demos do not use. The sizes of the effects were measured in the same way.
- Consoles and surfaces were checked only by the size of the packets. Names in the tables come from how the game uses the
  value or from the data; the ones not known are called `field` and their bit or offset.
- `driver/tests/verify_dm2.py` compares the files that the driver writes with an independent reader.

Quake II demos (protocol 34) have the report of their packets only.
