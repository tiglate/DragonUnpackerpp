#!/usr/bin/env python3
# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at http://mozilla.org/MPL/2.0/.
"""Checks the states that the driver decodes from SiN demos with an independent reader (layout: docs/formats/SIN_DM2.md).
Usage: verify_dm2.py plugin.so dudi7cli demo.dm2...   (a demo with a packet that cannot be read is compared up to its frames)"""
import csv, json, struct, subprocess, sys, tempfile
from pathlib import Path

SHORT, CHAR = 360 / 65536, 360 / 256


class Reader:
    def __init__(self, data):
        self.data, self.at = data, 0

    def get(self, form):
        size = struct.calcsize("<" + form)
        out = struct.unpack_from("<" + form, self.data, self.at)      # struct.error: past the end
        self.at += size
        return out if len(out) > 1 else out[0]

    def text(self):
        end = self.data.index(b"\0", self.at)
        out = self.data[self.at:end].decode("latin-1")
        self.at = end + 1
        return out


def scaled(values, k):
    return [v * k for v in values]


FRESH = dict(model=0, model2=0, frame=0, anim=0, scale=1, alpha=1, color=[0, 0, 0], radius=0, parent=0, tag=0, extra=0, attach=[0, 0, 0],
             groups=[], d0=0, d4=0, skin=0, effects=0, fx=64, origin=[0, 0, 0], angles=[0, 0, 0], old=[0, 0, 0], sound=0, solid=0, dc=0)
PLAYER = dict(type=0, origin=[0] * 3, velocity=[0] * 3, time=0, flags=0, gravity=0, axes=0, delta=[0] * 3, view=[0] * 3, angles=[0] * 3,
              kick=[0] * 3, moods=0, gun=[0] * 6, blend=[0] * 4, fov=0, rd=0, stats=[0] * 32)


def header(r):
    bits = r.get("B")
    for i in (1, 2, 3):
        if bits >> (8 * i - 1) & 1:
            bits |= r.get("B") << 8 * i
        else:
            break
    return bits, r.get("h" if bits & 0x100 else "B")


def entity(r, old, bits):
    e, previous = dict(old), None
    on = lambda bit: bits >> bit & 1
    if on(11): e["model"] = e["model"] & 0xFF00 | r.get("B")
    if on(20): e["model2"] = e["model2"] & 0xFF00 | r.get("B")
    if on(21): e["model"] = e["model"] & 0xFF | r.get("B") << 8
    if on(22): e["model2"] = e["model2"] & 0xFF | r.get("B") << 8
    if on(4): e["frame"] = r.get("B")
    if on(17): e["frame"], e["anim"] = r.get("BB")
    if on(14): e["scale"] = r.get("H") / 256
    if on(29): e["alpha"] = r.get("B") / 255
    if on(30): e["color"], e["radius"] = scaled(r.get("3B"), 1 / 255), r.get("h")
    if on(28):
        e["parent"], tag = r.get("hH")
        e["tag"], e["extra"], e["attach"] = tag >> 12, tag & 4095, scaled(r.get("3b"), CHAR)
    if on(13): e["groups"] = [r.get("B") for _ in range(r.get("B"))]
    if on(5): e["d0"], e["d4"] = r.get("BB")
    form = {0: "", 1: "B", 2: "h", 3: "I"}[on(16) | on(25) << 1]
    if form: e["skin"] = r.get(form) & 0xFFFFFFFF
    if on(19):
        v = r.get("B")
        if v & 0x80: v |= r.get("B") << 8
        if v & 0x8000: v |= r.get("H") << 16
        e["effects"] = v
    if on(18): e["fx"] = r.get("h")
    e["origin"] = [r.get("h") / 8 if on(b) else e["origin"][i] for i, b in enumerate((0, 1, 9))]
    turn = (lambda: r.get("h") * SHORT) if e["effects"] & 16 else (lambda: r.get("b") * CHAR)
    e["angles"] = [turn() if on(b) else e["angles"][i] for i, b in enumerate((10, 2, 3))]
    if on(24): e["old"] = scaled(r.get("3h"), 1 / 8)
    if on(26): e["sound"] = r.get("h")
    if on(27): e["solid"] = r.get("I")
    if on(31): e["dc"] = r.get("b")
    if on(12): previous = r.get("B")
    return e, previous


