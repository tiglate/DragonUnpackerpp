# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at http://mozilla.org/MPL/2.0/.

import json
import subprocess
import sys
import tempfile
from pathlib import Path


def main(plugin, cli, archive):
    listing = subprocess.check_output([cli, plugin, archive, "list"], text=True)
    rows = [row.split("\t", 4) for row in listing.splitlines()[1:]]
    clips = [row for row in rows if "/AnimationClip/" in row[4]]
    assert len(clips) == 3, clips
    assert len([row for row in rows if "/Raw/74/" in row[4]]) == 4
    assert any(row[4].endswith("/TextAsset/Sound archive.bank") for row in rows)
    export = extract_json(plugin, cli, archive, clips[0])
    stripped = extract_json(plugin, cli, archive, clips[1])
    assert stripped["clip"]["m_Name"] == "Stripped clip"
    assert stripped["clip"]["m_SampleRate"] == 16.0
    assert stripped["unityVersion"] == "2021.3.45f2"
    stripped2018 = extract_json(plugin, cli, archive, clips[2])
    assert stripped2018["pathId"] == "5"
    assert stripped2018["unityVersion"] == "2018.4.32f1"
    assert stripped2018["clip"] == stripped["clip"]
    check_animated_clip(export)
    print("Unity animation JSON: OK")


def extract_json(plugin, cli, archive, row):
    index, _, size, _, _ = row
    with tempfile.TemporaryDirectory() as directory:
        subprocess.run([cli, plugin, archive, f"{index}-{index}", directory], check=True, capture_output=True)
        files = list(Path(directory).glob("*"))
        assert len(files) == 1
        assert files[0].stat().st_size == int(size)
        return json.loads(files[0].read_bytes())


def check_animated_clip(export):
    assert export["pathId"] == "-9007199254740993"
    assert export["unityVersion"] == "2022.3.0f1"
    clip = export["clip"]
    assert clip["m_Name"] == "Strike\nA"
    assert clip["m_SampleRate"] == 24.0
    assert clip["m_PPtrCurves"] == [{"time": 0.25, "value": {"m_FileID": -1, "m_PathID": "9007199254740993"}}]
    assert clip["m_StreamedClip"] == {"curveCount": 1, "frames": [
        {"time": 0.125, "keys": [{"index": 0, "coefficients": [1.0, -2.0, 3.5, 4.0]}]},
        {"time": "Infinity", "keys": []},
    ]}
    assert clip["m_SampleArray"] == [0.125, -0.5]


if __name__ == "__main__":
    main(*sys.argv[1:])
