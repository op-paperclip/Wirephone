#!/usr/bin/env python3

import sys
import unittest
from pathlib import Path

TOOL_ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(TOOL_ROOT))

from build_host import BuildError, parse_result
from profile_tools import load_profile


VALID_RESULT = (
    "FPDOOM_BENCH,V1,status=PASS,error=-,gametics=5026,elapsed_us=20000,"
    "tics_per_second=251300.000,state_crc=D8D332C8,samples=5026,sum_us=20000,"
    "min_us=1,p50_us=3,p95_us=8,p99_us=15,max_us=100,zone_bytes=3145728,"
    "framebuffer_bytes=0\n"
)


class HostResultTests(unittest.TestCase):
    def setUp(self) -> None:
        self.profile = load_profile(TOOL_ROOT / "profile.json")

    def test_accepts_frozen_result_contract(self) -> None:
        result = parse_result("noise\n" + VALID_RESULT, self.profile)
        self.assertEqual(result["gametics"], 5026)
        self.assertEqual(result["state_crc32"], "D8D332C8")

    def test_rejects_phantom_or_missing_sample(self) -> None:
        malformed = VALID_RESULT.replace("samples=5026", "samples=5025")
        with self.assertRaisesRegex(BuildError, "timing sample contract"):
            parse_result(malformed, self.profile)

    def test_rejects_duplicate_final_record(self) -> None:
        with self.assertRaisesRegex(BuildError, "expected one final"):
            parse_result(VALID_RESULT + VALID_RESULT, self.profile)


if __name__ == "__main__":
    unittest.main()