def player(r, old):
    p, bits = dict(old), r.get("H")
    if bits & 1: p["type"] = r.get("B")
    if bits & 2: p["origin"] = scaled(r.get("3h"), 1 / 8)
    if bits & 4: p["velocity"] = scaled(r.get("3h"), 1 / 8)
    if bits & 0x40: p["time"] = r.get("B")
    if bits & 8: p["flags"] = r.get("B")
    if p["flags"] & 0x80: p["flags"] |= r.get("B") << 8
    if bits & 0x20: v = r.get("H"); p["gravity"], p["axes"] = v & 0x1FFF, v >> 13
    if bits & 0x10: p["delta"] = scaled(r.get("3h"), SHORT)
    if bits & 0x800: p["view"] = scaled(r.get("bbh"), 1 / 4)
    if bits & 0x1000: p["angles"] = scaled(r.get("3h"), SHORT)
    if bits & 0x4000: p["kick"] = scaled(r.get("3b"), 1 / 4)
    if bits & 0x2000: p["moods"] = r.get("B")
    if bits & 0x80: p["gun"] = scaled(r.get("6b"), 1 / 4)
    if bits & 0x100: p["blend"] = scaled(r.get("4B"), 1 / 255)
    if bits & 0x200: p["fov"] = r.get("B")
    if bits & 0x400: p["rd"] = r.get("B")
    mask = r.get("I")
    p["stats"] = [r.get("h") if mask >> i & 1 else v for i, v in enumerate(p["stats"])]
    return p


def console(r):
    r.get("h")
    bits = r.get("I")
    if bits & 2: r.text()
    [r.get("f") for b in (4, 8, 16) if bits & b]
    [r.text() for b in (0x20, 0x40) if bits & b]
    [r.get("h") for b in (0x100, 0x200) if bits & b]
    if bits & 0x400: r.text()
    [r.get("B") for b in (0x800, 0x1000) if bits & b]
    if bits & 0x2000: r.get("4B")
    [r.get("B") for b in (0x8000, 0x80) if bits & b]
    if bits & 0x10000: r.text()
    if bits & 0x20000: [r.get("B5f4B") for _ in range(r.get("B"))]
    if bits & 0x40000: [r.get("Bf") for _ in range(r.get("B"))]
    if bits & 0x100000: r.text()
    if bits & 0x200000: r.get("h")
    if bits & 0x400000: r.get("hh")


def surface(r):
    if r.get("h") == -1:
        return False
    bits = r.get("B")
    for bit, form in ((1, "f"), (2, "f"), (4, "B"), (8, "f"), (16, "f"), (32, "f"), (64, "h")):
        if bits & bit: r.get(form)
    return True


def effect(r):
    kind = r.get("B")
    size = {0: 8, 1: 10, 2: 10, 5: 13, 7: 9, 8: 12, 9: 6, 11: 8, 12: 7, 13: 10, 14: 7, 15: 6, 16: 9, 17: 15, 18: 7, 19: 16, 20: 8, 21: 7,
            22: 7, 23: 12, 24: 12, 25: 17}.get(kind)
    if size is None:
        bits = r.get({3: "H", 6: "B", 10: "B"}[kind])
        base, parts = {3: (0, (6, 1, 1, 1, 1, 1, 1, 2, 1, 1)), 6: (2, (6, 6, 1, 2, 1, 2, 2, 1)), 10: (14, (1, 0, 1, 2))}[kind]
        size = base + sum(n for i, n in enumerate(parts) if bits >> i & 1)
    r.get("%dB" % size)


def decode(data):
    """[(number, player, entities, {entity: previous frame})], baselines, packets that could not be read"""
    frames, shown, strings, baselines, bad = {}, [], {}, {}, 0
    at = 0
    while data[at:at + 4] != b"\xff" * 4 and at + 4 <= len(data):
        size = struct.unpack_from("<I", data, at)[0]
        r = Reader(data[at + 4:at + 4 + size])
        at += 4 + size
        try:
            while r.at < size:
                op = r.get("B")
                if op == 3: effect(r)
                elif op in (4, 6, 12, 16): r.text()
                elif op == 5: [r.get("hh") for _ in range(r.get("h"))]
                elif op == 7: pass
                elif op == 10:
                    bits = r.get("Bh")[0]
                    for bit, form in ((1, "B"), (2, "B"), (16, "B"), (8, "H"), (4, "3h"), (32, "B"), (64, "B"), (128, "B")):
                        if bits & bit: r.get(form)
                elif op == 11: r.get("B"), r.text()
                elif op == 13: r.get("IIB"), r.text(), r.get("h"), r.text()
                elif op == 14: key = r.get("h"); strings[key] = r.text()
                elif op == 15: bits, n = header(r); baselines[n] = entity(r, FRESH, bits)[0]
                elif op == 24: console(r)
                elif op == 25: surface(r)
                elif op == 21:
                    number, delta, _ = r.get("iiB")
                    areas = r.get("B")
                    r.at += areas
                    p, entities = frames[delta] if delta > 0 else (PLAYER, {})
                    entities, previous = dict(entities), {}
                    assert r.get("B") == 18
                    p = player(r, p)
                    assert r.get("B") == 22
                    while r.get("h"):
                        r.at -= 2
                        console(r)
                    assert r.get("B") == 23
                    while surface(r): pass
                    assert r.get("B") == 19
                    while (h := header(r))[1]:
                        bits, n = h
                        if bits & 0x40:
                            entities.pop(n, None)
                        else:
                            entities[n], before = entity(r, entities.get(n) or baselines.get(n, FRESH), bits)
                            if before is not None: previous[n] = before
                    frames[number] = (p, entities)
                    shown.append((number, p, entities, previous, dict(strings)))
                else: raise AssertionError("message %d" % op)
        except (struct.error, AssertionError, KeyError, ValueError):
            bad += 1
    return shown, len(baselines), bad


