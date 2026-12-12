# Fear & Hunger gameplay probes for the MV test runtime

These are standalone **test-only** input drivers. They supplement the opening autoplay test. Each file starts from a fresh fixture and temporarily replaces input, random numbers and ordinary save entry points. Use an isolated game copy with a separate empty save directory, including on PC. Plugins can write files outside the stock save interface.

| Driver | Workload |
|---|---|
| `bosses.js` | Starts the party with a second actor, a skill and items. Walks two maps using passability and real direction inputs. Opens Items and Skills. Sets up a real boss troop and drives the command and target windows, then counts player and enemy actions and impacts. |
| `menu11.js` | First game only. Transfers to map 11 at (10,8), opens and closes the item and skill menus eight times, and logs the scene, snapshot calls and full-screen JS reads. This is a reproduction attempt for #59. It does not simulate a fragmented Vita heap. |

The first game uses maps 5 and 80 and troop 135 (Crow Mauler). Termina uses maps 14 and 39 and troop 219 (Rher). Check these IDs for other editions. The benchmark starts encounters directly. It permits normal damage and death, and stops at 1,500 battle updates, a new input phase at turn three, or battle exit. A successful route means both sides acted. It does not require a victory. The v3 driver resets the PRNG both at encounter setup and at battle start. Different event timing can still change the commands.

## Running

- In an isolated TEST build, set `gameFolder` directly to the game. Use the runtime's existing benchmark hook to load exactly one file as `runtime_bench.js` after plugins and before startup. The stock development hook checks `ux0:/data/runtime_bench.flag` and `ux0:/data/runtime_bench.js`. Those paths affect other launches too. Save existing inputs before staging, run only the intended game and restore the prior files after retrieving the log. A dedicated test package can redirect the two paths to the app instead. Disable profiling wrappers for timing runs.
- For a PC route check, inject the same file after MV plugins and before the title. Capture console output through the `[fh] COMPLETE` line. PC timing cannot predict Vita performance.
- Both drivers set `window.__hrpgBenchDone` after emitting completion. A timeout, incomplete route or mismatched pair must be investigated before interpreting deltas.

## Comparing logs

Run from this directory with Python 3. The arguments are runtime logs, captured console output, or directories containing runtime.log or console.log.

```sh
python3 compare.py control/runtime.log
python3 compare.py control/runtime.log candidate/runtime.log
python3 compare.py repeated-menu/runtime.log
```

Keep game version, driver, device clocks, build flags and cache state consistent. Repeat in reverse order to check cache and cold startup effects. The comparator checks scenes, step totals, action order, random draw counters, party state, sampled positions and outcomes. It rejects missing completion and returns nonzero on mismatches. Review any plugin warnings separately.

FPS counts frames actually rendered per elapsed second. UPS counts scene updates, including catch-up ticks. Frame intervals are in milliseconds. Transfers, battle entry and menu transitions include blocking work. Inspect the slower frames and native allocation log alongside the average. The browser's `getImageData` counter cannot observe every native readback.
