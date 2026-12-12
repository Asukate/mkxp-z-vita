# Real-game autoplay

## Fear & Hunger gameplay benchmarks

[Seeded boss encounters and the map 11 menu loop](fearhunger/README.md)
exercise both games through the optional benchmark hook. Use the log checker
to verify movement, inputs, scene transitions and combat before comparing FPS.

## Fear & Hunger opening

`fearhunger_autoplay.py` drives a fresh MV new game with ordinary keyboard input,
chooses the first character and setup choices, confirms the default name, and
skips the optional story intro through its explicit Spanish yes/no prompt.
It requires a dungeon gameplay map outside setup maps 2 and 10, a menu visit,
and observed player movement to report success. This route targets the Spanish
1.4.1 game data with MV 1.6.0; other translations and setup variants need route
review. A stopped engine or observed exception reports failure.

Install `fearhunger_observer.js` as a final test-only plugin in an isolated
copy. Do not append executable MV probes to `plugins.js`, which the runtime
loads before the engine globals. The observer writes `fear_state.json` at most
four times per second and records scene, player, choices, picture/tone state,
windows and exceptions without changing game state. Use the importable
`Driver(data, run, env)` contract with the same bounded supervisor described
below. Preserve the source game and PC saves; exclude research plugins and
start with empty test saves. Opening/menu/movement acceptance does not establish
battle, save/load, effect fidelity, or physical Vita support. Compare CPU/GPU
using identical source and package hashes and retained emulator settings.
Enable framebuffer surface synchronization in Vita3K (`disable-surface-sync:
false`) for GPU Canvas tests that use CPU compositing or pixel readback. Use
the standalone `vita_fbo_check.elf` contract to verify GPU draw/readback under
the selected profile; a visually correct title alone does not establish it.

## Look Outside opening

`lookoutside_autoplay.py` drives the opening, default-name confirmation, pause
menu, and bedroom/living-room transfers with ordinary one-frame key presses.
`lookoutside_observer.js` observes scene, dialogue, window selection, and player
movement every 250 ms. It does not change event commands, story state, player
position, saves, or the game clock.

Use an isolated Vita3K game fixture. Append the observer to that fixture's
`js/plugins.js` after the plugin list, then launch a runtime build supporting the
input mailbox described in [TESTING.md](../../TESTING.md). Keep the original
game and its saves outside the test profile.

```sh
python3 tests/emulator/lookoutside_autoplay.py \
  --data-root /path/to/profile/portable/fs/ux0/data \
  --output /path/to/new/result-directory \
  --transfers 12 --deadline 420 --capture-display :110
```

The driver selects Explorer mode and the displayed "Don't look" choice, follows
the opening dialogue and name keyboard, and opens/closes the pause menu before
counting transfers. Input waits for mailbox consumption, an observed released
game frame, a new observation, scene readiness, and movement completion.
Confirm/Cancel retain a 1.2-second minimum gap; direction presses can follow
released frames sooner. Missing or stalled observations stop
the driver after 30 seconds. A deadline and 4 MiB trace limit bound each run.
Distinct choices and map visits receive screenshots when a capture display is
specified; snapshots are logged at most once per second. The observer emits no
repeated state logs.

Exit status zero requires the requested transfers, name confirmation, and menu
visit. `look-result.json` and `look-actions.jsonl` retain the result and inputs.
The standalone driver attaches to an existing emulator and leaves its process
running; the caller owns emulator shutdown and evidence retrieval. Omit
`--capture-display` when screenshots are not needed.

The importable `Driver(data_root, output_directory, environment)` class supports
integration with an emulator lifecycle runner. Set `LOOK_TRANSFERS` in its
environment to choose the transfer count. The caller must enforce the same
deadline, observation watchdog, and trace bound.

Use `--start continue` with a retained test autosave to skip the opening for
transfer-only stress tests. The caller must seed the isolated profile with that
checkpoint before launch. This mode selects Continue and the autosave row through
the normal menus, requires observing Scene_Load, and reports `loaded_from_menu`
separately from `name_seen`. Keep checkpoint hashes in the run manifest. It does
not replace fresh-opening tests when diagnosing failures during the opening.
For an integrated runner, set `LOOK_START=continue`.

