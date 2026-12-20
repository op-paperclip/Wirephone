#!/usr/bin/env python3
"""Unit tests for the dependency-free WiPhone host harness."""

from __future__ import annotations

import contextlib
import io
import math
import sys
import unittest
from unittest import mock

import wiphone_harness as harness


def valid_response() -> list[str]:
    fields = (
        "@WP1,42,BENCH,GRAVITY,V2,PASS,NONE,GD240X320V3,0.8.30,"
        "240,320,RGB565,40000000,240,B2A2C65D,750,15000,15000,300,300,"
        "13500000,1,750,0D4BBA34,B68BE2E2,"
        "750,750000,800,1200,"
        "300,7800000,25000,27000,"
        "300,9600000,31000,33000,"
        "2,3000,2000"
    ).split(",")
    assert len(fields) == harness.BENCHMARK_FIELD_COUNT == 40
    return fields


def fail_response() -> list[str]:
    fields = valid_response()
    fields[5] = "FAIL"
    fields[6] = "WORK_CRC"
    fields[15:23] = ["100", "2000", "2000", "40", "40", "3000000", "-1", "0"]
    fields[25:29] = ["100", "100000", "800", "1200"]
    fields[29:33] = ["40", "80000", "1500", "2500"]
    fields[33:37] = ["40", "2000000", "45000", "55000"]
    fields[37:40] = ["0", "0", "0"]
    return fields


def valid_game_fps_response() -> list[str]:
    fields = (
        "@WP1,42,GAME_FPS,GRAVITY,V2,PASS,NONE,300,300,13500000,"
        "300,7800000,25000,27000,"
        "300,9600000,31000,33000,"
        "0,0,0,301"
    ).split(",")
    assert len(fields) == harness.GAME_FPS_FIELD_COUNT == 22
    return fields


TEST_ACTUAL_CRCS = ("11111111", "22222222", "33333333")
TEST_REFERENCES_US = (100, 200, 400)
TEST_MEDIANS_US = (100, 400, 200)


def test_geomean(values: tuple[int, ...]) -> int:
    """Exact test-only nearest integer geomean for one or two inputs."""
    if len(values) == 1:
        return values[0]
    if len(values) != 2:
        raise ValueError("test contract supports one or two geomean inputs")
    product = values[0] * values[1]
    root = math.isqrt(product)
    if 2 * product >= 2 * root * root + 2 * root + 1:
        root += 1
    return root


def test_aggregate_work_crc(actual_crcs: tuple[str | None, ...]) -> str | None:
    """Test-only aggregate; production must use the generated profile helper."""
    present: list[str] = []
    missing_seen = False
    for value in actual_crcs:
        if value is None:
            missing_seen = True
        elif missing_seen:
            raise ValueError("actual CRCs must be an ordered prefix")
        else:
            present.append(value)
    if not present:
        return None
    payload = ";".join(present).encode()
    return f"{harness.zlib.crc32(payload) & 0xFFFFFFFF:08X}"


def test_contract() -> harness.SystemBenchmarkContract:
    return harness.SystemBenchmarkContract(
        standard_profile_id="TESTSTDV1",
        extended_profile_id="TESTEXTV1",
        standard_profile_crc="AAAAAAAA",
        extended_profile_crc="BBBBBBBB",
        repetitions=9,
        test_ids=("INT", "MEM", "LCD"),
        domain_ids=("CORE", "DISPLAY"),
        test_domains=("CORE", "CORE", "DISPLAY"),
        reference_times_us=TEST_REFERENCES_US,
        expected_test_crcs=TEST_ACTUAL_CRCS,
        expected_work_crc=test_aggregate_work_crc(TEST_ACTUAL_CRCS),
        max_score=1_000_000,
        supported_hardware_crcs=frozenset(("CCCCCCCC",)),
        diagnostics=(
            harness.SystemBenchmarkDiagnosticContract("SPIFFS", 0x1, "spiffs", True),
            harness.SystemBenchmarkDiagnosticContract("DMA", 0x2, "dma", True),
            harness.SystemBenchmarkDiagnosticContract("NET", 0x4, "network", True),
        ),
        geomean=test_geomean,
        geomean_unit_vectors=(
            ((1000,), 1000),
            ((500, 2000), 1000),
            ((2, 8), 4),
        ),
        baseline_delta=lambda current, baseline: current - baseline,
        aggregate_work_crc=test_aggregate_work_crc,
    )


def test_calibration_contract() -> harness.SystemBenchmarkCalibrationContract:
    source = test_contract()
    return harness.SystemBenchmarkCalibrationContract(
        standard_profile_id=source.standard_profile_id,
        extended_profile_id=source.extended_profile_id,
        standard_profile_crc=source.standard_profile_crc,
        extended_profile_crc=source.extended_profile_crc,
        repetitions=source.repetitions,
        test_ids=source.test_ids,
        domain_ids=source.domain_ids,
        diagnostics=source.diagnostics,
        aggregate_work_crc=source.aggregate_work_crc,
    )


def _system_scores() -> tuple[tuple[int, ...], tuple[int, ...], int]:
    subtests = tuple(
        harness._system_benchmark_score(reference, median)
        for reference, median in zip(TEST_REFERENCES_US, TEST_MEDIANS_US)
    )
    domains = (test_geomean(subtests[:2]), subtests[2])
    return subtests, domains, test_geomean(domains)


def valid_system_benchmark_response(
    profile: str = "STANDARD",
    mask: int = 0,
    diagnostic_statuses: tuple[str, str, str] | None = None,
) -> list[str]:
    subtests, domains, global_score = _system_scores()
    if profile == "STANDARD":
        xid = xc = "-"
        xd = "-"
        run_status = "PASS"
    else:
        xid, xc = "TESTEXTV1", "BBBBBBBB"
        statuses = diagnostic_statuses or tuple(
            "PASS" if mask & bit else "SKIP" for bit in (0x1, 0x2, 0x4)
        )
        entries = []
        for status in statuses:
            if status == "PASS":
                entries.append("P:1024:500")
            elif status == "DIAG_FAIL":
                entries.append("F:0:500")
            elif status == "UNSAFE":
                entries.append("U:0:500")
            else:
                entries.append("S:0:0")
        xd = ";".join(entries)
        if "UNSAFE" in statuses:
            run_status = "UNSAFE"
        elif "DIAG_FAIL" in statuses:
            run_status = "DIAG_FAIL"
        elif "PASS" in statuses:
            run_status = "PASS"
        else:
            run_status = "SKIP"

    values = {
        "run": run_status,
        "off": "1",
        "safe": "1",
        "p": profile,
        "pid": "TESTSTDV1",
        "xid": xid,
        "bid": "B1-0123456789ABCDEF",
        "fw": "0.8.30-test",
        "pc": "AAAAAAAA",
        "xc": xc,
        "hw": "CCCCCCCC",
        "gold": "1",
        "wc": test_aggregate_work_crc(TEST_ACTUAL_CRCS),
        "ac": ";".join(TEST_ACTUAL_CRCS),
        "fail": "-",
        "n": "9;9;9",
        "med": ";".join(str(value) for value in TEST_MEDIANS_US),
        "ss": ";".join(str(value) for value in subtests),
        "ds": ";".join(str(value) for value in domains),
        "gs": str(global_score),
        "bl": "COMPATIBLE",
        "bg": "1000",
        "bd": str(global_score - 1000),
        "xm": f"{mask:08X}",
        "xd": xd,
        "tm": "123456",
    }
    return ["@WP1", "42", "SYSTEM_BENCH", "V1"] + [
        f"{key}={values[key]}" for key in harness.SYSTEM_BENCHMARK_KEYS
    ]


