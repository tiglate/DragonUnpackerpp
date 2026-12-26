#!/usr/bin/env python3
# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at http://mozilla.org/MPL/2.0/.

"""Inventory a local SiN Gold installation and optionally audit app previews.

The JSON Lines output contains metadata and audit results, never asset content.
Every physical file and archive member has a separate record, including
duplicates and empty assets. Nested SPAK/ZIP members are traversed with bounded
reads. The app probe exercises PreviewWorker and Qt image decoding; its
conservative status classifications distinguish a rendered preview from full
format coverage.
"""

import argparse
import collections
import io
import json
from pathlib import Path, PurePosixPath
import re
import struct
import subprocess
import sys
import zipfile

HEAD_BYTES = 4096
MAX_NESTED_BYTES = 64 * 1024 * 1024
MAX_NESTING = 8
MAX_DIRECTORY_BYTES = 32 * 1024 * 1024
SCRIPT_SUFFIXES = {
    ".scr", ".sed", ".mnu", ".mn1", ".mn2", ".def", ".hdh", ".hdl", ".imh",
    ".iml", ".msf", ".mus", ".cfg", ".bak", ".tmp", ".sav", ".old", ".new",
    ".den", ".map", ".prt",
}
MENU_SUFFIX = re.compile(r"\.(?:\d{3}[a-z]?|\d[a-z]\d[a-z]|e\d{2})$", re.I)


def signature(head, name):
    """A conservative independent signature guess, to compare with the app."""
    ext = PurePosixPath(name.replace("\\", "/")).suffix.lower()
    if not head:
        return "empty"
    for prefix, kind in (
        (b"SPAK", "sin-pak"), (b"PACK", "quake-pak"),
        (b"PK\x03\x04", "zip"), (b"PK\x05\x06", "zip"),
        (b"RBSP", "sin-bsp"), (b"SBM ", "sin-sbm"), (b"SAM ", "sin-sam"),
        (b"8BPS", "psd"), (b"GIF8", "gif"), (b"\xff\xd8\xff", "jpeg"),
        (b"\x89PNG\r\n\x1a\n", "png"), (b"OggS", "ogg"),
        (b"MZ", "dos-pe"), (b"%PDF", "pdf"),
        (b"\xd0\xcf\x11\xe0\xa1\xb1\x1a\xe1", "ole"),
        (b"\x03\0\0\0\x04\0\0\0SIN\0", "sin-archive-v2"),
        (b"SPRT", "sin-sprite-script"),
    ):
        if head.startswith(prefix):
            return kind
    if head.startswith(b"RIFF") and head[8:12] == b"WAVE":
        return "wav"
    if head.startswith(b"FORM") and head[8:12] in (b"AIFF", b"AIFC"):
        return "aiff"
    if len(head) >= 18 and ext in (".tga", ".med"):
        color_map, image_type = head[1:3]
        width, height = struct.unpack_from("<HH", head, 12)
        if color_map <= 1 and image_type in (1, 2, 3, 9, 10, 11) and width and height:
            return "tga"
    if ext == ".swl" and len(head) >= 72:
        width, height = struct.unpack_from("<II", head, 64)
        if width and height and width <= 8192 and height <= 8192:
            return "sin-swl-candidate"
    if ext in (".pal", ".dm2", ".ico"):
        return ext[1:] + "-candidate"
    if PurePosixPath(name).name.lower() == "vssver.scc" and head.startswith(b"\x34\x12"):
        return "vss-working-folder-metadata"
    if ext == ".hashdb" and head.startswith(b"\x0c\0\0\0\x01\0\0\0"):
        return "gog-hashdb-candidate"
    if all(value in (9, 10, 12, 13) or 32 <= value < 127 for value in head):
        return "ascii-text"
    if b"\0" not in head:
        try:
            decoded = head.decode("utf-8")
            if all(c.isprintable() or c.isspace() for c in decoded):
                return "utf8-text"
        except UnicodeDecodeError:
            pass
        if (ext in SCRIPT_SUFFIXES or MENU_SUFFIX.search(ext)
                or ext in (".txt", ".doc", ".htm", ".html")):
            if sum(32 <= value < 127 or value in (9, 10, 12, 13) for value in head) > len(head) * .8:
                return "legacy-text-candidate"
    return "unknown"


