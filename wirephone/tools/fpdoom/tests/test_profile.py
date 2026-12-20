#!/usr/bin/env python3

import json
import tempfile
import unittest
from pathlib import Path

import sys

TOOL_ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(TOOL_ROOT))

from profile_tools import ProfileError, load_profile, render_c_header


class ProfileTests(unittest.TestCase):
    def test_frozen_profile_and_header(self) -> None:
        profile = load_profile(TOOL_ROOT / "profile.json")
        self.assertTrue(profile.is_frozen)
        self.assertEqual(profile.data["demo"]["expected_gametics"], 5026)
        self.assertEqual(profile.data["demo"]["state_crc_format"], 2)
        self.assertEqual(profile.data["demo"]["expected_state_crc32"], "D8D332C8")
        self.assertRegex(profile.sha256, r"^[0-9a-f]{64}$")
        self.assertRegex(profile.crc32, r"^[0-9A-F]{8}$")

        header = render_c_header(profile)
        self.assertIn("WIPHONE_DOOM_STATE_CRC_FORMAT 2u", header)
        self.assertIn("WIPHONE_DOOM_EXPECTED_STATE_CRC_VALID 1", header)
        self.assertIn("WIPHONE_DOOM_EXPECTED_STATE_CRC32 0xD8D332C8u", header)
        self.assertIn("WIPHONE_DOOM_WAD_ADDRESS 0x00200000u", header)
        self.assertEqual(header.count("0x1D"), 1)

    def test_rejects_wad_outside_app0(self) -> None:
        data = json.loads((TOOL_ROOT / "profile.json").read_text(encoding="utf-8"))
        data["layout"]["wad_address"] = 0x640000
        with tempfile.TemporaryDirectory() as temporary:
            path = Path(temporary) / "profile.json"
            path.write_text(json.dumps(data), encoding="utf-8")
            with self.assertRaisesRegex(ProfileError, "outside app0"):
                load_profile(path)

    def test_rejects_unknown_state_crc_format(self) -> None:
        data = json.loads((TOOL_ROOT / "profile.json").read_text(encoding="utf-8"))
        data["demo"]["state_crc_format"] = 3
        with tempfile.TemporaryDirectory() as temporary:
            path = Path(temporary) / "profile.json"
            path.write_text(json.dumps(data), encoding="utf-8")
            with self.assertRaisesRegex(ProfileError, "state CRC format"):
                load_profile(path)

    def test_rejects_unknown_contract_field(self) -> None:
        data = json.loads((TOOL_ROOT / "profile.json").read_text(encoding="utf-8"))
        data["runtime"]["unexpected"] = 1
        with tempfile.TemporaryDirectory() as temporary:
            path = Path(temporary) / "profile.json"
            path.write_text(json.dumps(data), encoding="utf-8")
            with self.assertRaisesRegex(ProfileError, "keys mismatch"):
                load_profile(path)


if __name__ == "__main__":
    unittest.main()
