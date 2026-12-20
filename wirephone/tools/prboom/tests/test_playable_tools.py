#!/usr/bin/env python3

import sys
import unittest
from pathlib import Path

TOOL_ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(TOOL_ROOT))

import flash_playable
import playable_runner
from profile_tools import load_profile


class PlayableFlashSafetyTests(unittest.TestCase):
    def test_command_has_one_write_and_only_owned_addresses(self) -> None:
        command = flash_playable.build_flash_command(
            Path("/artifacts/app.bin"),
            Path("/private/doom1.wad"),
            Path("/dev/ttyUSB0"),
            921600,
            "wi-phone",
        )
        self.assertEqual(command.count("write_flash"), 1)
        self.assertNotIn("erase_flash", command)
        self.assertNotIn("erase_region", command)
        self.assertEqual(command[-4::2], ["0x10000", "0x200000"])


class PlayableTelemetryTests(unittest.TestCase):
    def setUp(self) -> None:
        self.profile = load_profile(TOOL_ROOT / "profile.json")

    @staticmethod
    def line(gametic: int, frames: int, skipped: int = 0) -> str:
        return (
            "PRBOOM_PLAY,V1,"
            f"gametic={gametic},frames={frames},fps_milli=22100,"
            "tps_milli=35000,"
            f"skipped={skipped},render_us=19000,stage_us=4200,"
            "convert_us=8500,lcd_us=20500,stack_free=12000,"
            "lcd_stack_free=1200,heap_ok=1,internal_free=24000,"
            "internal_largest=12000,psram_free=2500000,"
            "psram_largest=2000000"
        )

    def test_valid_sustained_samples_pass(self) -> None:
        samples = [
            playable_runner.parse_telemetry(self.line(175 * index, 110 * index))
            for index in range(1, 5)
        ]
        final = playable_runner.validate_samples(samples, self.profile, 4)
        self.assertEqual(final["gametic"], 700)

    def test_bad_key_order_is_rejected(self) -> None:
        line = self.line(175, 110).replace(
            "gametic=175,frames=110", "frames=110,gametic=175"
        )
        with self.assertRaises(playable_runner.PlayableError):
            playable_runner.parse_telemetry(line)

    def test_game_tic_cadence_is_gated(self) -> None:
        samples = [
            playable_runner.parse_telemetry(
                self.line(175 * index, 110 * index).replace(
                    "tps_milli=35000", "tps_milli=32000"
                )
            )
            for index in range(1, 5)
        ]
        with self.assertRaisesRegex(playable_runner.PlayableError, "35 Hz"):
            playable_runner.validate_samples(samples, self.profile, 4)

    def test_heap_integrity_is_gated(self) -> None:
        samples = [
            playable_runner.parse_telemetry(
                self.line(175 * index, 110 * index).replace("heap_ok=1", "heap_ok=0")
            )
            for index in range(1, 5)
        ]
        with self.assertRaisesRegex(playable_runner.PlayableError, "heap integrity"):
            playable_runner.validate_samples(samples, self.profile, 4)


if __name__ == "__main__":
    unittest.main()
