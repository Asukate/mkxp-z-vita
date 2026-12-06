"""Normal keyboard route through Fear & Hunger's new-game setup in Vita3K."""
import json
import sys
import time
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parent))
from mz_gameplay import Driver as WindowDriver


class Driver(WindowDriver):
    def __init__(self, data, run, env):
        super().__init__(data, run, env)
        self.phase = 'opening'
        self.maps_seen = []
        self.menu_map = None
        self.movement_origin = None
        self.moved = False
        self.error = None

    def step(self):
        try:
            s = json.JSONDecoder().raw_decode((self.data/'fear_state.json').read_text())[0]
        except (OSError, ValueError):
            return
        self.latest = s
        if self.done or s['tick'] == self.tick:
            return
        self.tick = s['tick']
        if s['map'] and s['map'] not in self.maps_seen:
            self.maps_seen.append(s['map'])
        if s['error'] or s['stopped']:
            self.error = s['error'] or 'engine stopped'
            self.phase = 'error'; self.capture('fear-error'); self.done = True; return
        if time.monotonic() - self.state_logged >= 1:
            self.state_logged = time.monotonic(); self.record('state', s)
        if not s['ready'] or time.monotonic() < self.next_press_at or (self.data/'webview_test_key.txt').exists():
            return
        if s['keysDown'] or s['frame'] < self.last_input_frame + 2:
            return
        wins = [w for w in s['windows'] if w['open'] == 255]
        if s['scene'] == 'Scene_Title':
            w = next((w for w in wins if any(c.get('symbol') == 'newGame' for c in w['list'])), None)
            if w:
                target = next(i for i, c in enumerate(w['list']) if c.get('symbol') == 'newGame')
                self.choose(w, target, 'new game')
            return
        if s['scene'] == 'Scene_Name':
            w = next((w for w in wins if w['name'] == 'Window_NameInput'), None)
            if w:
                if w['index'] == 89:
                    self.key(13, 'confirm default name')
                elif w['index'] < 80:
                    self.key(38, 'name keyboard last row')
                else:
                    self.key(37, 'name keyboard OK')
            return
        if s['choices']:
            w = next((w for w in wins if w['name'] == 'Window_ChoiceList'), None)
            if w:
                # Choose the ordinary first option. Skip the optional story intro
                # only when its explicit yes/no prompt is visible.
                target = 1 if 'intro' in s['text'].lower() and s['choices'] == ['Sí', 'No'] else 0
                self.choose(w, target, 'visible opening choice')
            return
        if s['paused']:
            self.key(13, 'advance dialogue'); return
        if s['scene'] == 'Scene_Menu':
            self.menu_seen = True; self.capture('fear-menu'); self.key(27, 'close menu'); return
        p = s['player']
        # Character selection uses pictures and parallel events while the
        # ordinary player sprite is deliberately hidden.
        if s['scene'] == 'Scene_Map' and s['map'] in (2, 10) and p and p['movable']:
            self.key(13, 'continue character setup'); return
        if s['scene'] != 'Scene_Map' or not p or not p['movable'] or p['moving'] or s['brightness'] != 255 or p['transparent']:
            return
        self.phase = 'gameplay'; self.capture('fear-gameplay')
        if not self.menu_seen:
            self.menu_map = s['map']; self.key(27, 'open gameplay menu'); return
        if self.movement_origin is None:
            self.movement_origin = (s['map'], p['x'], p['y'])
        if s['map'] != self.movement_origin[0]:
            self.error = 'map changed before movement acceptance'
            self.phase = 'error'; self.done = True; return
        if (s['map'], p['x'], p['y']) != self.movement_origin:
            self.moved = True; self.phase = 'complete'; self.capture('fear-moved'); self.done = True; return
        self.key(40, 'normal movement in gameplay map')

    def result(self):
        return {'pass':self.phase == 'complete' and self.menu_seen and self.moved,
                'phase':self.phase, 'maps_seen':self.maps_seen,
                'menu_seen':self.menu_seen, 'movement_observed':self.moved,
                'error':self.error, 'latest':self.latest}
