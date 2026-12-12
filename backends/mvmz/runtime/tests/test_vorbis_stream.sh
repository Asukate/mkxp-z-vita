#!/usr/bin/env bash
# Standalone host comparison. Optional arguments: real game root and relative tracks.
set -euo pipefail
cd "$(dirname "$0")/.."
work=$(mktemp -d "${TMPDIR:-/tmp}/fh-vorbis-XXXXXXXX")
trap 'rm -rf -- "$work"' EXIT
"${CXX:-c++}" -std=c++17 -O2 -ffunction-sections -fdata-sections -Wl,--gc-sections \
    -Isrc -Ithird_party/stb tests/test_vorbis_stream.cpp src/host_fs.cpp \
    -lpng -pthread -o "$work/test"
# Use enough packets to cross two windows. Loop tags must be visible to the mixer.
ffmpeg -nostdin -loglevel error -f lavfi -i 'anoisesrc=sample_rate=44100:seed=17:duration=16' \
    -ac 2 -c:a libvorbis -q:a 6 -metadata LOOPSTART=300 -metadata LOOPLENGTH=500000 "$work/test.ogg"
mkdir -p "$work/data"
python3 - "$work" <<'PY'
from pathlib import Path
import sys
p = Path(sys.argv[1])
key = bytes(range(16))
(p/'data/System.json').write_text('{"encryptionKey":"' + key.hex() + '"}')
data = bytearray((p/'test.ogg').read_bytes())
assert len(data) > 131072
for i, b in enumerate(key):
    data[i] ^= b
for ext in ['ogg_', 'rpgmvo']:
    (p/('test.'+ext)).write_bytes(b'RPGMV\0\0\0\0\x03\x01\0\0\0\0\0'+data)
PY
"$work/test" "$work" test.rpgmvo test.ogg test.ogg_
if [[ $# -ge 2 ]]; then "$work/test" "$@"; fi
