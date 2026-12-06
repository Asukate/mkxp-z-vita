import json
from pathlib import Path
import tempfile
import unittest
from fearhunger_autoplay import Driver


class FearOpeningTests(unittest.TestCase):
    def fixture(self, **changes):
        temporary = tempfile.TemporaryDirectory(); self.addCleanup(temporary.cleanup)
        root = Path(temporary.name)
        driver = Driver(root, root, {})
        driver.capture = lambda name: None
        keys = []; driver.key = lambda key, reason: keys.append(key)
        state = dict(tick=1, frame=10, ready=True, scene='Scene_Map', map=10,
                     error=None, stopped=False, keysDown=[], text='', choices=[],
                     paused=False, brightness=255, windows=[],
                     player=dict(x=7, y=11, moving=False, movable=True, transparent=True))
        state.update(changes)
        (root/'fear_state.json').write_text(json.dumps(state))
        return driver, keys

    def test_hidden_character_setup_accepts_normal_input(self):
        driver, keys = self.fixture()
        driver.step()
        self.assertEqual(keys, [13])
        self.assertFalse(driver.result()['pass'])

    def test_still_held_key_does_not_receive_another_tap(self):
        driver, keys = self.fixture(keysDown=['ok'])
        driver.step()
        self.assertEqual(keys, [])

    def test_intro_skip_requires_the_explicit_prompt(self):
        window = dict(name='Window_ChoiceList', open=255, index=0, cols=1)
        driver, keys = self.fixture(text='¿Jugar Intro?', choices=['Sí', 'No'], windows=[window])
        driver.step()
        self.assertEqual(keys, [40])
        driver, keys = self.fixture(text='Otra pregunta', choices=['Sí', 'No'], windows=[window])
        driver.step()
        self.assertEqual(keys, [13])

    def test_title_is_not_gameplay_acceptance(self):
        driver, keys = self.fixture(scene='Scene_Title', map=72, windows=[
            dict(name='Window_TitleCommand', open=255, index=0, cols=1,
                 list=[dict(symbol='newGame')])])
        driver.step()
        self.assertEqual(keys, [13])
        self.assertFalse(driver.result()['pass'])

    def test_transfer_does_not_count_as_walking(self):
        driver, keys = self.fixture(map=74, player=dict(x=15, y=23, moving=False,
                                                      movable=True, transparent=False))
        driver.menu_seen = True
        driver.movement_origin = (1, 15, 22)
        driver.step()
        self.assertEqual(keys, [])
        self.assertFalse(driver.result()['pass'])
        self.assertEqual(driver.phase, 'error')


if __name__ == '__main__':
    unittest.main()
