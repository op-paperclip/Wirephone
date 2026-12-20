#!/usr/bin/env python3

import json
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

TOOL_ROOT = Path(__file__).resolve().parents[1]
PREPARE = TOOL_ROOT / "prepare_engine.py"


class PrepareEngineTests(unittest.TestCase):
    def test_stages_pinned_headless_tree_without_assets(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            destination = Path(temporary) / "engine"
            subprocess.run(
                [sys.executable, str(PREPARE), str(destination)],
                check=True,
                capture_output=True,
                text=True,
            )

            provenance = json.loads(
                (destination / ".wiphone-provenance.json").read_text(encoding="utf-8")
            )
            self.assertEqual(
                provenance["id_doom_commit"],
                "a77dfb96cb91780ca334d0d4cfd86957558007e0",
            )
            self.assertEqual(
                provenance["fpdoom_commit"],
                "c1e1746cf8b3465e1a533c8012f1a2254e8d1320",
            )
            self.assertRegex(
                provenance["wiphone_canonical_state_patch_sha256"],
                r"^[0-9a-f]{64}$",
            )
            self.assertRegex(
                provenance["wiphone_esp32_memory_patch_sha256"],
                r"^[0-9a-f]{64}$",
            )
            self.assertIn("WIPHONE_HEADLESS_BENCHMARK", (destination / "d_main.c").read_text())
            self.assertIn("brainspitphase", (destination / "p_enemy.c").read_text())
            self.assertIn("states_template", (destination / "info.c").read_text())
            self.assertIn("memset (floor, 0", (destination / "p_floor.c").read_text())
            self.assertNotIn("#include <values.h>", (destination / "doomtype.h").read_text())
            render_data = (destination / "r_data.c").read_text()
            self.assertIn(
                "R_InitSpriteLumps ();\n    printf (\"\\nInitSprites\");\n"
                "#ifndef WIPHONE_HEADLESS_BENCHMARK\n    R_InitColormaps ();",
                render_data,
            )
            forbidden = {".bin", ".lmp", ".wad", ".zip"}
            self.assertFalse(
                [
                    path
                    for path in destination.rglob("*")
                    if path.is_file() and path.suffix.lower() in forbidden
                ]
            )

    def test_refuses_existing_destination(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            destination = Path(temporary) / "engine"
            destination.mkdir()
            completed = subprocess.run(
                [sys.executable, str(PREPARE), str(destination)],
                check=False,
                capture_output=True,
                text=True,
            )
            self.assertNotEqual(completed.returncode, 0)
            self.assertIn("destination already exists", completed.stderr)


if __name__ == "__main__":
    unittest.main()
