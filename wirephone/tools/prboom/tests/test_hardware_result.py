from __future__ import annotations

import sys
import unittest
from pathlib import Path

TOOL_ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(TOOL_ROOT))

from hardware_runner import (  # noqa: E402
    HardwareError,
    parse_result,
    parse_uart_transcript,
)
from profile_tools import load_profile  # noqa: E402


class HardwareResultTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.profile = load_profile(TOOL_ROOT / "profile.json")
        cls.artifact = {
            "build_id": "PRBOOM-0123456789ABCDEF",
            "source_sha256": "0123456789abcdef" * 4,
        }
        cls.line = (
            "PRBOOM_BENCH,V1,status=PASS,error=-,"
            f"pid={cls.profile.data['profile_id']},pc={cls.profile.crc32},"
            f"bid={cls.artifact['build_id']},sid={cls.artifact['source_sha256']},"
            "gametics=5026,commands=5026,marker=1,g_tickers=5026,p_tickers=5026,"
            "elapsed_us=1000000,tps_milli=5026000,state_crc_format=3,"
            "state_crc=45D222B5,"
            "checkpoints=1:284705B3;93:D0608AA8;1000:9EE4D040;2500:450EC051;"
            "4000:5CF5EE39;5026:45D222B5,"
            "samples=5026,sum_us=1000000,"
            "min_us=10,p50_us=100,p95_us=300,p99_us=500,max_us=1000,"
            "stack_free=20000,heap_ok=1,internal_free=100000,"
            "internal_largest=50000,psram_free=800000,psram_largest=700000,"
            "psram_policy=PRBOOM_DEDICATED_PSRAM_V1,psram_zone_count=100,"
            "psram_zone_bytes=3145728,timing_psram=1,states_psram=1,"
            "mobjinfo_psram=1,tables_rom=1,wadmeta_psram=1,framebuffer_bytes=0,video=0,audio=0,network=0"
        )

    def test_accepts_frozen_result(self) -> None:
        result = parse_result(self.line, self.profile, self.artifact)
        self.assertEqual(result["gametics"], 5026)
        self.assertEqual(result["state_crc32"], "45D222B5")
        self.assertEqual(result["checkpoints"]["93"], "D0608AA8")

    def test_transcript_requires_exactly_one_result(self) -> None:
        with self.assertRaisesRegex(HardwareError, "got 2"):
            parse_uart_transcript([self.line, self.line], self.profile, self.artifact)

    def test_transcript_rejects_boot_failure(self) -> None:
        with self.assertRaisesRegex(HardwareError, "PRBOOM_BOOT"):
            parse_uart_transcript(
                ["PRBOOM_BOOT,V1,status=FAIL,error=CPU_FREQUENCY"], self.profile,
                self.artifact,
            )

    def test_transcript_rejects_panic(self) -> None:
        with self.assertRaisesRegex(HardwareError, "panic marker"):
            parse_uart_transcript(["Guru Meditation Error"], self.profile, self.artifact)

    def test_rejects_artifact_identity_mismatch(self) -> None:
        with self.assertRaisesRegex(HardwareError, "artifact source identity"):
            parse_result(
                self.line.replace(
                    self.artifact["build_id"], "PRBOOM-FEDCBA9876543210", 1
                ),
                self.profile,
                self.artifact,
            )

    def test_rejects_state_crc_mismatch(self) -> None:
        with self.assertRaisesRegex(HardwareError, "state CRC mismatch"):
            parse_result(
                self.line.replace("state_crc=45D222B5", "state_crc=12345678", 1),
                self.profile,
                self.artifact,
            )

    def test_rejects_checkpoint_mismatch(self) -> None:
        with self.assertRaisesRegex(HardwareError, "checkpoint"):
            parse_result(
                self.line.replace("93:D0608AA8", "93:00000000", 1), self.profile,
                self.artifact,
            )

    def test_rejects_performance_failure(self) -> None:
        changed = self.line.replace("elapsed_us=1000000", "elapsed_us=200000000", 1)
        changed = changed.replace("tps_milli=5026000", "tps_milli=25130", 1)
        changed = changed.replace("sum_us=1000000", "sum_us=200000000", 1)
        with self.assertRaisesRegex(HardwareError, "performance"):
            parse_result(changed, self.profile, self.artifact)

    def test_rejects_inconsistent_tps(self) -> None:
        with self.assertRaisesRegex(HardwareError, "tps_milli"):
            parse_result(
                self.line.replace("tps_milli=5026000", "tps_milli=5025999", 1),
                self.profile,
                self.artifact,
            )

    def test_rejects_headless_subsystem_failure(self) -> None:
        with self.assertRaisesRegex(HardwareError, "headless"):
            parse_result(self.line.replace("video=0", "video=1", 1), self.profile, self.artifact)

    def test_rejects_heap_integrity_failure(self) -> None:
        with self.assertRaisesRegex(HardwareError, "heap integrity"):
            parse_result(self.line.replace("heap_ok=1", "heap_ok=0", 1), self.profile, self.artifact)

    def test_rejects_stack_reserve_failure(self) -> None:
        with self.assertRaisesRegex(HardwareError, "stack reserve"):
            parse_result(
                self.line.replace("stack_free=20000", "stack_free=4095", 1),
                self.profile,
                self.artifact,
            )

    def test_rejects_internal_heap_failure(self) -> None:
        with self.assertRaisesRegex(HardwareError, "internal heap"):
            parse_result(
                self.line.replace("internal_largest=50000", "internal_largest=8191", 1),
                self.profile,
                self.artifact,
            )

    def test_rejects_psram_capability_failure(self) -> None:
        with self.assertRaisesRegex(HardwareError, "PSRAM pointer"):
            parse_result(
                self.line.replace("mobjinfo_psram=1", "mobjinfo_psram=0", 1),
                self.profile,
                self.artifact,
            )

    def test_rejects_trailing_protocol_whitespace(self) -> None:
        with self.assertRaisesRegex(HardwareError, "decimal result field"):
            parse_result(self.line + " ", self.profile, self.artifact)

    def test_rejects_wrong_key_order(self) -> None:
        changed = self.line.replace("status=PASS,error=-", "error=-,status=PASS", 1)
        with self.assertRaisesRegex(HardwareError, "key order"):
            parse_result(changed, self.profile, self.artifact)


if __name__ == "__main__":
    unittest.main()