def valid_system_benchmark_calibration_response(
    profile: str = "STANDARD",
    mask: int = 0,
    diagnostic_statuses: tuple[str, str, str] | None = None,
) -> list[str]:
    fields = valid_system_benchmark_response(profile, mask, diagnostic_statuses)
    for key, value in (
        ("run", "CALIBRATION"),
        ("off", "0"),
        ("gold", "-"),
        ("ss", "-;-;-"),
        ("ds", "-;-"),
        ("gs", "-"),
        ("bl", "NONE"),
        ("bg", "-"),
        ("bd", "-"),
    ):
        set_system_value(fields, key, value)
    return fields


def set_system_value(fields: list[str], key: str, value: str) -> None:
    fields[4 + harness.SYSTEM_BENCHMARK_KEYS.index(key)] = f"{key}={value}"


def system_request(
    profile: str = "STANDARD", mask: int = 0, allow_network: bool = False
) -> harness.SystemBenchmarkRequest:
    return harness.SystemBenchmarkRequest(profile, mask, allow_network)


class AppCommandParserTest(unittest.TestCase):
    def test_doom_app_is_supported(self) -> None:
        arguments = harness.build_parser().parse_args(["app", "doom"])
        self.assertEqual(arguments.command, "app")
        self.assertEqual(arguments.name, "doom")
    def test_doom_state_command_is_supported(self) -> None:
        arguments = harness.build_parser().parse_args(["doom-state"])
        self.assertEqual(arguments.command, "doom-state")

    def test_doom_audio_command_is_supported(self) -> None:
        arguments = harness.build_parser().parse_args(["doom-audio"])
        self.assertEqual(arguments.command, "doom-audio")


class GameFpsParserTest(unittest.TestCase):
    def test_exact_production_game_success(self) -> None:
        result = harness.parse_game_fps_response(valid_game_fps_response())

        self.assertTrue(result.passed)
        self.assertEqual(result.intervals, 300)
        self.assertEqual(result.frames, 300)
        self.assertGreaterEqual(result.actual_fps, 22.0)
        self.assertLessEqual(result.actual_fps, 22.4)

    def test_output_identifies_production_game(self) -> None:
        result = harness.parse_game_fps_response(valid_game_fps_response())
        lines = harness.game_fps_output_lines(result)

        self.assertEqual(lines[0], "measurement=GRAVITY_PRODUCTION_GAME")
        self.assertIn("status=PASS", lines)
        self.assertIn("lcd_avg=32000.000", lines)
        self.assertTrue(any(line.startswith("fps=22.22") for line in lines))

    def test_rejects_bad_counts_and_rate(self) -> None:
        fields = valid_game_fps_response()
        fields[8] = fields[10] = "299"
        with self.assertRaisesRegex(harness.HarnessError, "invariants"):
            harness.parse_game_fps_response(fields)

        fields = valid_game_fps_response()
        fields[9] = "13636364"
        with self.assertRaisesRegex(harness.HarnessError, "below 22 FPS"):
            harness.parse_game_fps_response(fields)

    def test_transport_is_passive_and_waits(self) -> None:
        port = harness.HarnessPort("/dev/fake", timeout=20.0)
        port.sequence = 41
        port._write_all = mock.Mock()

        def wait_for_result(sequence: int, **kwargs: float) -> list[str]:
            port._write_all.assert_called_once_with(
                b"@WP1,42,GAME_FPS_START\r\n"
            )
            self.assertEqual(sequence, 42)
            self.assertEqual(kwargs, {"timeout": 60.0})
            return valid_game_fps_response()

        port._wait_for_sequence = mock.Mock(side_effect=wait_for_result)
        self.assertTrue(port.game_fps().passed)


