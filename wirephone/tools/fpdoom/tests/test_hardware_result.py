#!/usr/bin/env python3

import sys
import unittest
from pathlib import Path

TOOL_ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(TOOL_ROOT))

from hardware_runner import HardwareError, parse_result
from profile_tools import load_profile


class HardwareResultTests(unittest.TestCase):
    def setUp(self) -> None:
        self.profile = load_profile(TOOL_ROOT / "profile.json")
        self.line = (
            "FPDOOM_BENCH,V1,status=PASS,error=-,"
            f"pid={self.profile.data['profile_id']},pc={self.profile.crc32},"
            "gametics=5026,elapsed_us=1000000,tps_milli=5026000,state_crc=D8D332C8,"
            "samples=5026,sum_us=1000000,min_us=10,p50_us=100,p95_us=300,p99_us=500,"
            "max_us=1000,zone_bytes=3145728,stack_free=20000,heap_ok=1,"
            "internal_free=100000,internal_largest=50000,psram_free=800000,"
            "psram_largest=700000,video=0,audio=0,network=0"
        )

    def test_accepts_frozen_result(self) -> None:
        result = parse_result(self.line, self.profile)
        self.assertEqual(result["gametics"], 5026)
        self.assertEqual(result["state_crc32"], "D8D332C8")

    def test_rejects_state_crc_mismatch(self) -> None:
        with self.assertRaisesRegex(HardwareError, "state CRC mismatch"):
            parse_result(self.line.replace("state_crc=D8D332C8", "state_crc=12345678"), self.profile)

    def test_rejects_non_headless_result(self) -> None:
        with self.assertRaisesRegex(HardwareError, "headless"):
            parse_result(self.line.replace("video=0", "video=1"), self.profile)


if __name__ == "__main__":
    unittest.main()
