import json
from pathlib import Path
import tempfile
import unittest
from mz_gameplay import Driver


class GameplayDriverTests(unittest.TestCase):
    def run_state(self, state):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        root = Path(temporary.name)
        driver = Driver(root, root, {})
        driver.capture = lambda name: None
        keys = []
        driver.key = lambda key, reason: keys.append(key)
        snapshot = dict(tick=1, frame=10, ready=True, phase='victory', scene='Scene_Battle',
                        keysDown=[], actions=[], skillId=99, skillType=1, text='', windows=[])
        snapshot.update(state)
        (root/'gameplay_state.json').write_text(json.dumps(snapshot))
        return driver, keys

    def test_help_window_is_not_a_selection(self):
        driver, keys = self.run_state(dict(phase='shop', scene='Scene_Shop', windows=[
            dict(name='Window_Help', open=255),
            dict(name='Window_ShopCommand', open=255, index=0)]))
        driver.step()
        self.assertEqual(keys, [13])

    def test_skill_category_matches_the_selected_skill(self):
        driver, keys = self.run_state(dict(windows=[dict(name='Window_ActorCommand', open=255, index=0,
            list=[dict(symbol='skill', enabled=True, ext=2), dict(symbol='skill', enabled=True, ext=1)])]))
        driver.step()
        self.assertEqual(keys, [40])

    def test_missing_fixture_skill_fails_instead_of_stalling(self):
        driver, keys = self.run_state(dict(windows=[dict(name='Window_BattleSkill', open=255, index=0, data=[])]))
        with self.assertRaisesRegex(RuntimeError, 'absent'):
            driver.step()
        self.assertEqual(keys, [])

    def test_skill_grid_uses_columns(self):
        driver, keys = self.run_state(dict(windows=[dict(name='Window_BattleSkill', open=255, index=0, cols=2, data=[75, 99, 100])]))
        driver.step()
        self.assertEqual(keys, [39])


if __name__ == '__main__':
    unittest.main()
