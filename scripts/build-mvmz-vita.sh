#!/usr/bin/env bash
# Build the RPG Maker MV/MZ runtime embedded in HardRPG packages as
# app0:/mvmz.self (backends/mvmz). Output, ready for
# scripts/package-launcher.sh --mvmz-ws: <ws>/runtime/mvmz.self,
# <ws>/runtime/manifest.json and <ws>/assets/.
#
# Run it inside the VitaSDK container (vitasdk/vitasdk:2026.08): it installs
# the patched vitaGL into $VITASDK, as the shipped runtime was built.
# V8 and Effekseer are built separately (backends/mvmz/README.md) and passed in.
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
WS=""; JOBS=4; DEPS=""; V8=""; EFK=""; VITAGL_SOURCE=""
while [[ $# -gt 0 ]]; do
    case "$1" in
        --ws) WS="$2"; shift 2;;
        -j) JOBS="$2"; shift 2;;
        # The engine workspace (scripts/build-vita.sh): its prefix/ and
        # release-network/prefix/ hold the libraries the in-game menu needs.
        --deps-ws) DEPS="$2"; shift 2;;
        # V8 for the Vita: a folder with include/ and libv8_vita.a.
        --v8) V8="$2"; shift 2;;
        # Effekseer 1.70e with effekseer-1.70e-vita-neon.patch applied and
        # built into build-vita/ (or set EFFEKSEER_LIB to the library).
        --effekseer) EFK="$2"; shift 2;;
        # A local vitaGL clone to fetch from instead of GitHub.
        --vitagl-source) VITAGL_SOURCE="$2"; shift 2;;
        -h|--help) echo 'usage: build-mvmz-vita.sh --deps-ws ENGINE_WS --v8 DIR --effekseer DIR [--ws DIR] [-j N] [--vitagl-source GIT_DIR]'; exit 0;;
        *) echo "unknown argument: $1" >&2; exit 2;;
    esac
done
[[ "$JOBS" =~ ^[1-9][0-9]*$ ]] || { echo 'jobs must be positive' >&2; exit 2; }
VITASDK="${VITASDK:?set VITASDK}"
[[ -n "$DEPS" && -n "$V8" && -n "$EFK" ]] || { echo 'build-mvmz-vita.sh needs --deps-ws, --v8 and --effekseer' >&2; exit 2; }
DEPS="$(realpath "$DEPS")"; V8="$(realpath "$V8")"; EFK="$(realpath "$EFK")"
[[ -f "$V8/libv8_vita.a" && -d "$V8/include" ]] || { echo "no libv8_vita.a and include/ in $V8" >&2; exit 2; }
EFK_LIB="${EFFEKSEER_LIB:-$EFK/build-vita/Dev/Cpp/Effekseer/libEffekseer.a}"
[[ -f "$EFK_LIB" ]] || { echo "no $EFK_LIB" >&2; exit 2; }
export PATH="$VITASDK/bin:$PATH"
M="$ROOT/backends/mvmz"
WS="$(realpath -m "${WS:-$ROOT/build/mvmz}")"
mkdir -p "$WS"

# 1. vitaGL, pinned and patched (LGPL-3.0: these patches are the changes).
VITAGL=e8f01bf52df3d85a111fdb3d51113a4df085c43f
GL="$WS/vitaGL"
if [[ ! -d "$GL" ]]; then
    git init -q "$GL"
    git -C "$GL" remote add origin "${VITAGL_SOURCE:-https://github.com/Rinnegatamante/vitaGL.git}"
fi
git -C "$GL" checkout -q --force --detach "$VITAGL" 2>/dev/null ||
    { git -C "$GL" fetch -q origin "$VITAGL" && git -C "$GL" checkout -q --force --detach "$VITAGL"; }
