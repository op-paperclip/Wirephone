from __future__ import annotations

import json
import sys
import tempfile
import unittest
from pathlib import Path

TOOL_ROOT = Path(__file__).resolve().parents[1]
REPOSITORY = TOOL_ROOT.parents[1]
sys.path.insert(0, str(TOOL_ROOT))

import build_target  # noqa: E402
from profile_tools import load_profile  # noqa: E402


class TargetBuildTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.profile = load_profile(TOOL_ROOT / "profile.json")

    def test_frozen_partition_layout(self) -> None:
        partitions = build_target.parse_partitions(REPOSITORY / "partitions.csv")
        self.assertEqual(partitions["app0"], (0x10000, 0x640000))
        build_target.validate_partition_layout(REPOSITORY / "partitions.csv", self.profile)

    def test_app_layout_allows_exact_wad_boundary(self) -> None:
        maximum = 0x200000 - 0x10000
        layout = build_target.validate_app_layout(self.profile, maximum)
        self.assertEqual(layout["end_address"], 0x200000)
        self.assertEqual(layout["margin_before_wad"], 0)

    def test_app_layout_rejects_one_byte_overlap(self) -> None:
        with self.assertRaisesRegex(build_target.BuildError, "overlaps raw WAD"):
            build_target.validate_app_layout(self.profile, 0x200000 - 0x10000 + 1)

    def test_source_manifest_is_deterministic_and_asset_free(self) -> None:
        toolchain = {
            "arduino_cli": "1.5.1",
            "arduino_cli_binary_sha256": "1" * 64,
            "arduino_esp32": "1.0.5",
            "arduino_esp32_package_sha256": "2" * 64,
            "compiler": "xtensa-esp32-elf-gcc 5.2.0",
            "compiler_binary_sha256": "3" * 64,
            "compiler_package_sha256": "4" * 64,
        }
        first = build_target.source_manifest(
            TOOL_ROOT, REPOSITORY / "partitions.csv", self.profile, toolchain
        )
        second = build_target.source_manifest(
            TOOL_ROOT, REPOSITORY / "partitions.csv", self.profile, toolchain
        )
        self.assertEqual(first, second)
        paths = [entry["path"] for entry in first["identity"]["inputs"]]
        self.assertFalse(any(path.lower().endswith("doom1.wad") for path in paths))
        self.assertFalse(any(path.lower().endswith(".lmp") for path in paths))
        self.assertEqual(first["identity"]["fqbn"], build_target.FQBN)
        self.assertEqual(first["identity"]["arduino_cli_version"], "1.5.1")
        self.assertEqual(first["identity"]["arduino_esp32_version"], "1.0.5")

    def test_toolchain_package_hash_covers_file_contents(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            path = root / "compiler"
            path.write_bytes(b"first")
            first = build_target.package_tree_sha256(root)
            path.write_bytes(b"second")
            second = build_target.package_tree_sha256(root)
            self.assertNotEqual(first, second)

    def test_published_manifest_contains_layout_but_no_wad_asset(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            build = root / "build"
            artifact = root / "artifact"
            build.mkdir()
            (build / "PrBoomBenchmark.ino.bin").write_bytes(b"app-image")
            (build / "PrBoomBenchmark.ino.elf").write_bytes(b"elf-image")
            (build / "PrBoomBenchmark.ino.map").write_text("map\n", encoding="ascii")
            (build / "partitions.csv").write_text(
                (REPOSITORY / "partitions.csv").read_text(encoding="ascii"),
                encoding="ascii",
            )
            result = build_target.publish_artifacts(
                build,
                artifact,
                self.profile,
                {"build_id": "PRBOOM-TEST", "identity": {}, "sha256": "0" * 64},
                {"size": self.profile.data["wad"]["size"], "sha256": self.profile.data["wad"]["sha256"]},
                {"dram_bss": 1, "dram_data": 2, "sections": {}},
            )
            manifest = json.loads(
                (artifact / "build-manifest.json").read_text(encoding="ascii")
            )
            self.assertEqual(result, manifest)
            self.assertEqual(manifest["app"]["flash_address"], 0x10000)
            self.assertLessEqual(manifest["app"]["end_address"], 0x200000)
            self.assertEqual(manifest["wad"]["flash_address"], 0x200000)
            names = [path.name.lower() for path in artifact.iterdir()]
            self.assertFalse(any(name.endswith((".wad", ".lmp")) for name in names))
            serialized = (artifact / "build-manifest.json").read_text(encoding="ascii")
            self.assertNotIn("wiphone-doom-assets", serialized)


if __name__ == "__main__":
    unittest.main()
