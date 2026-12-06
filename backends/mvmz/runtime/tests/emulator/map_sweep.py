#!/usr/bin/env python3
"""Map transfer smoke tests for isolated MZ fixtures, using a fixed checkpoint."""
import hashlib
import json
import os
import time
import sys
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parent))
from lookoutside_autoplay import Driver as OpeningDriver


def inventory(game):
    """Prefer incoming fixed transfer coordinates; otherwise an unoccupied tile near centre.

    Bounds are checked here and by the guest. Passability is reported as unknown:
    event/script transfers and tileset flags cannot be resolved by this inventory.
    """
    folder = Path(game) / 'data'
    infos = json.loads((folder / 'MapInfos.json').read_text())
    maps = {int(p.stem[3:]): (p, json.loads(p.read_text()))
            for p in sorted(folder.glob('Map[0-9]*.json'))}
    incoming = {}
    for _, m in maps.values():
        for event in m.get('events', []):
            if not event:
                continue
            for page in event['pages']:
                for command in page['list']:
                    p = command['parameters']
                    if command['code'] == 201 and len(p) >= 4 and p[0] == 0:
                        incoming.setdefault(p[1], []).append((p[2], p[3]))
    result = []
    for mid, (path, m) in sorted(maps.items()):
        if mid >= len(infos) or not infos[mid]:
            continue
        width, height = m['width'], m['height']
        if width < 1 or height < 1:
            raise ValueError(f'Invalid map dimensions: {mid}')
        entries = [(x, y) for x, y in incoming.get(mid, []) if 0 <= x < width and 0 <= y < height]
        occupied = {(e['x'], e['y']) for e in m['events'] if e}
        if entries:
            x, y = entries[0]; kind = 'incoming-transfer'
        else:
            x, y = min(((x, y) for y in range(height) for x in range(width)),
                       key=lambda t: (t in occupied, abs(t[0] - width//2) + abs(t[1] - height//2)))
            kind = 'centre-fallback'
        result.append(dict(map=mid, name=infos[mid]['name'], x=x, y=y, width=width,
                           height=height, landing=kind, sha256=hashlib.sha256(path.read_bytes()).hexdigest()))
    return result


def select_sweep_maps(game, rows, include_excluded=False):
    """Keep exclusions specific to a game title and exact reviewed map contents."""
    if include_excluded:
        return rows, []
    system = Path(game) / 'data' / 'System.json'
    title = json.loads(system.read_text()).get('gameTitle') if system.is_file() else None
    rules = json.loads(Path(__file__).with_name('map_sweep_exclusions.json').read_text())
    selected, excluded = [], []
    for row in rows:
        match = next((r for r in rules if r['game_title'] == title and
                      r['map'] == row['map'] and r['sha256'] == row['sha256']), None)
        if match:
            excluded.append(dict(row, reason=match['reason']))
        else:
            selected.append(row)
    return selected, excluded


class Driver(OpeningDriver):
    """Compatible with the bounded emulator runner's Driver interface."""
    def __init__(self, data, run, env):
        super().__init__(data, run, env)
        self.maps = json.loads(Path(env['MAP_SWEEP_PLAN']).read_text())
        if not self.maps:
            raise ValueError('Empty map plan')
        self.index = 0; self.results = []; self.active = None; self.booted = False
        self.seq = 0; self.sent = 0; self.dwell = float(env.get('MAP_DWELL', '5'))
        if not 1 <= self.dwell <= 60:
            raise ValueError('MAP_DWELL must be between 1 and 60 seconds')
        self.phase = 'checkpoint'
        self.started = time.monotonic(); self.startup_error = None

    def step(self):
        if self.done:
            return
        if not self.booted:
            if time.monotonic() - self.started > 120:
                self.startup_error = 'Checkpoint startup timeout'
                self.done = True; self.persist(); return
            try:
                opening = json.JSONDecoder().raw_decode((self.data / 'look_state.json').read_text())[0]
            except (OSError, ValueError):
                opening = None
            if (self.loaded_from_menu and opening and opening['scene'] == 'Scene_Map'
                    and opening['ready'] and opening['canMove'] and not opening.get('keysDown')
                    and not (self.data / 'webview_test_key.txt').exists()):
                self.booted = True; self.phase = 'map-sweep'
            else:
                super().step()
                return
        path = self.data / 'map_state.json'
        try:
            state = json.JSONDecoder().raw_decode(path.read_text())[0]
        except (OSError, ValueError):
            return
        self.latest = state
        if self.active is not None:
            if state['seq'] == self.seq and state['phase'] in ('complete', 'error', 'redirected', 'engine-error'):
                self.finish(state['phase'], state)
                if state['phase'] == 'engine-error':
                    self.done = True
            elif time.monotonic() - self.sent > 75:
                self.finish('transfer-timeout', state)
                # A loading scene may still be alive; restart before testing more maps.
                self.done = True
            return
        if self.index == len(self.maps):
            self.done = True
            return
        self.active = self.maps[self.index]; self.seq += 1; self.sent = time.monotonic()
        command = dict(self.active, seq=self.seq, dwell=self.dwell)
        tmp = self.data / 'map_request.tmp'; tmp.write_text(json.dumps(command))
        tmp.rename(self.data / 'map_request.json')
        self.record('map-request', command)
        self.persist()

    def finish(self, status, state):
        self.results.append(dict(self.active, status=status, state=state,
                                 seconds=round(time.monotonic()-self.sent, 3)))
        self.capture('map-%03d-%s' % (self.active['map'], status))
        self.record('map-result', self.results[-1])
        self.active = None; self.index += 1; self.persist()

    def persist(self):
        (self.run / 'map-results.json').write_text(json.dumps(self.result(), indent=2))

    def result(self):
        timing = None
        try:
            timing = json.JSONDecoder().raw_decode((self.data/'canvas_timing.json').read_text())[0]
        except (OSError, ValueError):
            pass
        return dict(done=self.done, complete=len(self.results) == len(self.maps),
                    results=self.results, active=self.active, latest=self.latest,
                    tested=len(self.results), planned=len(self.maps), startup_error=self.startup_error,
                    timing=timing)


def main():
    import argparse
    import subprocess
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--game', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--runner', type=Path, help='Owned emulator runner accepting lane and seconds; see README')
    parser.add_argument('--seed', type=Path)
    parser.add_argument('--vpk', type=Path)
    parser.add_argument('--maps', help='Comma-separated map IDs; default all MapInfos entries with files')
    parser.add_argument('--include-excluded', action='store_true',
                        help='Include reviewed orphan maps for deliberate diagnostics')
    parser.add_argument('--dwell', type=float, default=5)
    parser.add_argument('--timing', action='store_true', help='Aggregate logic and Canvas render timing in the fixture')
    args = parser.parse_args()
    if not 1 <= args.dwell <= 60:
        parser.error('dwell must be between 1 and 60')
    plan, excluded = select_sweep_maps(args.game, inventory(args.game), args.include_excluded)
    if args.maps:
        ids = {int(x) for x in args.maps.split(',')}
        plan = [m for m in plan if m['map'] in ids]
        if ids != {m['map'] for m in plan}:
            if ids & {m['map'] for m in excluded}:
                parser.error('Requested map is excluded; use --include-excluded for diagnostics')
            parser.error('Unknown map ID')
    args.output.mkdir(parents=True, exist_ok=False)
    (args.output/'inventory.json').write_text(json.dumps(plan, indent=2))
    (args.output/'excluded.json').write_text(json.dumps(excluded, indent=2))
    if not args.runner:
        print(f'Inventoried {len(plan)} maps'); return 0
    if not args.seed or not args.vpk:
        parser.error('--runner requires --seed and --vpk')
    here = Path(__file__).resolve().parent
    probe = args.output/'probe.js'
    probe.write_text((here/'lookoutside_observer.js').read_text() + '\n' + (here/'map_sweep_probe.js').read_text())
    if args.timing:
        with probe.open('a') as f:
            f.write('\n' + (here/'canvas_timing_probe.js').read_text())
    env = os.environ.copy()
    env.update(TEST_GAME=str(args.game.resolve()), TEST_LOOK='1', LOOK_START='continue',
               TEST_SEED_SAVE_DIR=str(args.seed.resolve()), VPK_INPUT=str(args.vpk.resolve()),
               TEST_AUTOPLAY_SOURCE=str(Path(__file__).resolve()), TEST_PROBE=str(probe.resolve()),
               MAP_DWELL=str(args.dwell))
    results = []; batch = 0; interruptions = []; retries = {}
    while plan:
        batch += 1
        pending = args.output/f'pending-{batch}.json'; pending.write_text(json.dumps(plan))
        env['MAP_SWEEP_PLAN'] = str(pending.resolve())
        lane = args.output.name + f'-{batch}'
        run = args.runner.parent / ('emulator-' + lane)
        duration = 150 + len(plan) * (75 + args.dwell)
        subprocess.run(['python3', str(args.runner), lane, str(int(duration))], env=env, check=True)
        record = json.loads((run/'look-result.json').read_text())
        exit_info = json.loads((run/'exit.json').read_text())
        results.extend(record['results'])
        tested = {r['map'] for r in record['results']}
        active = record['active']
        if active:
            # A watchdog/deadline is not automatically a native crash.
            reason = exit_info['stop_reason']
            if reason == 'deadline' and exit_info['elapsed'] < duration - 1:
                reason = 'emulator-exited'
            if reason in ('emulator-log-limit', 'runtime-log-limit', 'autoplay-trace-limit'):
                # Storage safeguards are run interruptions, not map crash verdicts.
                interruptions.append(dict(active, reason=reason, evidence=str(run)))
                (args.output/'interruptions.json').write_text(json.dumps(interruptions, indent=2))
                retries[active['map']] = retries.get(active['map'], 0) + 1
                if retries[active['map']] >= 2:
                    results.append(dict(active, status=reason, state=record['latest'], evidence=str(run)))
                    tested.add(active['map'])
            else:
                results.append(dict(active, status=reason, state=record['latest'], evidence=str(run)))
                tested.add(active['map'])
        if not tested and not active:
            raise RuntimeError(f'Checkpoint failed before a map request; evidence: {run}')
        plan = [m for m in plan if m['map'] not in tested]
        for r in results:
            r.setdefault('evidence', str(run))
        (args.output/'results.json').write_text(json.dumps(results, indent=2))
        print(f'Tested {len(results)}; remaining {len(plan)}', flush=True)
    return 0 if all(r['status']=='complete' for r in results) else 1

if __name__ == '__main__':
    raise SystemExit(main())