class BenchmarkParserTest(unittest.TestCase):
    def test_exact_success(self) -> None:
        result = harness.parse_benchmark_response(valid_response())

        self.assertTrue(result.passed)
        self.assertEqual(result.sequence, 42)
        self.assertEqual(result.profile_crc, "B2A2C65D")
        self.assertEqual(result.steps, 750)
        self.assertEqual(result.finish_step, 750)
        self.assertAlmostEqual(result.actual_fps, 22.222222, places=5)

    def test_output_is_stable_and_uses_three_decimals(self) -> None:
        lines = harness.benchmark_output_lines(
            harness.parse_benchmark_response(valid_response())
        )

        self.assertEqual(lines[:6], [
            "benchmark=GRAVITY",
            "version=V2",
            "status=PASS",
            "error=NONE",
            "profile=GD240X320V3",
            "fw=0.8.30",
        ])
        self.assertIn("p_avg=1000.000", lines)
        self.assertIn("r_avg=26000.000", lines)
        self.assertIn("lcd_avg=32000.000", lines)
        self.assertIn("late_avg=1500.000", lines)
        self.assertEqual(lines[-1], "fps=22.222")

    def test_fail_accepts_partial_metrics(self) -> None:
        result = harness.parse_benchmark_response(fail_response())

        self.assertFalse(result.passed)
        self.assertEqual(result.error, "WORK_CRC")
        self.assertEqual(result.finish, -1)
        self.assertEqual(result.steps, 100)
        self.assertEqual(result.frames, 40)

    def test_rejects_inconsistent_status_and_error(self) -> None:
        for status, error in (("PASS", "WORK_CRC"), ("FAIL", "NONE")):
            fields = valid_response()
            fields[5], fields[6] = status, error
            with self.subTest(status=status, error=error):
                with self.assertRaises(harness.HarnessError):
                    harness.parse_benchmark_response(fields)

    def test_rejects_bad_field_count(self) -> None:
        for fields in (valid_response()[:-1], valid_response() + ["extra"]):
            with self.subTest(count=len(fields)):
                with self.assertRaisesRegex(harness.HarnessError, "fields"):
                    harness.parse_benchmark_response(fields)

    def test_rejects_bad_header_status_and_type(self) -> None:
        cases = ((2, "RESULT"), (4, "V1"), (5, "OK"), (15, "75O"))
        for index, value in cases:
            fields = valid_response()
            fields[index] = value
            with self.subTest(index=index, value=value):
                with self.assertRaises(harness.HarnessError):
                    harness.parse_benchmark_response(fields)

    def test_rejects_bad_crc_format(self) -> None:
        for index in (14, 23, 24):
            for value in ("1234567", "123456789", "1234567Z", "0x123456"):
                fields = valid_response()
                fields[index] = value
                with self.subTest(index=index, value=value):
                    with self.assertRaisesRegex(harness.HarnessError, "CRC"):
                        harness.parse_benchmark_response(fields)

    def test_pass_rejects_frozen_crc_mismatch(self) -> None:
        for index, value in (
            (14, "DEADBEEF"),
            (23, "00000000"),
            (24, "FFFFFFFF"),
        ):
            fields = valid_response()
            fields[index] = value
            with self.subTest(index=index):
                with self.assertRaisesRegex(harness.HarnessError, "CRC"):
                    harness.parse_benchmark_response(fields)

    def test_fail_accepts_workload_crc_mismatch(self) -> None:
        fields = fail_response()
        fields[23], fields[24] = "00000000", "FFFFFFFF"

        result = harness.parse_benchmark_response(fields)

        self.assertFalse(result.passed)
        self.assertEqual((result.work_crc, result.frame_crc),
                         ("00000000", "FFFFFFFF"))

    def test_rejects_unsigned_integer_overflow(self) -> None:
        cases = (
            (15, str(1 << 32)),
            (20, str(1 << 64)),
            (21, str(1 << 31)),
            (21, str(-(1 << 31) - 1)),
            (26, str(1 << 64)),
            (38, str(1 << 64)),
        )
        for index, value in cases:
            fields = valid_response()
            fields[index] = value
            with self.subTest(index=index):
                with self.assertRaisesRegex(harness.HarnessError, "range"):
                    harness.parse_benchmark_response(fields)

    def test_rejects_fixed_pass_invariant_mismatches(self) -> None:
        cases = (
            (7, "OTHER"),
            (9, "239"),
            (10, "319"),
            (11, "RGB888"),
            (12, "80000000"),
            (13, "160"),
            (15, "749"),
            (16, "14999"),
            (18, "299"),
            (19, "299"),
            (22, "749"),
        )
        for index, value in cases:
            fields = valid_response()
            fields[index] = value
            if index == 15:
                fields[25] = value
            elif index == 18:
                fields[29] = value
            elif index == 19:
                fields[33] = value
            with self.subTest(index=index, value=value):
                with self.assertRaises(harness.HarnessError):
                    harness.parse_benchmark_response(fields)

    def test_rejects_count_mismatches(self) -> None:
        for index in (25, 29, 33):
            fields = valid_response()
            fields[index] = str(int(fields[index]) - 1)
            with self.subTest(index=index):
                with self.assertRaisesRegex(harness.HarnessError, "count"):
                    harness.parse_benchmark_response(fields)

    def test_rejects_inconsistent_timing_summaries(self) -> None:
        cases = (
            (26, "599999"),       # physics average below minimum
            (30, "750001"),       # render average above maximum
            (35, "56000"),        # LCD minimum exceeds maximum
            (38, "4001"),         # late average exceeds maximum
        )
        for index, value in cases:
            fields = valid_response()
            fields[index] = value
            with self.subTest(index=index, value=value):
                with self.assertRaisesRegex(harness.HarnessError, "timing"):
                    harness.parse_benchmark_response(fields)

        fields = valid_response()
        fields[38:40] = ["0", "0"]
        with self.assertRaisesRegex(harness.HarnessError, "late timing"):
            harness.parse_benchmark_response(fields)

    def test_zero_count_requires_zero_summary(self) -> None:
        fields = fail_response()
        fields[18] = fields[29] = "0"
        fields[30:33] = ["1", "0", "0"]

        with self.assertRaisesRegex(harness.HarnessError, "zero"):
            harness.parse_benchmark_response(fields)

    def test_rejects_physically_impossible_pass_metrics(self) -> None:
        fields = valid_response()
        fields[35] = "14999"
        with self.assertRaisesRegex(harness.HarnessError, "LCD minimum"):
            harness.parse_benchmark_response(fields)

        fields = valid_response()
        fields[20] = "13636364"  # Just below the 22.000 FPS acceptance floor.
        with self.assertRaisesRegex(harness.HarnessError, "below 22 FPS"):
            harness.parse_benchmark_response(fields)

        fields = valid_response()
        fields[20] = "13392800"  # Just above the 22.400 FPS ceiling.
        with self.assertRaisesRegex(harness.HarnessError, "FPS"):
            harness.parse_benchmark_response(fields)


class BenchmarkTransportTest(unittest.TestCase):
    def test_benchmark_sends_once_then_waits_at_least_sixty_seconds(self) -> None:
        port = harness.HarnessPort("/dev/fake", timeout=20.0)
        port.sequence = 41
        port._write_all = mock.Mock()

        def wait_for_result(sequence: int, **kwargs: float) -> list[str]:
            port._write_all.assert_called_once_with(b"@WP1,42,BENCH_START\r\n")
            self.assertEqual(sequence, 42)
            self.assertEqual(kwargs, {"timeout": 60.0})
            return valid_response()

        port._wait_for_sequence = mock.Mock(side_effect=wait_for_result)

        result = port.benchmark()

        self.assertTrue(result.passed)
        port._wait_for_sequence.assert_called_once()

    def test_benchmark_keeps_longer_global_timeout(self) -> None:
        port = harness.HarnessPort("/dev/fake", timeout=75.0)
        port.sequence = 41
        port._write_all = mock.Mock()
        port._wait_for_sequence = mock.Mock(return_value=valid_response())

        port.benchmark()

        port._wait_for_sequence.assert_called_once_with(42, timeout=75.0)

    def test_wait_method_raises_same_sequence_immediate_error(self) -> None:
        port = harness.HarnessPort("/dev/fake", timeout=20.0)
        port._next_protocol_fields = mock.Mock(
            return_value=["@WP1", "42", "ERR", "BENCH_BUSY"]
        )

        with self.assertRaisesRegex(harness.HarnessError, "BENCH_BUSY"):
            port._wait_for_sequence(42, timeout=60.0)


