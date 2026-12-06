import json
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

from lookoutside_autoplay import Driver


class AutoplayInputTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        root = Path(self.temp.name)
        self.data = root / "data"
        self.output = root / "output"
        self.data.mkdir()
        self.output.mkdir()
        self.driver = Driver(self.data, self.output, {"LOOK_TRANSFERS": "2"})
        self.clock = 100.0
        clock = patch("lookoutside_autoplay.time.monotonic", lambda: self.clock)
        clock.start()
        self.addCleanup(clock.stop)
        self.driver.capture = lambda name: None
        self.mailbox = self.data / "webview_test_key.txt"
        self.state = {
            "tick": 0, "frame": 10, "keysDown": [], "ready": True,
            "scene": "Scene_Title", "map": 0, "x": 0, "y": 0, "dir": 2,
            "moving": False, "canMove": False, "text": "", "choices": [],
            "windows": [{"name": "Window_TitleCommand", "index": 0,
                         "open": 255, "list": ["New Game", "Continue"],
                         "data": []}], "targets": [],
        }

    def observe(self, **updates):
        self.clock += 2
        self.state.update(updates)
        self.state["tick"] += 1
        # Vita3K may retain a previous longer file's tail after a shorter write.
        (self.data / "look_state.json").write_text(
            json.dumps(self.state) + "old trailing bytes"
        )
        self.driver.step()

    def test_next_press_requires_an_observed_release(self):
        self.observe()
        self.assertEqual(self.mailbox.read_text(), "13")
        self.observe(frame=11, keysDown=["ok"])
        self.assertEqual(self.mailbox.read_text(), "13")
        self.mailbox.unlink()  # Runtime has consumed key-down.
        self.observe(frame=12, keysDown=["ok"])
        self.assertFalse(self.mailbox.exists())
        self.observe(frame=13, keysDown=[])
        self.assertEqual(self.mailbox.read_text(), "13")

    def test_title_fade_does_not_consume_the_start_action(self):
        self.observe(ready=False)
        self.assertFalse(self.mailbox.exists())
        self.observe(frame=12, ready=True)
        self.assertEqual(self.mailbox.read_text(), "13")

    def test_transfer_count_requires_opening_and_menu(self):
        self.driver.phase = "swaps"
        self.driver.name_seen = True
        for frame, map_id in [(10, 2), (12, 3), (14, 2)]:
            self.observe(frame=frame, map=map_id, scene="Scene_Map",
                         x=8, y=9, canMove=True, windows=[])
            self.mailbox.unlink(missing_ok=True)
        self.assertEqual(self.driver.result()["swaps"], 2)
        self.assertFalse(self.driver.result()["done"])
        self.driver.menu_seen = True
        self.observe(frame=16)
        self.assertTrue(self.driver.result()["done"])


if __name__ == "__main__":
    unittest.main()
