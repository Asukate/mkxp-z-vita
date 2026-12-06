# Native allocator and audio regression tests

Run `bash vita-runtime/tests/native/run.sh /absolute/path/to/test-output` from
the repository root. Requires GCC, G++, and FFmpeg with the Vorbis encoder.
All generated objects and synthetic Ogg fixtures go into the output directory.

The allocator test builds the production QuickJS sources with `__vita__` on the
host. It checks cumulative memory limits for small allocations, large allocations,
ArrayBuffers, reallocations, and recovery after freeing allocations. This models
the Vita branch of the allocator; target-library behavior also needs a Vita build.

The audio test compiles the production audio and bridge implementations. Only
device output APIs are stubbed; no output thread is started. It checks the real
Vorbis-to-Float32Array conversion, Promise/callback buffer ownership, cycle
collection, paused voices, EOF/replay, deduplication, stale buffer handles, and
PCM admission. Stream checks cover nonzero mixed samples, paused-owner admission,
stale handles, wrapper cycle collection, context prototypes, gain parameters, and
per-game MZ encryption. Synthetic mono/stereo fixtures at 22050, 44100, and 48000 Hz
compare resampled output against independently decoded source samples.
An additional worker invokes the real mixer callback concurrently with buffer
decoding, stream control, and wrapper collection on the main thread.

These tests validate CPU and ownership behavior. They do not establish device
audio quality, graphics presentation, or gameplay compatibility.

Run `node vita-runtime/tests/native/mz_stream.js /path/to/game/js/rmmz_core.js`
to check the adapter against an imported MZ core, including custom-loader guards,
stop/replay, ME completion, gain-node compatibility, and the buffered SE path.
The audio binary accepts an optional second Ogg path longer than 500 seconds to
check full-length decoding, EOF, looping, and the fixed queue bound.

Run `node vita-runtime/tests/native/mz_store.js /absolute/output/directory /path/to/game`
to check filesystem-backed localforage with the imported MZ compression code.
This covers restart with a new JavaScript context, write/rename failure recovery,
post-commit cleanup failures, namespace isolation, and deletion tombstones.
The driver stores compressed save strings; other localforage value types are
rejected. This test selects MZ's browser storage path; local-mode MZ continues
to use the engine's native filesystem save implementation.

For the target SDK's C++ mutex behavior, build the optional
`vita_pthread_check.elf` target in a Vita build directory. Package that ELF with
the SDK's normal ELF/SELF/VPK tools and run it in an isolated emulator profile.
It writes `ux0:/data/pthread-contract.txt`. PASS requires GCC's threading check
to be active and a second thread to fail to acquire a mutex held by the first.
The probe shares the runtime's `vita_pthreads` CMake interface, including compile
and link `-pthread` options. Linking only `-lpthread` is insufficient with SDKs
whose GCC threading check depends on a weak `pthread_cancel` reference.

Mixer-thread text diagnostics are opt-in through
`ux0:/data/audio_mixer_trace.flag`. Atomic audio counters remain available when
the trace is disabled; normal playback avoids repeated mixer text output.

Run `node vita-runtime/tests/native/mz_canvas_screen.js` to check Canvas screen
brightness attenuation, draw ordering, renderer guards, and context restoration
on failure. MZ screen fade commands use a WebGL ColorFilter; the Canvas adapter
paints the corresponding black overlay over map/battle spritesets, below message
windows. This restores brightness fades for opaque viewport scenes; arbitrary
shader color tones, flash filters, and transparent filtered subtrees remain
outside this adapter.

Run `node vita-runtime/tests/native/mz_canvas_tiles.js` for tile-cache invalidation,
blend/opacity fallback, shared memory budget, failed-image recovery, and disposal.
`mz_canvas_tiles.js` uses the native `__vitaGpuCanvas` capability and leaves CPU
Canvas on the direct tile path. Unchanged MZ layers at full opacity and unit scale
are flattened once in local coordinates. Element values, image identities, and
Bitmap texture revisions invalidate them, including animated tile changes.
Layer translation is applied during each final draw. Other blends, opacity,
rotation/scaling, incomplete bitmaps, oversized layers, and budget exhaustion
retain direct rendering. Surfaces are limited to 1024 by 1024, 4 MiB per layer,
and 8 MiB shared RGBA surface storage; native driver allocations and retired GPU
textures and canvases awaiting collection are additional. Destroying a layer
drops its cache ownership and budget; the native Canvas finalizer retires the
backing resources. Avoid resizing recently sampled cache surfaces during teardown.

Routine GPU Canvas allocation, retirement, backing restore/eviction and small-draw
traces are off by default. Opt in with `ux0:/data/gpu_canvas_trace.flag` for a
bounded diagnostic run. Backend setup errors, corruption reports, aggregate
operation counts and periodic memory/frame timing remain available.

The optional `vita_fbo_check.elf` target exercises vitaGL without game scripts.
It uses the runtime's precompiled Canvas shaders and repeats 32 cycles of
512 by 512 framebuffer creation, red GPU draw/readback,
CPU texture upload and attachment refresh, blue GPU draw/readback, and deferred
framebuffer/texture retirement with slot reuse. Package it as an isolated native
test executable. It writes a bounded `ux0:/data/fbo-contract.jsonl` and
`fbo-contract-result.json`, then waits for its supervisor to collect evidence.
The final display control should show blue. PASS requires the expected red/blue
pixels and zero GL errors. Completing cycles
without a crash is insufficient if readback returns stale CPU texture content.
Retain the library hash and emulator graphics settings alongside results; this
probe does not cover other Canvas shaders, concurrent surfaces, or game scene teardown.