class BenchmarkMainTest(unittest.TestCase):
    def test_fail_prints_metrics_and_exits_one(self) -> None:
        result = harness.parse_benchmark_response(fail_response())
        port_context = mock.MagicMock()
        port_context.__enter__.return_value.benchmark.return_value = result
        stdout = io.StringIO()

        with mock.patch.object(
            sys, "argv", ["wiphone_harness.py", "--port", "/dev/fake", "benchmark"]
        ), mock.patch.object(harness, "HarnessPort", return_value=port_context), \
                contextlib.redirect_stdout(stdout):
            exit_code = harness.main()

        self.assertEqual(exit_code, 1)
        self.assertIn("status=FAIL\n", stdout.getvalue())
        self.assertIn("error=WORK_CRC\n", stdout.getvalue())
        self.assertIn("fps=13.333\n", stdout.getvalue())


class SystemBenchmarkParserTest(unittest.TestCase):
    def parse(
        self,
        fields: list[str],
        request: harness.SystemBenchmarkRequest | None = None,
    ) -> harness.SystemBenchmarkResult:
        if request is None:
            request = system_request()
        return harness.parse_system_benchmark_response(
            fields, test_contract(), request=request, expected_sequence=42
        )

    def test_standard_pass_and_stable_output(self) -> None:
        result = self.parse(valid_system_benchmark_response())

        self.assertTrue(result.passed)
        self.assertEqual(result.actual_crcs, TEST_ACTUAL_CRCS)
        self.assertEqual(result.subtest_scores, (1000, 500, 2000))
        lines = harness.system_benchmark_output_lines(result)
        self.assertEqual(lines[:6], [
            "benchmark=SYSTEM_BENCH",
            "version=V1",
            "run=PASS",
            "official=1",
            "safe=1",
            "profile=STANDARD",
        ])
        self.assertIn("test.MEM.median_us=400", lines)
        self.assertIn("test.LCD.actual_crc=33333333", lines)
        self.assertIn("domain.CORE.score=707", lines)
        self.assertEqual(lines[-1], "total_us=123456")

    def test_standard_invalid_crc(self) -> None:
        fields = valid_system_benchmark_response()
        actual = ("DEADBEEF", None, None)
        set_system_value(fields, "run", "INVALID")
        set_system_value(fields, "off", "0")
        set_system_value(fields, "gold", "0")
        set_system_value(fields, "wc", test_aggregate_work_crc(actual))
        set_system_value(fields, "ac", ";".join(value or "-" for value in actual))
        set_system_value(fields, "fail", "INT:11111111:DEADBEEF")
        set_system_value(fields, "n", "9;0;0")
        set_system_value(fields, "med", "100;-;-")
        set_system_value(fields, "ss", "-;-;-")
        set_system_value(fields, "ds", "-;-")
        set_system_value(fields, "gs", "-")
        set_system_value(fields, "bl", "NONE")
        set_system_value(fields, "bg", "-")
        set_system_value(fields, "bd", "-")

        result = self.parse(fields)

        self.assertEqual(result.run_status, "INVALID")
        self.assertFalse(result.official)
        self.assertEqual(result.failure.actual_crc, "DEADBEEF")

    def test_standard_blocked_has_no_work_or_scores(self) -> None:
        fields = valid_system_benchmark_response()
        for key, value in (
            ("run", "BLOCKED"), ("off", "0"), ("gold", "-"), ("wc", "-"),
            ("ac", "-;-;-"), ("n", "0;0;0"), ("med", "-;-;-"),
            ("ss", "-;-;-"), ("ds", "-;-"), ("gs", "-"),
            ("bl", "INCOMPATIBLE"), ("bg", "-"), ("bd", "-"),
            ("hw", "DDDDDDDD"),
        ):
            set_system_value(fields, key, value)

        result = self.parse(fields)

        self.assertEqual(result.run_status, "BLOCKED")
        self.assertEqual(result.repetitions, (0, 0, 0))
        self.assertEqual(result.medians_us, (None, None, None))

    def test_standard_unsafe_cannot_be_official(self) -> None:
        fields = valid_system_benchmark_response()
        for key, value in (
            ("run", "UNSAFE"), ("off", "0"), ("safe", "0"),
            ("ss", "-;-;-"), ("ds", "-;-"), ("gs", "-"),
            ("bl", "NONE"), ("bg", "-"), ("bd", "-"),
        ):
            set_system_value(fields, key, value)
        result = self.parse(fields)
        self.assertEqual(result.run_status, "UNSAFE")
        self.assertFalse(result.safe)

        set_system_value(fields, "off", "1")
        with self.assertRaisesRegex(harness.HarnessError, "unsafe"):
            self.parse(fields)

    def test_standard_unsafe_preserves_golden_mismatch_evidence(self) -> None:
        fields = valid_system_benchmark_response()
        actual = ("DEADBEEF", None, None)
        for key, value in (
            ("run", "UNSAFE"), ("off", "0"), ("safe", "0"),
            ("gold", "0"), ("wc", test_aggregate_work_crc(actual)),
            ("ac", "DEADBEEF;-;-"),
            ("fail", "INT:11111111:DEADBEEF"),
            ("n", "9;0;0"), ("med", "100;-;-"),
            ("ss", "-;-;-"), ("ds", "-;-"), ("gs", "-"),
            ("bl", "NONE"), ("bg", "-"), ("bd", "-"),
        ):
            set_system_value(fields, key, value)

        result = self.parse(fields)

        self.assertEqual(result.run_status, "UNSAFE")
        self.assertEqual(result.golden, False)
        self.assertEqual(result.failure.actual_crc, "DEADBEEF")

    def test_standard_cancelled_preserves_safe_completed_prefix(self) -> None:
        fields = valid_system_benchmark_response()
        actual = (TEST_ACTUAL_CRCS[0], None, None)
        for key, value in (
            ("run", "CANCELLED"), ("off", "0"), ("gold", "-"),
            ("wc", test_aggregate_work_crc(actual)), ("ac", "11111111;-;-"),
            ("n", "9;0;0"), ("med", "100;-;-"),
            ("ss", "-;-;-"), ("ds", "-;-"), ("gs", "-"),
            ("bl", "NONE"), ("bg", "-"), ("bd", "-"), ("tm", "500"),
        ):
            set_system_value(fields, key, value)

        result = self.parse(fields)

        self.assertEqual(result.run_status, "CANCELLED")
        self.assertTrue(result.safe)
        self.assertFalse(result.official)

    def test_standard_runtime_fail_accepts_consistent_partial_evidence(self) -> None:
        fields = valid_system_benchmark_response()
        actual = (TEST_ACTUAL_CRCS[0], None, None)
        for key, value in (
            ("run", "FAIL"), ("off", "0"), ("gold", "-"),
            ("wc", test_aggregate_work_crc(actual)), ("ac", "11111111;-;-"),
            ("n", "9;0;0"), ("med", "100;-;-"),
            ("ss", "-;-;-"), ("ds", "-;-"), ("gs", "-"),
            ("bl", "NONE"), ("bg", "-"), ("bd", "-"),
        ):
            set_system_value(fields, key, value)

        result = self.parse(fields)

        self.assertEqual(result.run_status, "FAIL")
        self.assertEqual(result.actual_crcs, actual)

    def test_extended_pass_mixed_skip_and_all_skip(self) -> None:
        fields = valid_system_benchmark_response(
            "EXTENDED", 0x3, ("PASS", "SKIP", "SKIP")
        )
        result = self.parse(fields, system_request("EXTENDED", 0x3))
        self.assertEqual(result.run_status, "PASS")
        self.assertEqual([item.status for item in result.diagnostics], [
            "PASS", "SKIP", "SKIP"
        ])

        fields = valid_system_benchmark_response("EXTENDED", 0)
        result = self.parse(fields, system_request("EXTENDED", 0))
        self.assertEqual(result.run_status, "SKIP")
        self.assertTrue(result.official_passed)
        self.assertFalse(result.passed)

    def test_extended_diag_fail_preserves_standard_score(self) -> None:
        fields = valid_system_benchmark_response(
            "EXTENDED", 0x2, ("SKIP", "DIAG_FAIL", "SKIP")
        )
        result = self.parse(fields, system_request("EXTENDED", 0x2))

        self.assertEqual(result.run_status, "DIAG_FAIL")
        self.assertTrue(result.official_passed)
        self.assertEqual(result.global_score, _system_scores()[2])

    def test_extended_unsafe_preserves_completed_diagnostic_evidence(self) -> None:
        fields = valid_system_benchmark_response(
            "EXTENDED", 0x3, ("PASS", "UNSAFE", "SKIP")
        )
        for key, value in (
            ("off", "0"), ("safe", "0"),
            ("ss", "-;-;-"), ("ds", "-;-"), ("gs", "-"),
            ("bl", "NONE"), ("bg", "-"), ("bd", "-"),
        ):
            set_system_value(fields, key, value)

        result = self.parse(fields, system_request("EXTENDED", 0x3))

        self.assertEqual(result.run_status, "UNSAFE")
        self.assertFalse(result.official)
        self.assertEqual(
            [item.status for item in result.diagnostics],
            ["PASS", "UNSAFE", "SKIP"],
        )

        set_system_value(fields, "ac", "11111111;-;-")
        set_system_value(
            fields,
            "wc",
            test_aggregate_work_crc((TEST_ACTUAL_CRCS[0], None, None)),
        )
        set_system_value(fields, "gold", "-")
        set_system_value(fields, "n", "9;0;0")
        set_system_value(fields, "med", "100;-;-")
        with self.assertRaisesRegex(harness.HarnessError, "valid Standard core"):
            self.parse(fields, system_request("EXTENDED", 0x3))

    def test_extended_cancelled_preserves_completed_diagnostics(self) -> None:
        fields = valid_system_benchmark_response(
            "EXTENDED", 0x3, ("PASS", "SKIP", "SKIP")
        )
        for key, value in (
            ("run", "CANCELLED"), ("off", "0"),
            ("ss", "-;-;-"), ("ds", "-;-"), ("gs", "-"),
            ("bl", "NONE"), ("bg", "-"), ("bd", "-"),
        ):
            set_system_value(fields, key, value)

        result = self.parse(fields, system_request("EXTENDED", 0x3))

        self.assertEqual(result.run_status, "CANCELLED")
        self.assertTrue(result.safe)
        self.assertEqual(result.diagnostics[0].status, "PASS")

    def test_network_bit_requires_separate_authorization(self) -> None:
        contract = test_contract()
        with self.assertRaisesRegex(harness.HarnessError, "allow-network"):
            harness.validate_system_benchmark_request(
                system_request("EXTENDED", 0x4, False), contract
            )

        fields = valid_system_benchmark_response(
            "EXTENDED", 0x4, ("SKIP", "SKIP", "PASS")
        )
        result = self.parse(fields, system_request("EXTENDED", 0x4, True))
        self.assertEqual(result.diagnostics[2].status, "PASS")

    def test_rejects_invalid_extended_mask_and_diagnostic_semantics(self) -> None:
        fields = valid_system_benchmark_response("EXTENDED", 0)
        set_system_value(fields, "xd", "P:1024:500;S:0:0;S:0:0")
        set_system_value(fields, "run", "PASS")
        with self.assertRaisesRegex(harness.HarnessError, "unselected"):
            self.parse(fields, system_request("EXTENDED", 0))

        fields = valid_system_benchmark_response("EXTENDED", 0)
        set_system_value(fields, "run", "PASS")
        with self.assertRaisesRegex(harness.HarnessError, "aggregate"):
            self.parse(fields, system_request("EXTENDED", 0))

        fields = valid_system_benchmark_response("EXTENDED", 0x1)
        set_system_value(fields, "xm", "00000002")
        with self.assertRaisesRegex(harness.HarnessError, "requested mask"):
            self.parse(fields, system_request("EXTENDED", 0x1))

    def test_safe_extended_request_builder_has_no_arbitrary_mask(self) -> None:
        request = harness.build_system_benchmark_request(
            "extended",
            test_contract(),
            storage=("spiffs",),
            allow_dma=True,
            allow_network=False,
        )
        self.assertEqual(request.canonical_mask, "00000003")

        with self.assertRaisesRegex(harness.HarnessError, "Standard"):
            harness.build_system_benchmark_request(
                "standard", test_contract(), storage=("spiffs",)
            )

    def test_generated_contract_mapping_adapter(self) -> None:
        source = test_contract()
        data = {
            "standard_profile_id": source.standard_profile_id,
            "extended_profile_id": source.extended_profile_id,
            "standard_profile_crc": source.standard_profile_crc,
            "extended_profile_crc": source.extended_profile_crc,
            "repetitions": source.repetitions,
            "test_ids": source.test_ids,
            "domain_ids": source.domain_ids,
            "test_domains": source.test_domains,
            "reference_times_us": source.reference_times_us,
            "expected_test_crcs": source.expected_test_crcs,
            "expected_work_crc": source.expected_work_crc,
            "max_score": source.max_score,
            "supported_hardware_crcs": source.supported_hardware_crcs,
            "diagnostics": [
                {
                    "identifier": item.identifier,
                    "mask_bit": item.mask_bit,
                    "permission": item.permission,
                    "reports_bytes": item.reports_bytes,
                }
                for item in source.diagnostics
            ],
            "geomean_unit_vectors": [
                {"values": values, "expected": expected}
                for values, expected in source.geomean_unit_vectors
            ],
        }
        module = mock.Mock(
            fixed_geomean=test_geomean,
            baseline_delta=source.baseline_delta,
            aggregate_work_crc=test_aggregate_work_crc,
        )

        adapted = harness._contract_from_mapping(data, module)

        self.assertEqual(adapted.test_ids, source.test_ids)
        self.assertEqual(adapted.allowed_extended_mask, 0x7)
        self.assertEqual(adapted.expected_work_crc, source.expected_work_crc)

    def test_rejects_score_domain_global_and_baseline_tampering(self) -> None:
        for key, value, message in (
            ("ss", "999;500;2000", "subtest"),
            ("ds", "708;2000", "domain"),
            ("gs", "1190", "global"),
            ("bd", "188", "baseline"),
        ):
            fields = valid_system_benchmark_response()
            set_system_value(fields, key, value)
            with self.subTest(key=key):
                with self.assertRaisesRegex(harness.HarnessError, message):
                    self.parse(fields)

    def test_score_round_half_up_boundary(self) -> None:
        self.assertEqual(harness._system_benchmark_score(1, 16), 63)
        self.assertEqual(harness._system_benchmark_score(1, 17), 59)
        self.assertEqual(harness._system_benchmark_score(3, 16), 188)

    def test_rejects_actual_crc_and_work_aggregate_tampering(self) -> None:
        fields = valid_system_benchmark_response()
        set_system_value(fields, "wc", "FFFFFFFF")
        with self.assertRaisesRegex(harness.HarnessError, "actual CRC list"):
            self.parse(fields)

        fields = valid_system_benchmark_response()
        set_system_value(fields, "ac", "11111111;22222222;DEADBEEF")
        with self.assertRaisesRegex(harness.HarnessError, "actual CRC list"):
            self.parse(fields)

    def test_rejects_duplicate_unknown_missing_and_out_of_order_keys(self) -> None:
        duplicate = valid_system_benchmark_response()
        duplicate[-1] = duplicate[-2]
        unknown = valid_system_benchmark_response()
        unknown[-1] = "wat=1"
        missing = valid_system_benchmark_response()[:-1]
        out_of_order = valid_system_benchmark_response()
        out_of_order[-1], out_of_order[-2] = out_of_order[-2], out_of_order[-1]
        cases = (
            (duplicate, "duplicate"),
            (unknown, "unknown"),
            (missing, "missing"),
            (out_of_order, "out of order"),
        )
        for fields, message in cases:
            with self.subTest(message=message):
                with self.assertRaisesRegex(harness.HarnessError, message):
                    self.parse(fields)

    def test_rejects_malformed_lists_crc_build_id_and_numerics(self) -> None:
        cases = (
            ("med", "100;;200", "median"),
            ("n", "9;9", "repetition"),
            ("ac", "11111111;22222222", "actual CRC"),
            ("ac", "11111111;22222222;deadbeef", "actual CRC"),
            ("bid", "B1-0123456789abcdef", "build ID"),
            ("hw", "0xCCCCCC", "hardware CRC"),
            ("tm", str(1 << 64), "range"),
            ("n", f"9;9;{1 << 32}", "range"),
        )
        for key, value, message in cases:
            fields = valid_system_benchmark_response()
            set_system_value(fields, key, value)
            with self.subTest(key=key, value=value):
                with self.assertRaisesRegex(harness.HarnessError, message):
                    self.parse(fields)

    def test_rejects_inconsistent_completed_test_state(self) -> None:
        fields = valid_system_benchmark_response()
        set_system_value(fields, "n", "1;9;9")
        with self.assertRaisesRegex(harness.HarnessError, "repetition count"):
            self.parse(fields)

        fields = valid_system_benchmark_response()
        for key, value in (
            ("run", "FAIL"), ("off", "0"), ("gold", "-"), ("wc", "-"),
            ("ac", "-;-;-"), ("n", "9;0;0"), ("med", "100;-;-"),
            ("ss", "-;-;-"), ("ds", "-;-"), ("gs", "-"),
            ("bl", "NONE"), ("bg", "-"), ("bd", "-"),
        ):
            set_system_value(fields, key, value)
        with self.assertRaisesRegex(harness.HarnessError, "actual CRC presence"):
            self.parse(fields)

    def test_rejects_non_uint32_metrics_and_zero_actual_crc(self) -> None:
        fields = valid_system_benchmark_response()
        set_system_value(fields, "med", f"{1 << 32};400;200")
        with self.assertRaisesRegex(harness.HarnessError, "median.*range"):
            self.parse(fields)

        fields = valid_system_benchmark_response("EXTENDED", 0x1)
        set_system_value(fields, "xd", f"P:{1 << 32}:500;S:0:0;S:0:0")
        with self.assertRaisesRegex(harness.HarnessError, "byte count.*range"):
            self.parse(fields, system_request("EXTENDED", 0x1))

        fields = valid_system_benchmark_response()
        actual = ("00000000", TEST_ACTUAL_CRCS[1], TEST_ACTUAL_CRCS[2])
        set_system_value(fields, "ac", ";".join(actual))
        set_system_value(fields, "wc", test_aggregate_work_crc(actual))
        with self.assertRaisesRegex(harness.HarnessError, "must be non-zero"):
            self.parse(fields)

    def test_rejects_derived_golden_baseline_and_total_tampering(self) -> None:
        fields = valid_system_benchmark_response()
        set_system_value(fields, "gold", "-")
        with self.assertRaisesRegex(harness.HarnessError, "golden=1"):
            self.parse(fields)

        fields = valid_system_benchmark_response()
        set_system_value(fields, "bg", str(test_contract().max_score + 1))
        with self.assertRaisesRegex(harness.HarnessError, "baseline global score.*range"):
            self.parse(fields)

        fields = valid_system_benchmark_response()
        minimum_total = (
            test_contract().repetitions - test_contract().repetitions // 2
        ) * sum(TEST_MEDIANS_US)
        set_system_value(fields, "tm", str(minimum_total - 1))
        with self.assertRaisesRegex(harness.HarnessError, "shorter than measured"):
            self.parse(fields)

        fields = valid_system_benchmark_response()
        actual = (TEST_ACTUAL_CRCS[0], None, None)
        for key, value in (
            ("run", "FAIL"), ("off", "0"), ("gold", "-"),
            ("wc", test_aggregate_work_crc(actual)), ("ac", "11111111;-;-"),
            ("n", "9;0;0"), ("med", "100;-;-"),
            ("ss", "-;-;-"), ("ds", "-;-"), ("gs", "-"),
            ("bl", "NONE"), ("bg", "-"), ("bd", "-"), ("tm", "499"),
        ):
            set_system_value(fields, key, value)
        with self.assertRaisesRegex(harness.HarnessError, "shorter than measured"):
            self.parse(fields)

    def test_rejects_status_and_baseline_combinations(self) -> None:
        fields = valid_system_benchmark_response()
        set_system_value(fields, "gold", "0")
        with self.assertRaisesRegex(harness.HarnessError, "golden"):
            self.parse(fields)

        fields = valid_system_benchmark_response()
        set_system_value(fields, "bl", "INCOMPATIBLE")
        with self.assertRaisesRegex(harness.HarnessError, "non-compatible"):
            self.parse(fields)

        fields = valid_system_benchmark_response()
        set_system_value(fields, "run", "SKIP")
        with self.assertRaisesRegex(harness.HarnessError, "Standard"):
            self.parse(fields)

    def test_report_capacity_accepts_893_and_rejects_894_bytes(self) -> None:
        fields = valid_system_benchmark_response()
        size = len(",".join(fields).encode("ascii"))
        self.assertLess(size, 893)
        fw_index = 4 + harness.SYSTEM_BENCHMARK_KEYS.index("fw")
        fields[fw_index] += "X" * (893 - size)
        self.assertEqual(len(",".join(fields).encode("ascii")), 893)
        self.assertTrue(self.parse(fields).passed)

        fields[fw_index] += "X"
        with self.assertRaisesRegex(harness.HarnessError, "894 bytes"):
            self.parse(fields)

    def test_rejects_truncation_and_wrong_sequence(self) -> None:
        fields = valid_system_benchmark_response()
        fields[-1] = "tm="
        with self.assertRaises(harness.HarnessError):
            self.parse(fields)

        with self.assertRaisesRegex(harness.HarnessError, "sequence"):
            harness.parse_system_benchmark_response(
                valid_system_benchmark_response(),
                test_contract(),
                request=system_request(),
                expected_sequence=43,
            )


