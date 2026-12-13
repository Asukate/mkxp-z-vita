# MV/MZ runtime

HardRPG runs RPG Maker MV and MZ games with this runtime. It ships inside the
HardRPG package as `app0:/mvmz.self`, and the launcher starts it when you open
an MV or MZ game. It is in early alpha.

The runtime runs the game's own JavaScript on [V8](https://v8.dev/) 12.4 with
its JIT, and draws through [vitaGL](https://github.com/Rinnegatamante/vitaGL)
with a native Canvas 2D backend. MZ games get the PixiJS legacy build that
matches their own Pixi version. Effekseer draws MZ particle effects. The
in-game menu, crash rescue, cheats and the on-screen keyboard are HardRPG's
own, built from this repository's `src/native_launcher/`.

Static WebP images are decoded by libwebp, including WebP payloads inside RPG Maker encrypted image files.

No game files are included.

| Folder | What it is |
| --- | --- |
| `runtime/src/` | Runtime: JavaScript bridge, Canvas 2D, audio, video, input, MV/MZ speedups (C++ natives and JavaScript) |
| `runtime/src/mz/` | MZ adapters and the PixiJS legacy builds |
| `runtime/shaders/` | Cg shader sources; `bin/` holds the compiled GXP programs |
| `runtime/third_party/` | stb, vitaShaRK (with its compatibility patch) and QuickJS (desktop host build only) |
| `runtime/tests/` | Host tests, Vita checks and Vita3K test probes |
| `vitagl/` | Patches applied to vitaGL e8f01bf |
| `v8/` | The V8 Vita port: patch, platform layer and library build |
| `effekseer/` | The Effekseer NEON patch |
| `licenses/` | Notices shipped with the runtime (`licenses/mvmz/` in the package) |

## Build

`scripts/build-mvmz-vita.sh` builds `mvmz.self` and the files it loads. Run it
in the `vitasdk/vitasdk:2026.08` container, after the engine workspace is
built (`scripts/build-vita.sh`), because the in-game menu links the engine's
libraries:

```sh
scripts/build-mvmz-vita.sh --deps-ws ENGINE_WS --v8 V8_DIR --effekseer EFFEKSEER_DIR --ws build/mvmz -j 8
scripts/package-launcher.sh --ws ENGINE_WS --mvmz-ws build/mvmz ...
```

It patches and installs vitaGL into `$VITASDK`, then builds the runtime with
CMake. Set `V8_BUILD_PREFIX` to the folder that holds your V8 checkout so its
path is not left in the binary.

### V8

`--v8` takes a folder with V8's `include/` and `libv8_vita.a`.

1. Check out V8 12.4.254.21 (`8ab91836885699b9ef686c3a30df4778501ef7d1`) with
   depot_tools into `WORK/v8`, and apply `v8/v8-12.4.254.21-vita.patch`.
2. Build the ARM Linux configuration once on the PC. It generates the torque
   output, the snapshot and the embedded builtins. Use these `out/arm.lean/args.gn`:

   ```
   target_cpu = "arm"
   v8_target_cpu = "arm"
   arm_float_abi = "hard"
   arm_version = 7
   arm_use_neon = true
   is_debug = false
   dcheck_always_on = false
   symbol_level = 0
   is_component_build = false
   v8_monolithic = true
   v8_use_external_startup_data = false
   v8_enable_i18n_support = false
   v8_enable_webassembly = false
   v8_enable_sandbox = false
   v8_enable_pointer_compression = false
   treat_warnings_as_errors = false
   ```

   Then run `ninja -C out/arm.lean d8` and `ninja -C out/arm.lean -t compdb > ../compdb-arm.json`.
3. In `WORK`, run `VITASDK=/usr/local/vitasdk python3 v8/gen_vita_ninja.py`
   (this folder's copy) and `ninja -C vita-build`. It recompiles the objects
   listed in `v8/d8-objs.txt` with the VitaSDK GCC, replaces the Linux
   platform files with `v8/vita-src/`, and writes `vita-build/libv8_vita.a`.
4. Pass a folder with that library and `WORK/v8/include/` as `--v8`.

The Vita gives V8 one 16 MB executable memory block
(`sceKernelAllocMemBlockForVM`). Only one thread may hold it writable, so the
runtime runs V8 single-threaded and the main thread keeps the block open. The
package needs extended memory mode (`ATTRIBUTE2=12`).

### Effekseer

`--effekseer` takes an [Effekseer](https://github.com/effekseer/Effekseer)
1.70e checkout (`92fdeb349c0c7eab9dfaf152047f22dec2fa102d`) with
`effekseer/effekseer-1.70e-vita-neon.patch` applied and built into
`build-vita/`:

```sh
cmake -S . -B build-vita -DCMAKE_TOOLCHAIN_FILE=$VITASDK/share/vita.toolchain.cmake \
  -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_FLAGS="-O3 -mtune=cortex-a9 -mfpu=neon -fno-rtti" \
  -DBUILD_GL=ON -DBUILD_VULKAN=OFF -DBUILD_EXAMPLES=OFF -DBUILD_TEST=OFF -DBUILD_VIEWER=OFF \
  -DBUILD_EDITOR=OFF -DUSE_OPENAL=OFF -DUSE_LIBPNG_LOADER=OFF
cmake --build build-vita --target Effekseer
```

The runtime draws Effekseer with its own shaders (`runtime/shaders/efk_*.cg`).

### Shaders

The GXP programs in `runtime/shaders/bin/` are compiled from the Cg sources
next to them with the PlayStation Vita Cg compiler (`psp2cgc`). It isn't
free to redistribute, so the compiled programs are kept in the repository.

## Licence

The runtime is GPL-2.0-or-later, like the HardRPG engine (`COPYING`). V8 is
BSD-3-Clause, Effekseer and PixiJS are MIT, Noto Sans is SIL OFL 1.1 (see
`licenses/`), vitaGL and vitaShaRK are LGPL-3.0 (`LICENSES/LGPL-3.0.txt`), stb
is public domain or MIT, QuickJS is MIT (`runtime/third_party/quickjs/`), and libwebp uses the [BSD 3-Clause license](licenses/libwebp.txt).