Run the input/observer regression checks from the repository root:

```sh
python3 -m unittest discover -s vita-runtime/tests/emulator -p 'test_*.py'
node vita-runtime/tests/emulator/test_lookoutside_observer.js
```

## Map transfer sweep

`map_sweep.py` and `map_sweep_probe.js` test map loading and updating by
teleporting with `Game_Player.reserveTransfer`, requesting map reload, and
entering `Scene_Map`. An empty staging scene stops the previous map before
restoring game objects, so its events cannot read the destination map data.
After the measured dwell, the departing test scene is allowed to unload even
if an encounter effect is pending; replacing a battle destination otherwise
prevents its timer from advancing and can leave the old map busy forever.
This boundary does not bypass events or scene readiness during the dwell.
A scripted redirect is acknowledged only after its destination scene settles;
a reserved transfer alone does not permit the next checkpoint restoration.
This is a separate, opt-in smoke test. It restores a
serialized snapshot of the loaded test autosave before every map. Map events
remain active, so a scripted departure is reported as `redirected`, rather
than a successful dwell. Plugin globals outside MZ save contents persist within
an emulator session. Entry under a single early-game checkpoint does not test
all story-dependent event pages, routes, combat, or physical Vita performance.

The normal sweep includes MapInfos entries with map JSON files, excluding
reviewed orphan maps in `map_sweep_exclusions.json`. Exclusions require both
the game title and exact map hash to match; map 19 in other games or an altered
Look Outside map is retained. `--include-excluded` permits deliberate diagnostic
visits. `excluded.json` records every omission and its reason. The reviewed
Look Outside data produces 472 normal test maps. The sweep prefers
an in-bounds destination from a fixed incoming event transfer, otherwise an
unoccupied tile nearest the centre. These coordinates are not a passability
proof; maps without known entrances receive `centre-fallback` in the report.
A successful dwell requires at least 60 game updates and the requested wall
time, with no intervening departure. Each result records the map JSON hash,
landing coordinates, scene, event interpreter state, dwell frames, and a
screenshot. `inventory.json` can be generated without launching anything:

```sh
python3 tests/emulator/map_sweep.py --game /path/to/game --output /path/to/new/sweep
```

For autorun, supply an owned emulator runner, the known-good test checkpoint,
and VPK. The runner contract is the existing `Driver(data, run, env)` lifecycle:
copy assets into an isolated fixture, append `TEST_PROBE` after the plugin list,
load `TEST_AUTOPLAY_SOURCE`, call `step()` until `done` or a bounded deadline,
stop its own emulator, and retain `look-result.json` and `exit.json` under
`emulator-<lane>` beside the runner. It must impose a 30-second update watchdog,
1 MiB emulator log limit, 4 MiB native/driver log limits, use one shared emulator
installation, and retire only hash-verified unchanged fixture assets after exit.
The private validation runner implements this contract.

```sh
python3 tests/emulator/map_sweep.py \
  --game /path/to/game --output /path/to/new/sweep \
  --runner /path/to/run_emulator.py --seed /path/to/test-autosave-directory \
  --vpk /path/to/runtime.vpk --dwell 5
```

`--maps 2,3,6` selects a subset. Results are persisted before each request and
after each map. The supervisor resumes remaining maps in a fresh emulator
session after a watchdog, timeout, or process exit. A watchdog is a suspected
stall, not proof of a native crash; inspect the retained abort/log evidence.
An unreadable checkpoint stops the sweep without blaming the first map.
Use test-profile saves only; never point this runner at an original game install.

Add `--timing` to collect aggregate `SceneManager.updateScene` and
`PIXI.CanvasRenderer.render` time by scene, map, and transition readiness.
The fixture writes `canvas_timing.json` at most once per second, and the final
driver result includes its latest valid JSON snapshot. Nested Canvas renders
are charged to the outer call. Millisecond clock resolution is useful for
aggregate costs; logic calls are simulation updates, not native presentation
frames. Compare with native `[fps]` windows and GPU operation counters, using
the same package, source hashes, checkpoint, coordinates, dwell, emulator,
and graphics settings. Select CPU/GPU through the caller's Canvas flag and
retain that selection in its manifest. Renderer timing measures submission;
queued GPU execution can appear in native presentation time.

