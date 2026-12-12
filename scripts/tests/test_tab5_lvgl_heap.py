"""Keep Tab5 LVGL allocations off the builtin pool that crash-looped the room UI."""

import os
from pathlib import Path
import unittest


ROOT = Path(__file__).resolve().parents[2]
DEFAULTS = Path(os.environ.get("TAB5_SDKCONFIG", ROOT / "examples/m5stack-tab5-room-node/sdkconfig.defaults"))


def settings(text):
    values = {}
    for line in text.splitlines():
        line = line.strip()
        if line.startswith("# CONFIG_") and line.endswith(" is not set"):
            values[line[2:-len(" is not set")]] = "n"
        elif line.startswith("CONFIG_") and "=" in line:
            key, value = line.split("=", 1)
            values[key] = value
    return values


class Tab5LvglHeapTests(unittest.TestCase):
    def setUp(self):
        self.values = settings(DEFAULTS.read_text())

    def test_lvgl_uses_system_heap(self):
        self.assertEqual(self.values.get("CONFIG_LV_USE_CLIB_MALLOC"), "y")

    def test_builtin_pool_is_not_selected(self):
        self.assertNotEqual(self.values.get("CONFIG_LV_USE_BUILTIN_MALLOC"), "y")
        self.assertNotEqual(self.values.get("CONFIG_LV_USE_CUSTOM_MALLOC"), "y")

    def test_system_heap_can_spill_to_psram(self):
        self.assertEqual(self.values.get("CONFIG_SPIRAM"), "y")
        self.assertEqual(self.values.get("CONFIG_SPIRAM_USE_MALLOC"), "y")


if __name__ == "__main__":
    unittest.main()