git -C "$GL" clean -qfdx
P="$M/vitagl"
python3 "$P/patch_vitagl_fbo_scenes.py" "$GL/source/gxm.c"
python3 "$P/patch_vitagl_gpu_pools.py" "$GL"
python3 "$P/patch_vitagl_scene_errors.py" "$GL/source/gxm.c"
python3 "$P/patch_vitagl_scene_failure.py" "$GL/source"
python3 "$P/patch_vitagl_texture_oom.py" "$GL/source"
python3 "$P/patch_vitagl_gc_wait.py" "$GL/source"
python3 "$P/patch_vitagl_shared_hidden_depth.py" "$GL/source"
python3 "$P/patch_vitagl_texture_ram_preference.py" "$GL/source"
python3 "$P/patch_vitagl_pool_counter.py" "$GL/source"
python3 "$P/patch_vitagl_no_shader_compiler.py" "$GL/source/gxm.c"
cp "$M/runtime/third_party/vitashark/vitashark.h" "$VITASDK/arm-vita-eabi/include/vitashark.h"
make -C "$GL" NO_DEBUG=1 NO_SPLASHSCREEN=1 -j"$JOBS"
[[ "$(arm-vita-eabi-nm "$GL/libvitaGL.a" | grep -c invoke_splashscreen || true)" == 0 ]] ||
    { echo 'vitaGL still has its splash screen' >&2; exit 1; }
cp "$GL/libvitaGL.a" "$VITASDK/arm-vita-eabi/lib/libvitaGL.a"
cp "$GL/source/vitaGL.h" "$VITASDK/arm-vita-eabi/include/vitaGL.h"

# FFmpeg for WebM movies (LGPL-2.1, decoder-only, statically linked).
bash "$ROOT/scripts/bootstrap-ffmpeg-webm-vita.sh" "$WS" "$JOBS"

# 2. The runtime, with the launcher's in-game menu from this repository.
B="$WS/build"
rm -rf "$B"
cmake -S "$M/runtime" -B "$B" \
    -DCMAKE_TOOLCHAIN_FILE="$VITASDK/share/vita.toolchain.cmake" \
    -DCMAKE_BUILD_TYPE=Release -DFH_HARDWARE_BUILD=1 \
    -DJS_ENGINE=V8 -DV8_DIR="$V8" -DV8_LIB="$V8/libv8_vita.a" \
    -DEFFEKSEER_DIR="$EFK" -DEFFEKSEER_LIB="$EFK_LIB" \
    -DHARDRPG_SRC="$ROOT" -DHARDRPG_DEPS="$DEPS" \
    -DMVMZ_FFMPEG_PREFIX="$WS/ffmpeg-webm/prefix"
cmake --build "$B" --target vita_runtime_vita.elf --parallel "$JOBS"
cmake --build "$B" --target hrpg_fault.suprx-self hrpg_fault_old.suprx-self --parallel "$JOBS"
[[ "$(arm-vita-eabi-nm "$B/vita_runtime_vita.elf" | grep -c invoke_splashscreen || true)" == 0 ]] ||
    { echo 'splash screen linked into the runtime' >&2; exit 1; }
python3 "$ROOT/tests/vita-launcher-threading.py" arm-vita-eabi-nm "$B/vita_runtime_vita.elf"

# 3. mvmz.self. V8's assert messages carry the folder V8 was built in; the
# release check refuses home folders, so that prefix becomes an equal-length
# relative one (set V8_BUILD_PREFIX to the folder that holds v8/).
mkdir -p "$WS/runtime" "$WS/assets"
arm-vita-eabi-strip -g "$B/vita_runtime_vita.elf" -o "$B/mvmz.stripped.elf"
# vita-elf-create needs room for its module info between the end of the code
# segment and the 64 KB-aligned data segment (see MVMZ_TEXT_PAD). If the code
# happens to end too close to that boundary, pad it past the boundary.
GAP=$(python3 - "$B/mvmz.stripped.elf" <<'PY'
import struct, sys
d = open(sys.argv[1], 'rb').read()
phoff, = struct.unpack_from('<I', d, 28); phentsize, phnum = struct.unpack_from('<HH', d, 42)
loads = []
for i in range(phnum):
    t, off, va, pa, fs, ms, fl, al = struct.unpack_from('<8I', d, phoff + i * phentsize)
    if t == 1: loads.append((va, ms, fl))
code = [l for l in loads if l[2] & 1][0]; data = [l for l in loads if not l[2] & 1][0]
print(data[0] - (code[0] + code[1]))
PY
)
if (( GAP < 8192 )); then
    echo "code segment ends $GAP bytes before the data segment; padding by $((GAP + 8192))"
    cmake -S "$M/runtime" -B "$B" -DMVMZ_TEXT_PAD=$((GAP + 8192))
    cmake --build "$B" --target vita_runtime_vita.elf --parallel "$JOBS"
    arm-vita-eabi-strip -g "$B/vita_runtime_vita.elf" -o "$B/mvmz.stripped.elf"
