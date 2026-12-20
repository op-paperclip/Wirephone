from __future__ import annotations

import json
import sys
import tempfile
import unittest
from pathlib import Path

TOOL_ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(TOOL_ROOT))

import prepare_engine  # noqa: E402


class PrepareEngineTests(unittest.TestCase):
    def test_stage_verifies_pin_and_applies_queue(self) -> None:
        with tempfile.TemporaryDirectory() as temporary_name:
            destination = Path(temporary_name) / "engine"
            prepare_engine.stage(destination)
            provenance = json.loads(
                (destination / ".wiphone-provenance.json").read_text(encoding="ascii")
            )
            self.assertEqual(
                provenance["retro_go_commit"],
                "4ced120669750ca7228fd0414211430c1d923166",
            )
            self.assertEqual(
                provenance["upstream_component_tree"],
                "374d0890cb2e9ea2fe804316ba5c4d08066e351c",
            )
            self.assertEqual(
                provenance["filtered_vendor_tree"],
                "b38aba8ea2121a0d8b3eeb1d37dde354f2ee4e68",
            )
            self.assertEqual(
                [patch["file"] for patch in provenance["patches"]],
                [
                    "0001-wiphone-benchmark-runtime.patch",
                    "0002-wiphone-fixed-width-rng.patch",
                    "0003-wiphone-esp32-target.patch",
                    "0004-wiphone-psram-wad-metadata.patch",
                    "0005-wiphone-dedicated-psram-state.patch",
                    "0006-wiphone-deterministic-state-tables.patch",
                    "0007-wiphone-deterministic-benchmark-rngseed.patch",
                ],
            )
            self.assertNotIn(
                "D8D332C8",
                (destination / "g_game.c").read_text(encoding="utf-8"),
            )
            self.assertIn(
                "D_BenchmarkCheckpoint",
                (destination / "d_main.c").read_text(encoding="utf-8"),
            )
            self.assertEqual(
                "uint32_t",
                (destination / "m_random.h")
                .read_text(encoding="utf-8")
                .split("seed[NUMPRCLASS]", 1)[0]
                .split()[-1],
            )
            self.assertIn(
                "MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT",
                (destination / "z_zone.c").read_text(encoding="utf-8"),
            )
            self.assertIn(
                "W_TargetShutdown",
                (destination / "w_wad.c").read_text(encoding="utf-8"),
            )
            self.assertIn(
                "W_MetadataRealloc",
                (destination / "w_wad.c").read_text(encoding="utf-8"),
            )
            self.assertFalse((destination / "data" / "doom1.wad").exists())
            self.assertTrue((destination / "data" / "prboom.wad").is_file())

    def test_existing_destination_is_rejected(self) -> None:
        with tempfile.TemporaryDirectory() as temporary_name:
            with self.assertRaises(FileExistsError):
                prepare_engine.stage(Path(temporary_name))

    def test_vendor_manifests_are_current(self) -> None:
        source = TOOL_ROOT / "vendor" / "retro-go-prboom"
        prepare_engine.verify_vendor(source, TOOL_ROOT / "vendor-source.sha256")
        self.assertEqual(prepare_engine.git_tree_id(source), prepare_engine.FILTERED_VENDOR_TREE)


if __name__ == "__main__":
    unittest.main()