class SystemBenchmarkCalibrationParserTest(unittest.TestCase):
    def parse(
        self,
        fields: list[str],
        request: harness.SystemBenchmarkRequest | None = None,
    ) -> harness.SystemBenchmarkResult:
        if request is None:
            request = system_request()
        return harness.parse_system_benchmark_calibration_response(
            fields,
            test_calibration_contract(),
            request=request,
            expected_sequence=42,
        )

    def test_standard_calibration_is_complete_non_official_evidence(self) -> None:
        result = self.parse(valid_system_benchmark_calibration_response())

        self.assertTrue(result.calibration_passed)
        self.assertFalse(result.passed)
        self.assertFalse(result.official)
        self.assertEqual(result.actual_crcs, TEST_ACTUAL_CRCS)
        self.assertEqual(result.medians_us, TEST_MEDIANS_US)
        self.assertEqual(result.subtest_scores, (None, None, None))
        self.assertIsNone(result.global_score)

    def test_extended_calibration_preserves_diagnostics(self) -> None:
        fields = valid_system_benchmark_calibration_response(
            "EXTENDED", 0x3, ("PASS", "SKIP", "SKIP")
        )
        result = self.parse(fields, system_request("EXTENDED", 0x3))

        self.assertTrue(result.calibration_passed)
        self.assertEqual(
            [diagnostic.status for diagnostic in result.diagnostics],
            ["PASS", "SKIP", "SKIP"],
        )

        fields = valid_system_benchmark_calibration_response(
            "EXTENDED", 0x2, ("SKIP", "DIAG_FAIL", "SKIP")
        )
        result = self.parse(fields, system_request("EXTENDED", 0x2))
        self.assertFalse(result.calibration_passed)
        self.assertEqual(result.run_status, "CALIBRATION")

    def test_unsafe_calibration_accepts_consistent_completed_prefix(self) -> None:
        fields = valid_system_benchmark_calibration_response()
        actual = (TEST_ACTUAL_CRCS[0], None, None)
        for key, value in (
            ("run", "UNSAFE"),
            ("safe", "0"),
            ("wc", test_aggregate_work_crc(actual)),
            ("ac", "11111111;-;-"),
            ("n", "9;0;0"),
            ("med", "100;-;-"),
            ("tm", "500"),
        ):
            set_system_value(fields, key, value)

        result = self.parse(fields)

        self.assertEqual(result.run_status, "UNSAFE")
        self.assertFalse(result.safe)
        self.assertEqual(result.actual_crcs, actual)

    def test_cancelled_calibration_accepts_consistent_safe_prefix(self) -> None:
        fields = valid_system_benchmark_calibration_response()
        actual = (TEST_ACTUAL_CRCS[0], None, None)
        for key, value in (
            ("run", "CANCELLED"),
            ("wc", test_aggregate_work_crc(actual)),
            ("ac", "11111111;-;-"),
            ("n", "9;0;0"),
            ("med", "100;-;-"),
            ("tm", "500"),
        ):
            set_system_value(fields, key, value)

        result = self.parse(fields)

        self.assertEqual(result.run_status, "CANCELLED")
        self.assertTrue(result.safe)
        self.assertFalse(result.calibration_passed)

    def test_rejects_official_scores_golden_and_incomplete_success(self) -> None:
        cases = (
            (("off", "1"), "cannot be official"),
            (("ss", "1;2;3"), "official scores"),
            (("gold", "1"), "frozen golden"),
            (("n", "9;0;0"), "inconsistent|every workload"),
            (("wc", "FFFFFFFF"), "work CRC"),
        )
        for change, message in cases:
            fields = valid_system_benchmark_calibration_response()
            set_system_value(fields, *change)
            with self.subTest(change=change):
                with self.assertRaisesRegex(harness.HarnessError, message):
                    self.parse(fields)

    def test_network_calibration_still_requires_host_authorization(self) -> None:
        fields = valid_system_benchmark_calibration_response(
            "EXTENDED", 0x4, ("SKIP", "SKIP", "PASS")
        )
        with self.assertRaisesRegex(harness.HarnessError, "allow-network"):
            self.parse(fields, system_request("EXTENDED", 0x4))

        result = self.parse(fields, system_request("EXTENDED", 0x4, True))
        self.assertTrue(result.calibration_passed)


