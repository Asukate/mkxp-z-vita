#!/usr/bin/env python3
"""Autoplay Look Outside's opening and bedroom/living-room transfer route.

Attach to an isolated Vita3K profile with lookoutside_observer.js installed in
its game fixture. All actions use the runtime's ordinary one-frame key mailbox.
"""
import hashlib
import json
import os
import subprocess
import time
from pathlib import Path

class Driver:

    def __init__(self, data, run, env):
        self.data, self.run, self.env = (data, run, env)
        self.last = 0
        self.tick = -1
        self.phase = 'window'
        self.window_attempt = 0
        self.lastmap = 0
        self.swaps = 0
        self.name_seen = False
        self.menu_seen = False
        self.menu_closed = False
        self.done = False
        self.screens = set()
        self.latest = None
        self.transfer_target = int(env.get('LOOK_TRANSFERS', '12'))
        self.start_mode = env.get('LOOK_START', 'new')
        if self.start_mode not in ('new', 'continue'):
            raise ValueError('LOOK_START must be new or continue')
        self.loaded_from_menu = False
        if self.start_mode == 'continue':
            self.phase = 'swaps'
        self.state_logged = 0
        self.last_input_frame = -1
        self.next_press_at = 0

    def key(self, key, reason):
        if (self.data / 'webview_test_key.txt').exists():
            return
        p = self.data / 'key.tmp'
        p.write_text(str(key))
        p.rename(self.data / 'webview_test_key.txt')
        self.last = time.monotonic()
        self.next_press_at = self.last + (1.2 if key in (13, 27) else 0.2)
        self.last_input_frame = self.latest.get('frame', -1) if self.latest else -1
        self.record('input', {'key': key, 'reason': reason})

    def record(self, event, detail):
        with (self.run / 'look-actions.jsonl').open('a') as f:
            f.write(json.dumps({'time': time.monotonic(), 'event': event, 'phase': self.phase, 'detail': detail}) + '\n')

    def capture(self, name):
        if name in self.screens:
            return
        self.screens.add(name)
        subprocess.run(['scrot', str(self.run / (name + '.png'))], env=self.env)
        self.record('capture', {'name': name})

    def step(self):
        p = self.data / 'look_state.json'
        if not p.exists():
            return
        try:
            s = json.JSONDecoder().raw_decode(p.read_text())[0]
        except (ValueError, OSError):
            return
        self.latest = s
        if s['tick'] == self.tick or self.done:
            return
        self.tick = s['tick']
        if time.monotonic() - self.state_logged >= 1:
            self.state_logged = time.monotonic()
            self.record('state', s)
        if not s['ready'] or time.monotonic() < self.next_press_at or (self.data / 'webview_test_key.txt').exists():
            return
        # A consumed mailbox acknowledges key-down, not the next-frame release.
        # Require a snapshot after that release before issuing another tap.
        if 'frame' in s and 'keysDown' in s:
            if s['keysDown'] or s['frame'] < self.last_input_frame + 2:
                return
        elif time.monotonic() - self.last < 1.2:
            return
        name = s['scene']
        wins = s['windows']
        w = wins[0] if wins else None
        if name == 'Scene_Title':
            if not w or w['open'] < 255:
                return
            target = 1 if self.start_mode == 'continue' else 0
            if w['index'] != target:
                self.key(40 if w['index'] < target else 38, 'select title command')
            else:
                self.key(13, 'continue saved game' if target else 'start new game')
            return
        if name == 'Scene_Load' and self.start_mode == 'continue':
            save_list = next((item for item in wins if item['name'] == 'Window_SavefileList'), None)
            if not save_list or save_list['open'] < 255:
                return
            self.loaded_from_menu = True
            if save_list['index'] > 0:
                self.key(38, 'select autosave')
            elif save_list['index'] == 0:
                self.key(13, 'load autosave')
            return
        if name == 'Scene_Name':
            self.name_seen = True
            self.phase = 'door'
            self.capture('look-name')
            idx = w['index'] if w else -1
            if idx == 89:
                self.key(13, 'confirm default name with keyboard OK')
            elif idx < 80:
                self.key(38, 'name keyboard upward to last row')
            else:
                self.key(37, 'name keyboard left to OK')
            return
        if name == 'Scene_Menu':
            self.menu_seen = True
            self.capture('look-menu')
            self.key(27, 'close menu')
            return
        if s['map'] == 5 and name == 'd' and w and (w.get('index') is not None):
            self.capture('look-mode')
            if w['index'] == 0:
                self.key(13, 'confirm visible Explorer mode first row')
            elif w['index'] < 0:
                self.key(40, 'select visible Explorer mode first row')
            else:
                self.key(38, 'move upward to Explorer mode')
            return
        if s['map'] == 5 and w and w['data']:
            labels = w['data']
            target = next((i for i, v in enumerate(labels) if v and 'Explorer' in v), None)
            if target is None:
                self.record('missing-mode', {'labels': labels})
                return
            self.capture('look-mode')
            if w['index'] != target:
                self.key(40 if w['index'] < target else 38, 'select Explorer mode')
            else:
                self.key(13, 'confirm Explorer mode')
            return
        if s['choices']:
            choice_id = hashlib.sha256(json.dumps(s['choices']).encode()).hexdigest()[:10]
            self.capture('look-choice-' + choice_id)
            if self.phase == 'window' and any(('look' in c.lower() for c in s['choices'])):
                target = next((i for i, c in enumerate(s['choices']) if "don't" in c.lower() or 'better not' in c.lower()), None)
                choice_window = next((w for w in wins if w.get('name') == 'Window_ChoiceList'), None)
                if target is None or choice_window is None:
                    self.record('choice-unresolved', {'choices': s['choices'], 'windows': wins})
                    return
                if choice_window['index'] != target:
                    self.key(40 if choice_window['index'] < target else 38, 'select displayed Do not look choice')
                else:
                    self.key(13, 'confirm Do not look')
                    self.phase = 'neighbor'
            else:
                self.key(13, 'confirm displayed default choice')
            return
        if s['text']:
            self.key(13, 'advance displayed dialogue')
            return
        if not s['canMove'] or s['moving']:
            return
        if s['map'] == 40:
            self.phase = 'neighbor'
        if s['map'] not in [2, 3]:
            return
        if s['map'] != self.lastmap:
            if self.lastmap in [2, 3]:
                self.swaps += 1
            self.lastmap = s['map']
            self.capture('look-map-' + str(s['map']) + '-visit-' + str(self.swaps))
            self.record('map-enter', {'map': s['map'], 'swaps': self.swaps})
            if s['map'] == 3:
                self.phase = 'swaps'
        if self.swaps >= self.transfer_target:
            opening_seen = self.name_seen if self.start_mode == 'new' else self.loaded_from_menu
            self.done = opening_seen and self.menu_seen
            if self.done:
                self.capture('look-complete')
                self.record('route-complete', {'swaps': self.swaps, 'name_seen': self.name_seen, 'menu_seen': self.menu_seen, 'loaded_from_menu': self.loaded_from_menu})
                return
        if s['map'] == 3 and (not self.menu_seen):
            self.key(27, 'open pause menu')
            return
        if self.phase == 'window' and s['map'] == 2:
            target = (7, 3)
            face = 8
        elif self.phase == 'neighbor' and s['map'] == 2:
            event = next((e for e in s.get('events', []) if e['id'] == 12), None)
            if not event:
                return
            target = (event['x'] + 1, event['y'])
            face = 4
        elif s['map'] == 2:
            target = (8, 9)
            face = 2
        else:
            target = (7, 4)
            face = 8
        x, y = target
        if (s['x'], s['y']) != (x, y):
            guides = s.get('targets', [])
            g = next((g for g in guides if (g['x'], g['y']) == target), None)
            if not g and self.phase == 'neighbor':
                direction = 6 if s['x'] < x else 4 if s['x'] > x else 2 if s['y'] < y else 8
                g = {'direction': direction}
            if g and g['direction']:
                self.key({2: 40, 4: 37, 6: 39, 8: 38}[g['direction']], 'walk toward ' + str(target))
                return
            self.record('path-blocked', {'target': target, 'position': [s['x'], s['y']]})
            return
        if s['dir'] != face:
            self.key({2: 40, 4: 37, 6: 39, 8: 38}[face], 'face interaction')
            return
        self.key(13, 'interact with window' if self.phase == 'window' else 'use bedroom door')
        if self.phase == 'window':
            self.window_attempt += 1

    def result(self):
        return {'done': self.done, 'phase': self.phase, 'swaps': self.swaps, 'transfer_target': self.transfer_target, 'start_mode': self.start_mode, 'loaded_from_menu': self.loaded_from_menu, 'name_seen': self.name_seen, 'menu_seen': self.menu_seen, 'latest': self.latest}