def family(name, detected):
    ext = PurePosixPath(name.replace("\\", "/")).suffix.lower()
    if detected in ("sin-pak", "quake-pak", "zip"):
        return "container"
    if detected == "dos-pe":
        return "executable-library"
    if ext.startswith(".") and (ext in SCRIPT_SUFFIXES or MENU_SUFFIX.search(ext)):
        return "script-layout"
    if ext in (".pdf", ".doc", ".mht", ".html", ".htm", ".rtf", ".txt"):
        return "document"
    if ext in (".info", ".script", ".hashdb", ".lst", ".scc"):
        return "installation-metadata"
    return "asset"


def record(path, member, index, size, head, **details):
    name = member if member is not None else path
    detected = signature(head, name)
    result = {
        "path": path,
        "member": member,
        "index": index,
        "size": size,
        "extension": PurePosixPath(name.replace("\\", "/")).suffix.lower(),
        "signature": detected,
        "family": family(name, detected),
        "status": "unverified",
        "reason": "Independent inventory only; app decoding not yet verified",
        "decoded_outputs": [],
        "dependency_resolution": "unverified",
    }
    result.update(details)
    return result


def read_pak(stream, size, parent):
    stream.seek(0)
    magic, table, length = struct.unpack("<4sII", stream.read(12))
    stride = 128 if magic == b"SPAK" else 64
    if table > size or length > size - table or length % stride or length > MAX_DIRECTORY_BYTES:
        raise ValueError("Invalid PAK directory extent")
    stream.seek(table)
    directory = stream.read(length)
    if len(directory) != length:
        raise ValueError("Truncated PAK directory")
    for index in range(length // stride):
        name_bytes, offset, length = struct.unpack_from(
            f"<{stride - 8}sII", directory, index * stride)
        name = name_bytes.split(b"\0", 1)[0].decode("utf-8", "replace")
        if offset > size or length > size - offset:
            yield record(parent, name, index, length, b"", status="corrupt",
                         reason="Member extent outside container"), None
            continue
        stream.seek(offset)
        head = stream.read(min(HEAD_BYTES, length))
        item = record(parent, name, index, length, head, offset=offset)
        nested = None
        if item["signature"] in ("sin-pak", "quake-pak", "zip") and length <= MAX_NESTED_BYTES:
            stream.seek(offset)
            nested = stream.read(length)
        yield item, nested


def read_zip(stream, parent):
    with zipfile.ZipFile(stream) as archive:
        for index, info in enumerate(archive.infolist()):
            if info.is_dir():
                continue
            try:
                with archive.open(info) as entry:
                    head = entry.read(HEAD_BYTES)
                    item = record(parent, info.filename, index, info.file_size, head,
                                  compressed_size=info.compress_size, crc32=f"{info.CRC:08x}")
                    nested = None
                    if (item["signature"] in ("sin-pak", "quake-pak", "zip")
                            and info.file_size <= MAX_NESTED_BYTES):
                        nested = head + entry.read(MAX_NESTED_BYTES + 1 - len(head))
                    yield item, nested
            except (OSError, RuntimeError, ValueError, zipfile.BadZipFile) as error:
                yield record(parent, info.filename, index, info.file_size, b"",
                             status="error", reason=str(error)), None


def members(stream, size, parent, kind, depth=0):
    reader = read_zip(stream, parent) if kind == "zip" else read_pak(stream, size, parent)
    for item, nested in reader:
        yield item
        if nested is not None and depth < MAX_NESTING:
            # Include entry index so duplicate member names cannot alias.
            nested_parent = f'{parent}!{item["index"]}:{item["member"]}'
            try:
                yield from members(io.BytesIO(nested), len(nested), nested_parent,
                                   item["signature"], depth + 1)
            except (OSError, ValueError, struct.error, zipfile.BadZipFile) as error:
                item.update(status="error", reason=f"Nested inventory failed: {error}")


def inventory(root):
    files = sorted(p for p in root.rglob("*") if p.is_file() and not p.is_symlink())
    for file in files:
        # Do not read a linked parent directory outside the supplied root.
        if not file.resolve().is_relative_to(root):
            continue
        relative = file.relative_to(root).as_posix()
        size = file.stat().st_size
        with file.open("rb") as stream:
            head = stream.read(HEAD_BYTES)
            outer = record(relative, None, None, size, head)
            yield outer
            if outer["family"] == "container":
                try:
                    yield from members(stream, size, relative, outer["signature"])
                except (OSError, ValueError, struct.error, zipfile.BadZipFile) as error:
                    outer.update(status="error", reason=f"Container inventory failed: {error}")


def run_probe(probe, plugin, mode, paths):
    command = [str(probe), str(plugin), mode, *(str(path) for path in paths)]
    process = subprocess.Popen(command, stdout=subprocess.PIPE, text=True,
                               encoding="utf-8", errors="replace")
    assert process.stdout is not None
    for line in process.stdout:
        try:
            yield json.loads(line)
        except json.JSONDecodeError:
            print("Probe emitted a non-JSON line", file=sys.stderr)
    if process.wait() != 0:
        print(f"Probe exited with status {process.returncode}", file=sys.stderr)


def add_probe_result(item, result):
    for key, value in result.items():
        if key not in ("name", "size", "container"):
            item[key] = value


def audit(root, items, probe, plugin):
    by_archive = collections.defaultdict(list)
    for item in items:
        if item["member"] is not None:
            by_archive[item["path"]].append(item)
    for item in items:
        if item["member"] is not None or item["family"] != "container":
            continue
        archive = item["path"]
        if item["status"] == "error":
            continue
        print(f"Auditing {archive}", file=sys.stderr)
        # Use actual name + size and occurrence ordinal to tolerate ZIP directory
        # records being omitted by the archive driver. Do not merge duplicates.
        expected = collections.defaultdict(collections.deque)
        for member in by_archive[archive]:
            key = (member["member"].replace("\\", "/"), member["size"])
            expected[key].append(member)
        matched = 0
        extras = 0
        for result in run_probe(probe, plugin, "archive", [root / archive]):
            key = (result.get("name", "").replace("\\", "/"), result.get("size"))
            if expected[key]:
                destination = expected[key].popleft()
                add_probe_result(destination, result)
                matched += 1
            else:
                extras += 1
        if matched == len(by_archive[archive]) and not extras:
            item.update(status="complete",
                        reason="Independent member inventory agrees with archive driver",
                        decoded_outputs=["directory"], dependency_resolution="not-applicable")
        else:
            item.update(status="partial",
                        reason=f"Archive directory match: {matched}/{len(by_archive[archive])}; {extras} extra driver records",
                        decoded_outputs=["directory"] if matched else [])
    loose = {str(root / item["path"]): item for item in items
             if item["member"] is None and item["family"] != "container"}
    # Bound the command-line length, particularly on Windows, and isolate
    # standalone probe failures from other batches.
    paths = list(loose)
    for start in range(0, len(paths), 64):
        print(f"Auditing loose files {start + 1}–{min(start + 64, len(paths))}/{len(paths)}", file=sys.stderr)
        for result in run_probe(probe, plugin, "loose", paths[start:start + 64]):
            if result.get("name") in loose:
                add_probe_result(loose[result["name"]], result)


REFERENCE_SUFFIXES = {".def", ".scr", ".mnu", ".mn1", ".mn2", ".sed", ".cfg"}
MAX_TEXT_BYTES = 4 * 1024 * 1024
REFERENCE = re.compile(
    r"[^\s\";,()]+?\.(?:wav|def|tga|spr|scr|bsp|sam|sbm|mnu|swl|mus)(?![\w.])", re.I)
SHOWN_TEXT = re.compile(r"\b(?:string|boxtext)\s+\\?\".*?\\?\"", re.I)  # words of a menu, not files
PICTURE = re.compile(r"\b(?:picn|spicn)\s+\\?\"?([\w/\\-]+)", re.I)
# where the game looks for a file named by a definition, a script or a menu
FOLDERS = {
    ".wav": ("sound/",), ".def": ("models/",), ".spr": ("", "sprites/"),
    ".mnu": ("", "menus/", "maps/"), ".tga": ("models/", "textures/", "pics/"),
    ".scr": ("", "global/", "maps/", "sound/"), ".bsp": ("maps/",),
    ".mus": ("music/",), ".swl": ("textures/", "pics/"),
}


def game_folder(item):
    folder = item["path"].split("/", 1)[0].lower()
    return folder if folder in ("2015", "ctf") else "base"


def references(text, suffix, own_folder):
    """(what the text says, the paths that it can be) for each file that it names"""
    text = re.sub(r"/\*.*?\*/", " ", text, flags=re.S)
    path = own_folder
    for line in text.splitlines():
        line = line.split("//", 1)[0]
        line = SHOWN_TEXT.sub(" ", line)
        words = line.split()
        if len(words) > 1 and words[1].lower() == "append":
            continue  # the end of a name that the script puts together
        if suffix == ".def" and len(words) > 1 and words[0].lower() == "path":
            path = words[1].replace("\\", "/").lower().rstrip("/") + "/"
            continue
        for match in REFERENCE.finditer(line):
            name = match[0].replace("\\", "/").lower().lstrip("/")
            if name.startswith("."):  # an extension alone
                continue
            places = ("", path, own_folder) + FOLDERS.get(PurePosixPath(name).suffix, ())
            yield name, [folder + name for folder in places]
        if suffix != ".def":
            for match in PICTURE.finditer(line):
                name = match[1].replace("\\", "/").lower()
                yield name, [f"{folder}{name}{ext}" for folder in ("pics/", "pics/low_res/", "")
                             for ext in (".tga", ".swl", ".pcx")]


def check_references(root, items):
    """Looks for the files named by the definitions, scripts and menus of the archives"""
    games = collections.defaultdict(set)
    for item in items:
        name = item["member"]
        if name is None and "/" in item["path"]:
            name = item["path"].split("/", 1)[1]  # a file beside the archives
        if name is not None and "!" not in item["path"]:
            games[game_folder(item)].add(name.replace("\\", "/").lower())
    texts = collections.defaultdict(list)
    for item in items:
        if (item["member"] is not None and item["extension"] in REFERENCE_SUFFIXES
                and "offset" in item and "!" not in item["path"]):
            texts[item["path"]].append(item)
    for archive, members_ in texts.items():
        known = games[game_folder(members_[0])] | games["base"]
        skins = {name.rpartition("/")[2] for name in known if name.startswith("models/")}
        with (root / archive).open("rb") as stream:
            for item in members_:
                if item["status"] != "partial" or item["size"] > MAX_TEXT_BYTES:
                    continue  # a text that the app did not read, or an audit without the app
                stream.seek(item["offset"])
                text = stream.read(item["size"]).decode("latin-1")
                own = item["member"].replace("\\", "/").lower().rpartition("/")
                found, missing = set(), set()
                for name, places in references(text, item["extension"], own[0] + own[1]):
                    # a script gives a skin of the model that it is changing without a folder
                    there = any(place in known for place in places) or (item["extension"] != ".def" and name in skins)
                    (found if there else missing).add(name)
                item["references"] = len(found) + len(missing)
                if missing:
                    item.update(status="dependency-missing", dependency_resolution="missing",
                                missing_references=sorted(missing),
                                reason=f"Text decoded; {len(missing)} of {item['references']} files that it names are not in the game")
                else:
                    item.update(status="complete",
                                dependency_resolution="resolved" if found else "not-applicable",
                                reason=f"Text decoded; the {len(found)} files that it names are in the game" if found
                                else "Text decoded; it names no files")


def summarize(items):
    counts = collections.Counter(item["status"] for item in items)
    types = collections.defaultdict(collections.Counter)
    for item in items:
        types[item["extension"] or "(none)"][item["status"]] += 1
    print(json.dumps({"entries": len(items), "statuses": dict(counts),
                      "by_extension": dict(sorted(types.items()))}, indent=2), file=sys.stderr)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("root", type=Path, help="SiN Gold installation, opened read-only")
    parser.add_argument("output", type=Path, help="Destination JSON Lines coverage ledger")
    parser.add_argument("--probe", type=Path, help="Built app/tests/sin_asset_probe executable")
    parser.add_argument("--plugin", type=Path, help="Default driver's built .d6d library")
    args = parser.parse_args()
    if bool(args.probe) != bool(args.plugin):
        parser.error("--probe and --plugin must be supplied together")
    root = args.root.resolve()
    if not root.is_dir():
        parser.error("Installation must be a directory")
    if args.output.resolve().is_relative_to(root):
        parser.error("Write the ledger outside the game installation")
    items = list(inventory(root))
    if args.probe:
        audit(root, items, args.probe.resolve(), args.plugin.resolve())
        check_references(root, items)
    with args.output.open("w", encoding="utf-8", newline="\n") as output:
        for item in items:
            output.write(json.dumps(item, ensure_ascii=False) + "\n")
    summarize(items)


if __name__ == "__main__":
    main()