class SystemBenchmarkTransportTest(unittest.TestCase):
    def test_standard_is_one_write_without_ack_and_uses_suite_timeout(self) -> None:
        port = harness.HarnessPort("/dev/fake", timeout=20.0)
        port.sequence = 41
        port._write_all = mock.Mock()

        def wait_for_result(sequence: int, **kwargs: float) -> list[str]:
            port._write_all.assert_called_once_with(
                b"@WP1,42,SYSTEM_BENCH_START,STANDARD\r\n"
            )
            self.assertEqual(sequence, 42)
            self.assertEqual(kwargs, {"timeout": 180.0})
            return valid_system_benchmark_response()

        port._wait_for_sequence = mock.Mock(side_effect=wait_for_result)
        result = port.system_benchmark(system_request(), test_contract())
        self.assertTrue(result.passed)
        port._wait_for_sequence.assert_called_once()

    def test_extended_writes_one_canonical_mask_and_uses_longer_timeout(self) -> None:
        port = harness.HarnessPort("/dev/fake", timeout=301.0)
        port.sequence = 41
        port._write_all = mock.Mock()
        port._wait_for_sequence = mock.Mock(
            return_value=valid_system_benchmark_response(
                "EXTENDED", 0x3, ("PASS", "PASS", "SKIP")
            )
        )

        port.system_benchmark(system_request("EXTENDED", 0x3), test_contract())

        port._write_all.assert_called_once_with(
            b"@WP1,42,SYSTEM_BENCH_START,EXTENDED,00000003\r\n"
        )
        port._wait_for_sequence.assert_called_once_with(42, timeout=301.0)

    def test_calibration_contract_selects_non_official_parser(self) -> None:
        port = harness.HarnessPort("/dev/fake", timeout=20.0)
        port.sequence = 41
        port._write_all = mock.Mock()
        port._wait_for_sequence = mock.Mock(
            return_value=valid_system_benchmark_calibration_response()
        )

        result = port.system_benchmark(
            system_request(), test_calibration_contract()
        )

        self.assertTrue(result.calibration_passed)
        port._write_all.assert_called_once_with(
            b"@WP1,42,SYSTEM_BENCH_START,STANDARD\r\n"
        )

    def test_intermediate_ack_is_rejected_not_polled(self) -> None:
        port = harness.HarnessPort("/dev/fake", timeout=20.0)
        port.sequence = 41
        port._write_all = mock.Mock()
        port._wait_for_sequence = mock.Mock(
            return_value=["@WP1", "42", "OK", "SYSTEM_BENCH_STARTED"]
        )

        with self.assertRaisesRegex(harness.HarnessError, "header"):
            port.system_benchmark(system_request(), test_contract())
        port._write_all.assert_called_once()
        port._wait_for_sequence.assert_called_once()

    def test_foreign_sequence_is_ignored_until_matching_final(self) -> None:
        port = harness.HarnessPort("/dev/fake", timeout=20.0)
        port.sequence = 41
        port._write_all = mock.Mock()
        foreign = valid_system_benchmark_response()
        foreign[1] = "99"
        port._next_protocol_fields = mock.Mock(
            side_effect=[foreign, valid_system_benchmark_response()]
        )

        result = port.system_benchmark(system_request(), test_contract())

        self.assertTrue(result.passed)
        self.assertEqual(port._next_protocol_fields.call_count, 2)

    def test_timeout_disconnect_and_overflow_error_propagate(self) -> None:
        for error in (
            harness.HarnessError("timed out waiting for the WiPhone"),
            harness.HarnessError("serial device disconnected"),
        ):
            port = harness.HarnessPort("/dev/fake", timeout=20.0)
            port.sequence = 41
            port._write_all = mock.Mock()
            port._next_protocol_fields = mock.Mock(side_effect=error)
            with self.subTest(error=str(error)):
                with self.assertRaisesRegex(harness.HarnessError, str(error)):
                    port.system_benchmark(system_request(), test_contract())

        port = harness.HarnessPort("/dev/fake", timeout=20.0)
        port.sequence = 41
        port._write_all = mock.Mock()
        port._next_protocol_fields = mock.Mock(
            return_value=["@WP1", "42", "ERR", "REPORT_OVERFLOW"]
        )
        with self.assertRaisesRegex(harness.HarnessError, "REPORT_OVERFLOW"):
            port.system_benchmark(system_request(), test_contract())