```sh
node vita-runtime/tests/emulator/test_canvas_timing_probe.js
```

## Stock MZ gameplay gate

Append `mz_gameplay_probe.js` to a disposable stock MZ fixture without game plugins and
use `mz_gameplay.py` as the runner's `TEST_AUTOPLAY_SOURCE`. The fixture requires
a map without blocking events, a magic-capable actor, an affordable single-target
magic skill, a healing item, an alternate compatible weapon, and troop 1. Use
turn-based combat and test copies of the database/assets. The probe sets up test
party/inventory/state, seeds random numbers, and creates a save in slot 91.
It alters test data and state; never install it in a source game or real save lane.

The gate checks item healing/consumption, equipment ownership, status application,
a purchase through shop windows, save/load restoration of variables, switches,
gold, items, HP, status, equipment and map, then normal battle skill/attack actions
to victory, including the selected skill's MP cost. A second battle starts the
actor at 1 HP and 1 DEF, chooses Guard, and waits for
enemy damage to reach Scene_Gameover. The host uses ordinary key mailbox input;
it never directly sets enemy HP or forces a victory result. `gameplay_state.json`
records each assertion, battle action and engine exception. Complete requires all
checks and the final Gameover scene. These are engine/API and selected UI gates;
they do not cover a commercial game's plugins, all states/skills, save/load menu
navigation, Effekseer visuals, other engine versions, or physical Vita behavior.

The same probe supports MV scene-start and fade fields, MV's skill type API,
and synchronous save/load return values. For MV, install it as a test plugin;
the runtime loads `plugins.js` before the engine globals exist. Keep the engine
version, core file hashes, adapted fixture data and animation limitations in
the fixture manifest. MV/MZ readiness regression:

```sh
node vita-runtime/tests/emulator/test_gameplay_scene_state.js
```

## MV/MZ resource lifecycle probe

`resource_stress_probe.js` is an opt-in script for isolated game copies. Configure
`globalThis.__vitaResourceStressConfig` before loading it, and have an opening
driver set `__vitaStressOpeningReady = true` after reaching a ready gameplay menu.
The probe closes that menu with ordinary input, saves a checkpoint, changes one
gold, reloads and checks the party, inventory, map and player position. It then
repeats battle setup/abort/map return, reloading the checkpoint after each battle.
Finally it transfers to the configured maps, dwells, reloads the checkpoint and
holds the final menu. Original battle rules and party statistics are preserved.

Checkpoint loading first enters the stock load scene, so the old map terminates
before its game objects are replaced. The normal load-success path then reloads
the map and runs the engine's after-load hooks.

```js
globalThis.__vitaResourceStressConfig = {
    enabled: true, output: 'ux0:/data/isolated-test/resource-result.json',
    saveId: 91, cycles: 3, troopId: 1,
    maps: [{map: 2, x: 4, y: 5}],
    deadlineMs: 900000, phaseDeadlineMs: 180000,
    firstBattleHoldMs: 30000, battleHoldMs: 3000, mapHoldMs: 5000
};
```

Use a reserved save slot in a disposable fixture, preserve its prior contents,
and verify configured troop/map assets and transfer coordinates beforehand.
Forced battle aborts and map transfers test rendering/resource turnover;
ordinary combat outcomes and progression need separate gameplay routes. Map
redirects or missing progression state are test outcomes, not automatic engine
crash verdicts. Each dwell requires at least eight updates. Deadlines, bounded
assertion/event arrays, caught exceptions and save/load failures produce a failed
result. A host supervisor must also bound a native stall where updates stop.
`__vitaStressOpeningError` lets the opening driver stop the probe on failure.

The MV synchronous and MZ asynchronous persistence/error regression runs with:

```sh
node vita-runtime/tests/emulator/test_resource_stress_probe.js
```