def main():
    import argparse
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--data-root', type=Path, required=True, help='Vita3K profile portable/fs/ux0/data')
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--transfers', type=int, default=12)
    parser.add_argument('--start', choices=('new', 'continue'), default='new', help='Use Continue and the autosave row for an existing test checkpoint')
    parser.add_argument('--deadline', type=int, default=420)
    parser.add_argument('--capture-display', help='Xvfb display used by the owned emulator')
    args = parser.parse_args()
    if args.transfers < 1 or args.transfers > 120:
        parser.error('transfers must be between 1 and 120')
    if not args.data_root.is_dir():
        parser.error('data-root must be an existing test profile')
    args.output.mkdir(parents=True, exist_ok=False)
    env = os.environ.copy()
    env['LOOK_TRANSFERS'] = str(args.transfers)
    env['LOOK_START'] = args.start
    if args.capture_display:
        env['DISPLAY'] = args.capture_display
    driver = Driver(args.data_root, args.output, env)
    if not args.capture_display:
        driver.capture = lambda name: None
    start = time.monotonic()
    last_tick = None
    changed = start
    reason = 'deadline'
    while time.monotonic() - start < args.deadline:
        driver.step()
        if driver.done:
            reason = 'route-complete'
            break
        if driver.latest and driver.latest['tick'] != last_tick:
            last_tick = driver.latest['tick']
            changed = time.monotonic()
        if time.monotonic() - changed > 30:
            reason = 'game-update-watchdog'
            break
        trace = args.output / 'look-actions.jsonl'
        if trace.exists() and trace.stat().st_size > 4 * 1024 * 1024:
            reason = 'trace-limit'
            break
        time.sleep(0.1)
    result = driver.result()
    result.update(reason=reason, elapsed=time.monotonic() - start)
    (args.output / 'look-result.json').write_text(json.dumps(result, indent=2))
    print(json.dumps({k: result[k] for k in ('done', 'reason', 'swaps', 'elapsed')}))
    return 0 if driver.done else 1
if __name__ == '__main__':
    raise SystemExit(main())