class SystemBenchmarkMainTest(unittest.TestCase):
    def test_calibration_flag_uses_explicit_contract_and_exits_zero(self) -> None:
        contract = test_calibration_contract()
        result = harness.parse_system_benchmark_calibration_response(
            valid_system_benchmark_calibration_response(),
            contract,
            request=system_request(),
        )
        port_context = mock.MagicMock()
        port_context.__enter__.return_value.system_benchmark.return_value = result
        stdout = io.StringIO()

        with mock.patch.object(sys, "argv", [
            "wiphone_harness.py", "--port", "/dev/fake", "system-benchmark",
            "--calibration", "--profile", "standard",
        ]), mock.patch.object(
            harness,
            "load_system_benchmark_calibration_contract",
            return_value=contract,
        ) as calibration_loader, mock.patch.object(
            harness, "load_system_benchmark_contract"
        ) as official_loader, mock.patch.object(
            harness, "HarnessPort", return_value=port_context
        ), contextlib.redirect_stdout(stdout):
            exit_code = harness.main()

        self.assertEqual(exit_code, 0)
        calibration_loader.assert_called_once_with()
        official_loader.assert_not_called()
        self.assertIn("run=CALIBRATION\n", stdout.getvalue())
        self.assertIn("official=0\n", stdout.getvalue())

    def test_diag_fail_prints_official_metrics_and_exits_one(self) -> None:
        result = harness.parse_system_benchmark_response(
            valid_system_benchmark_response(
                "EXTENDED", 0x2, ("SKIP", "DIAG_FAIL", "SKIP")
            ),
            test_contract(),
            request=system_request("EXTENDED", 0x2),
        )
        port_context = mock.MagicMock()
        port_context.__enter__.return_value.system_benchmark.return_value = result
        stdout = io.StringIO()

        with mock.patch.object(sys, "argv", [
            "wiphone_harness.py", "--port", "/dev/fake", "system-benchmark",
            "--profile", "extended", "--allow-dma",
        ]), mock.patch.object(
            harness, "load_system_benchmark_contract", return_value=test_contract()
        ), mock.patch.object(
            harness, "HarnessPort", return_value=port_context
        ), contextlib.redirect_stdout(stdout):
            exit_code = harness.main()

        self.assertEqual(exit_code, 1)
        self.assertIn("run=DIAG_FAIL\n", stdout.getvalue())
        self.assertIn("official=1\n", stdout.getvalue())
        self.assertIn("extended.DMA.status=DIAG_FAIL\n", stdout.getvalue())


if __name__ == "__main__":
    unittest.main()