fi
vita-elf-create "$B/mvmz.stripped.elf" "$B/mvmz.velf"
if [[ -n "${V8_BUILD_PREFIX:-}" ]]; then
    python3 - "$B/mvmz.velf" "${V8_BUILD_PREFIX%/}/" <<'PY'
import sys
path, prefix = sys.argv[1], sys.argv[2].encode()
data = open(path, 'rb').read()
n = len(prefix) - len(b'/v8-vita/')
assert n >= 0
repl = b'/' + b'./' * (n // 2) + (b'v8-vita/' if n % 2 == 0 else b'v8-vita-/')
assert len(repl) == len(prefix)
print('V8 paths rewritten:', data.count(prefix))
open(path, 'wb').write(data.replace(prefix, repl))
PY
fi
vita-make-fself -c -na "$B/mvmz.velf" "$WS/runtime/mvmz.self"

# 4. Files the runtime loads from app0:/, and its manifest.
S="$M/runtime/src"
ASSETS=(polyfills.js rpg_update_helpers.js mv_natives.js mv_logic_fast.js mv_plugin_rewrites.js
        mv_window_release.js mv_image_adopt.js pixi_walk_fast.js cheats.js mvmz_osk.js crash_rescue_mvmz.js
        mz/pixi-legacy-5.2.4.min.js mz/pixi-legacy-5.3.12.min.js mz/mz_adapter_early.js mz/mz_file_store.js
        mz/mz_adapter_late.js mz/mz_canvas_screen.js mz/mz_canvas_tiles.js mz/mz_webaudio_stream.js
        mz/mz_pattern_release.js mz/mz_font_fallback.ttf
        shaders/present_v.gxp shaders/present_f.gxp shaders/present_sharp_f.gxp shaders/present_box_f.gxp shaders/canvas_v.gxp
        shaders/solid_f.gxp shaders/texture_f.gxp shaders/sprite_f.gxp shaders/text_f.gxp shaders/gradient_f.gxp shaders/tint_f.gxp
        shaders/efk_v.gxp shaders/efk_f.gxp
        pixi7_canvas.js hrpg_fault.suprx hrpg_fault_old.suprx)
rm -rf "$WS/assets" && mkdir -p "$WS/assets/mz" "$WS/assets/shaders" "$WS/assets/licenses/mvmz"
for a in "${ASSETS[@]}"; do
    case "$a" in
        shaders/*) cp "$M/runtime/shaders/bin/${a#shaders/}" "$WS/assets/$a";;
        hrpg_fault*) cp "$B/$a" "$WS/assets/$a";;
        *) cp "$S/$a" "$WS/assets/$a";;
    esac
done
for l in "$M"/licenses/*.txt; do
    cp "$l" "$WS/assets/licenses/mvmz/"
    ASSETS+=("licenses/mvmz/$(basename "$l")")
done
python3 - "$WS" "${ASSETS[@]}" <<'PY'
import hashlib, json, os, sys
ws, assets = sys.argv[1], sys.argv[2:]
sha = hashlib.sha256(open(os.path.join(ws, 'runtime', 'mvmz.self'), 'rb').read()).hexdigest()
digests = {}
for a in assets:
    digests[a] = hashlib.sha256(open(os.path.join(ws, 'assets', a), 'rb').read()).hexdigest()
json.dump({'schema': 1, 'sha256': sha, 'assets': digests},
          open(os.path.join(ws, 'runtime', 'manifest.json'), 'w'), indent=2)
print('mvmz.self', sha, 'assets', len(assets))
PY
