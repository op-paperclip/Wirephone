#!/usr/bin/env python3

import unittest
from pathlib import Path

TOOL_ROOT = Path(__file__).resolve().parents[1]


class FlashSafetyContractTests(unittest.TestCase):
    def test_target_flash_has_one_write_and_no_erase_command(self) -> None:
        source = (TOOL_ROOT / "flash_target.py").read_text(encoding="utf-8")
        self.assertEqual(source.count('"write_flash"'), 1)
        self.assertNotIn('"erase_flash"', source)
        self.assertNotIn('"erase_region"', source)
        self.assertIn('"0x10000"', source)
        self.assertIn('"0x200000"', source)

    def test_restore_flash_only_writes_app0(self) -> None:
        source = (TOOL_ROOT / "flash_restore.py").read_text(encoding="utf-8")
        self.assertEqual(source.count('"write_flash"'), 1)
        self.assertNotIn('"erase_flash"', source)
        self.assertNotIn('"erase_region"', source)
        self.assertEqual(source.count('"0x10000"'), 1)
        self.assertNotIn('"0x200000"', source)


if __name__ == "__main__":
    unittest.main()
