"""Drive stock MZ shop and battle windows in a disposable fixture."""
import json
import time
import sys
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parent))
from lookoutside_autoplay import Driver as BaseDriver


class Driver(BaseDriver):
    def choose(self, window, target, reason):
        index = window['index']
        columns = window.get('cols', 1)
        if index >= 0 and index % columns != target % columns:
            key = 39 if index % columns < target % columns else 37
        else:
            key = 40 if index < target else 38 if index > target else 13
        self.key(key, reason)

    def step(self):
        try:
            s = json.JSONDecoder().raw_decode((self.data/'gameplay_state.json').read_text())[0]
        except (OSError, ValueError):
            return
        self.latest = s
        if self.done or s['tick'] == self.tick:
            return
        self.tick = s['tick']; self.phase = s['phase']
        if self.phase in ('error', 'complete'):
            self.capture('gameplay-' + self.phase); self.done = True; return
        if time.monotonic() - self.state_logged >= 1:
            self.state_logged = time.monotonic(); self.record('state', s)
        if not s['ready'] or time.monotonic() < self.next_press_at or (self.data/'webview_test_key.txt').exists():
            return
        if s['keysDown'] or s['frame'] < self.last_input_frame + 2:
            return
        windows = [w for w in s['windows'] if w['open'] == 255 and isinstance(w.get('index'), int)]
        w = windows[0] if windows else None
        if s['scene'] == 'Scene_Title' and w:
            self.choose(w, 0, 'start fixture new game')
        elif self.phase == 'leave-shop':
            self.key(27, 'leave completed shop')
        elif self.phase == 'shop' and w:
            self.capture('gameplay-shop')
            self.choose(w, 0 if w['name'] != 'Window_ShopNumber' else w['index'], 'buy one recovery item')
        elif s['scene'] == 'Scene_Battle':
            self.capture('gameplay-' + self.phase)
            if not w:
                if s['text']:
                    self.key(13, 'advance battle result')
                return
            if w['name'] == 'Window_PartyCommand':
                self.choose(w, 0, 'fight')
            elif w['name'] == 'Window_ActorCommand':
                used_skill = any(a['actor'] and a['phase'] == 'victory' and a['item'] == s['skillId'] for a in s['actions'])
                symbol = 'guard' if self.phase == 'defeat' else 'attack' if used_skill else 'skill'
                target = next((i for i, c in enumerate(w['list']) if c['symbol'] == symbol and c['enabled']
                               and (symbol != 'skill' or c['ext'] == s['skillType'])), None)
                if target is not None:
                    self.choose(w, target, 'select ' + symbol)
            elif w['name'] == 'Window_BattleSkill':
                if s['skillId'] in w['data']:
                    self.choose(w, w['data'].index(s['skillId']), 'select fixture magic skill')
                else:
                    raise RuntimeError('Fixture skill is absent from the selected skill category')
            else:
                self.choose(w, max(0, w['index']), 'confirm battle target or result')

    def result(self):
        return dict(done=self.done, complete=bool(self.latest and self.latest['phase'] == 'complete'), latest=self.latest)
