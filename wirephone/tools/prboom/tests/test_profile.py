from __future__ import annotations

import json
import sys
import tempfile
import unittest
from pathlib import Path

TOOL_ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(TOOL_ROOT))

from profile_tools import ProfileError, load_profile, render_c_header


class ProfileTests(unittest.TestCase):
    def test_frozen_prboom_contract(self) -> None:
        profile = load_profile(TOOL_ROOT / "profile.json")
        demo = profile.data["demo"]
        self.assertEqual(demo["expected_gametics"], 5026)
        self.assertEqual(demo["expected_commands"], 5026)
        self.assertEqual(demo["expected_markers"], 1)
        self.assertEqual(demo["state_crc_format"], 3)
        self.assertEqual(
            demo["state_crc_format_name"],
            "retro-go-prboom-2.5.0-canonical-v3",
        )
        self.assertEqual(demo["expected_state_crc32"], "45D222B5")
        self.assertEqual(
            demo["checkpoints"],
            {
                "1": "284705B3",
                "93": "D0608AA8",
                "1000": "9EE4D040",
                "2500": "450EC051",
                "4000": "5CF5EE39",
                "5026": "45D222B5",
            },
        )

    def test_generated_header_freezes_target_contract(self) -> None:
        header = render_c_header(
            load_profile(TOOL_ROOT / "profile.json"),
            "PRBOOM-0123456789ABCDEF",
            "0123456789abcdef" * 4,
        )
        self.assertIn('#define WIPHONE_PRBOOM_BUILD_ID "PRBOOM-0123456789ABCDEF"', header)
        self.assertIn(
            '#define WIPHONE_PRBOOM_SOURCE_SHA256 "' + "0123456789abcdef" * 4 + '"',
            header,
        )
        self.assertIn("#define WIPHONE_PRBOOM_STATE_CRC_FORMAT 3u", header)
        self.assertIn("#define WIPHONE_PRBOOM_EXPECTED_STATE_CRC32 0x45D222B5u", header)
        self.assertIn("#define WIPHONE_PRBOOM_CHECKPOINT_COUNT 6u", header)
        self.assertIn("1u, 93u, 1000u, 2500u, 4000u, 5026u", header)
        self.assertIn("0x00010000u", header)
        self.assertIn("0x00200000u", header)
        self.assertIn("#define WIPHONE_PRBOOM_TASK_STACK_BYTES 65536u", header)

    def test_strict_loader_rejects_unknown_profile_key(self) -> None:
        data = json.loads((TOOL_ROOT / "profile.json").read_text(encoding="ascii"))
        data["unexpected"] = True
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "profile.json"
            path.write_text(json.dumps(data), encoding="ascii")
            with self.assertRaisesRegex(ProfileError, "keys mismatch"):
                load_profile(path)

    def test_real_game_and_renderer_data_sources_remain(self) -> None:
        import sys

        sys.path.insert(0, str(TOOL_ROOT))
        import build_host

        required = {
            "g_game.c", "p_tick.c", "p_setup.c", "r_data.c", "r_main.c",
            "r_things.c", "w_wad.c",
        }
        self.assertTrue(required.issubset(set(build_host.ENGINE_SOURCES)))
        self.assertNotIn("d_server.c", build_host.ENGINE_SOURCES)
        self.assertIn("d_deh.c", build_host.ENGINE_SOURCES)

    def test_no_private_demo_assets_in_owned_tree(self) -> None:
        forbidden = []
        for path in TOOL_ROOT.rglob("*"):
            if not path.is_file():
                continue
            relative = path.relative_to(TOOL_ROOT).as_posix()
            if path.suffix.lower() == ".lmp":
                forbidden.append(relative)
            if path.suffix.lower() == ".wad" and relative != "vendor/retro-go-prboom/data/prboom.wad":
                forbidden.append(relative)
        self.assertEqual(forbidden, [])


if __name__ == "__main__":
    unittest.main()
