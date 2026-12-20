from __future__ import annotations

import sys
import unittest
from pathlib import Path

TOOL_ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(TOOL_ROOT))

import build_host  # noqa: E402

VALID_LINE = (
    "PRBOOM_BENCH,V1,status=PASS,error=-,gametics=5026,commands=5026,marker=1,"
    "g_tickers=5026,p_tickers=5026,elapsed_us=18194,"
    "tics_per_second=276244.916,state_crc_format=3,state_crc=45D222B5,"
    "checkpoints=1:284705B3;93:D0608AA8;1000:9EE4D040;2500:450EC051;"
    "4000:5CF5EE39;5026:45D222B5,"
    "samples=5026,sum_us=18194,min_us=1,"
    "p50_us=3,p95_us=7,p99_us=10,max_us=22,framebuffer_bytes=0,video=0,"
    "audio=0,network=0"
)


class HostResultTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.profile, _ = build_host.load_profile(TOOL_ROOT / "profile.json")

    def test_valid_frozen_result(self) -> None:
        result = build_host.parse_result(VALID_LINE + "\n", self.profile)
        self.assertEqual(result["gametics"], 5026)
        self.assertEqual(result["state_crc32"], "45D222B5")
        self.assertEqual(result["checkpoints"]["5026"], "45D222B5")

    def test_fpdoom_prefix_is_rejected(self) -> None:
        with self.assertRaises(build_host.BuildError):
            build_host.parse_result(
                VALID_LINE.replace("PRBOOM_BENCH", "FPDOOM_BENCH") + "\n",
                self.profile,
            )

    def test_duplicate_final_record_is_rejected(self) -> None:
        with self.assertRaises(build_host.BuildError):
            build_host.parse_result(VALID_LINE + "\n" + VALID_LINE + "\n", self.profile)

    def test_wrong_key_order_is_rejected(self) -> None:
        changed = VALID_LINE.replace(
            "status=PASS,error=-", "error=-,status=PASS", 1
        )
        with self.assertRaises(build_host.BuildError):
            build_host.parse_result(changed, self.profile)

    def test_wrong_lifecycle_count_is_rejected(self) -> None:
        changed = VALID_LINE.replace("commands=5026", "commands=5025", 1)
        with self.assertRaises(build_host.BuildError):
            build_host.parse_result(changed, self.profile)

    def test_wrong_ticker_count_is_rejected(self) -> None:
        changed = VALID_LINE.replace("g_tickers=5026", "g_tickers=5025", 1)
        with self.assertRaisesRegex(build_host.BuildError, "G_Ticker"):
            build_host.parse_result(changed, self.profile)

    def test_non_finite_tps_is_rejected(self) -> None:
        changed = VALID_LINE.replace("tics_per_second=276244.916", "tics_per_second=nan", 1)
        with self.assertRaisesRegex(build_host.BuildError, "tics_per_second"):
            build_host.parse_result(changed, self.profile)

    def test_wrong_checkpoint_is_rejected(self) -> None:
        changed = VALID_LINE.replace("2500:450EC051", "2500:00000000", 1)
        with self.assertRaises(build_host.BuildError):
            build_host.parse_result(changed, self.profile)

    def test_enabled_subsystem_is_rejected(self) -> None:
        changed = VALID_LINE.replace("video=0", "video=1", 1)
        with self.assertRaises(build_host.BuildError):
            build_host.parse_result(changed, self.profile)

    def test_zero_elapsed_is_rejected(self) -> None:
        changed = VALID_LINE.replace("elapsed_us=18194", "elapsed_us=0", 1).replace(
            "sum_us=18194", "sum_us=0", 1
        )
        with self.assertRaises(build_host.BuildError):
            build_host.parse_result(changed, self.profile)


if __name__ == "__main__":
    unittest.main()