AXES = [((0, 1, 2), 1), ((1, 2, 0), 1), ((2, 0, 1), 1), ((0, 1, 2), -1), ((1, 2, 0), -1), ((2, 0, 1), -1)]


def same(got, want):
    if isinstance(want, str): return got == want
    return abs(float(got or 0) - want) <= 1e-5 * max(1, abs(want))


def main():
    plugin, cli, failures = sys.argv[1], sys.argv[2], 0
    for path in sys.argv[3:]:
        with tempfile.TemporaryDirectory() as out:
            subprocess.run([cli, plugin, path, "0-3", out], check=True, capture_output=True)
            files = {f.name.split("_", 1)[-1]: f for f in Path(out).rglob("*") if f.is_file()}
            players = list(csv.reader(open(files["player.csv"], encoding="utf-8", newline="")))[1:]
            table = list(csv.DictReader(open(files["entities.csv"], encoding="utf-8", newline="")))
            events = json.load(open(files["events.json"], encoding="utf-8"))["events"]
            state = json.load(open(files["demo.json"], encoding="utf-8"))["state"]
        shown, baselines, bad = decode(Path(path).read_bytes())
        errors = []
        check = lambda what, ok: ok or errors.append(what)
        check("counts", (state["frames"], state["baselines"], state["packetsNotFullyDecoded"], state["events"], state["entityRows"])
              == (len(shown), baselines, bad, len(events), len(table)))
        check("player rows", len(players) == len(shown))
        rows = iter(table)
        before = {}
        for row, (number, p, entities, previous, strings) in zip(players, shown):
            axes, sign = AXES[p["axes"] if p["axes"] < 6 else 0]
            view = [0, 0, 0]
            for i, axis in enumerate(axes): view[axis] = p["view"][i] * (sign if i else 1)
            want = [number, p["type"], *p["origin"], *p["velocity"], *p["angles"], *view, *p["kick"], *p["delta"], *p["gun"][3:], *p["gun"][:3],
                    *p["blend"], p["fov"], p["rd"], p["flags"], p["time"], p["gravity"], p["axes"], p["moods"] & 15, p["moods"] >> 4, *p["stats"]]
            check("player of frame %d" % number, len(row) == len(want) and all(map(same, row, want)))
            name = lambda n, first: strings.get(first + n) or "#%d" % n if n else ""
            for n in sorted(entities):
                e = entities[n]
                if before.get(n) == e and n not in previous: continue
                got = next(rows, None)
                want = [number, n, "change" if n in before else "add", name(e["model"], 32), *e["origin"], *e["angles"], e["anim"], e["frame"],
                        previous.get(n, ""), e["scale"], e["alpha"], *e["color"], e["radius"], e["parent"], e["tag"], e["extra"], *e["attach"],
                        name(e["model2"], 32), e["skin"], e["effects"], e["fx"], e["solid"], name(e["sound"] & 0x1FF, 672), e["sound"] & 0xFE00,
                        " ".join(map(str, e["groups"])), *e["old"], e["d0"], e["d4"], e["dc"]]
                check("entity %d of frame %d" % (n, number), got is not None and None not in got.values() and None not in got
                      and len(got) == len(want) and all(map(same, got.values(), want)))
            for n in sorted(set(before) - set(entities)):
                got = next(rows, None)
                check("end of %d in frame %d" % (n, number), got is not None and None not in got.values()
                      and (got["frame"], got["entity"], got["change"]) == (str(number), str(n), "remove"))
            before = entities
        check("more rows", next(rows, None) is None)
        failures += bool(errors)
        print("dm2: %s: %d frames, %d entity rows, %d events, %d packets not read: %s" % (Path(path).name, len(shown), len(table), len(events), bad,
              "OK" if not errors else "%d DIFFERENCES: %s" % (len(errors), errors[:4])))
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
