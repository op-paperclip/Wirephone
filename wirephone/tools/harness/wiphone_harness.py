#!/usr/bin/env python3
"""Control a WIPHONE_TEST_HARNESS build over the CP2104 UART."""

from __future__ import annotations

import argparse
import base64
import binascii
from dataclasses import dataclass
import errno
import fcntl
import glob
import importlib.util
import os
from pathlib import Path
import re
import secrets
import select
import struct
import sys
import tempfile
import termios
import time
from typing import Any, Callable, Mapping, Sequence
import zlib

BAUD = 500_000
PROTOCOL = "@WP1"
BENCHMARK_TIMEOUT = 60.0
SYSTEM_BENCHMARK_STANDARD_TIMEOUT = 180.0
SYSTEM_BENCHMARK_EXTENDED_TIMEOUT = 300.0
SYSTEM_BENCHMARK_TX_CAPACITY = 896
SYSTEM_BENCHMARK_MAX_REPORT_BYTES = SYSTEM_BENCHMARK_TX_CAPACITY - 3
SYSTEM_BENCHMARK_KEYS = (
    "run", "off", "safe", "p", "pid", "xid", "bid", "fw", "pc", "xc",
    "hw", "gold", "wc", "ac", "fail", "n", "med", "ss", "ds", "gs", "bl",
    "bg", "bd", "xm", "xd", "tm",
)
BENCHMARK_FIELD_COUNT = 40
BENCHMARK_LCD_MIN_US = 30_000
BENCHMARK_MIN_FPS_MILLI = 22_000
BENCHMARK_MAX_FPS_MILLI = 22_400
BENCHMARK_PROFILE_CRC = "B2A2C65D"
BENCHMARK_WORK_CRC = "0D4BBA34"
BENCHMARK_FRAME_CRC = "B68BE2E2"
GAME_FPS_FIELD_COUNT = 22
GAME_FPS_INTERVALS = 300
GAME_FPS_MIN_FPS_MILLI = 22_000
GAME_FPS_MAX_FPS_MILLI = 22_400
UINT32_MAX = (1 << 32) - 1
UINT64_MAX = (1 << 64) - 1
INT32_MIN = -(1 << 31)
INT32_MAX = (1 << 31) - 1
KEYS = (
    "0", "1", "2", "3", "4", "5", "6", "7", "8", "9",
    "STAR", "HASH", "UP", "DOWN", "LEFT", "RIGHT", "OK", "BACK",
    "SELECT", "CALL", "END", "F1", "F2", "F3", "F4",
)


class HarnessError(RuntimeError):
    pass


@dataclass(frozen=True)
class GameFpsResult:
    sequence: int
    status: str
    error: str
    intervals: int
    frames: int
    wall_us: int
    r_n: int
    r_sum: int
    r_min: int
    r_max: int
    lcd_n: int
    lcd_sum: int
    lcd_min: int
    lcd_max: int
    late_n: int
    late_sum: int
    late_max: int
    total_completions: int

    @property
    def passed(self) -> bool:
        return self.status == "PASS"

    @property
    def actual_fps(self) -> float:
        if not self.wall_us:
            return 0.0
        return self.intervals * 1_000_000.0 / self.wall_us


@dataclass(frozen=True)
class BenchmarkResult:
    sequence: int
    status: str
    error: str
    profile: str
    fw: str
    width: int
    height: int
    fmt: str
    spi_hz: int
    cpu_mhz: int
    profile_crc: str
    steps: int
    sim_ms: int
    game_ms: int
    frames: int
    pushes: int
    wall_us: int
    finish: int
    finish_step: int
    work_crc: str
    frame_crc: str
    p_n: int
    p_sum: int
    p_min: int
    p_max: int
    r_n: int
    r_sum: int
    r_min: int
    r_max: int
    lcd_n: int
    lcd_sum: int
    lcd_min: int
    lcd_max: int
    late_n: int
    late_sum: int
    late_max: int

    @property
    def passed(self) -> bool:
        return self.status == "PASS"

    @property
    def actual_fps(self) -> float:
        if not self.wall_us:
            return 0.0
        return self.pushes * 1_000_000.0 / self.wall_us


@dataclass(frozen=True)
class SystemBenchmarkDiagnosticContract:
    identifier: str
    mask_bit: int
    permission: str
    reports_bytes: bool = False


@dataclass(frozen=True)
class SystemBenchmarkContract:
    """Generated profile metadata needed by the strict host parser.

    Tests inject an explicit test-only instance. The command-line client loads
    the production instance from the generated profile mirror instead of
    embedding unfinished goldens or reference times here.
    """

    standard_profile_id: str
    extended_profile_id: str
    standard_profile_crc: str
    extended_profile_crc: str
    repetitions: int
    test_ids: tuple[str, ...]
    domain_ids: tuple[str, ...]
    test_domains: tuple[str, ...]
    reference_times_us: tuple[int, ...]
    expected_test_crcs: tuple[str, ...]
    expected_work_crc: str
    max_score: int
    supported_hardware_crcs: frozenset[str]
    diagnostics: tuple[SystemBenchmarkDiagnosticContract, ...]
    geomean: Callable[[Sequence[int]], int]
    geomean_unit_vectors: tuple[tuple[tuple[int, ...], int], ...]
    baseline_delta: Callable[[int, int], int]
    aggregate_work_crc: Callable[[Sequence[str | None]], str | None]

    @property
    def allowed_extended_mask(self) -> int:
        mask = 0
        for diagnostic in self.diagnostics:
            mask |= diagnostic.mask_bit
        return mask

    def permission_mask(self, permission: str) -> int:
        mask = 0
        for diagnostic in self.diagnostics:
            if diagnostic.permission == permission:
                mask |= diagnostic.mask_bit
        return mask


@dataclass(frozen=True)
class SystemBenchmarkCalibrationContract:
    """Generated metadata for explicit non-official PRECALIBRATION runs."""

    standard_profile_id: str
    extended_profile_id: str
    standard_profile_crc: str
    extended_profile_crc: str
    repetitions: int
    test_ids: tuple[str, ...]
    domain_ids: tuple[str, ...]
    diagnostics: tuple[SystemBenchmarkDiagnosticContract, ...]
    aggregate_work_crc: Callable[[Sequence[str | None]], str | None]

    @property
    def allowed_extended_mask(self) -> int:
        mask = 0
        for diagnostic in self.diagnostics:
            mask |= diagnostic.mask_bit
        return mask

    def permission_mask(self, permission: str) -> int:
        mask = 0
        for diagnostic in self.diagnostics:
            if diagnostic.permission == permission:
                mask |= diagnostic.mask_bit
        return mask


@dataclass(frozen=True)
class SystemBenchmarkRequest:
    profile: str
    extended_mask: int = 0
    allow_network: bool = False

    @property
    def canonical_mask(self) -> str:
        return f"{self.extended_mask:08X}"


@dataclass(frozen=True)
class SystemBenchmarkFailure:
    test_id: str
    expected_crc: str
    actual_crc: str

    def wire_value(self) -> str:
        return f"{self.test_id}:{self.expected_crc}:{self.actual_crc}"


@dataclass(frozen=True)
class SystemBenchmarkDiagnosticResult:
    identifier: str
    status: str
    byte_count: int
    duration_us: int


@dataclass(frozen=True)
class SystemBenchmarkResult:
    sequence: int
    run_status: str
    official: bool
    safe: bool
    profile: str
    profile_id: str
    extended_profile_id: str | None
    build_id: str
    firmware: str
    profile_crc: str
    extended_profile_crc: str | None
    hardware_crc: str
    golden: bool | None
    work_crc: str | None
    actual_crcs: tuple[str | None, ...]
    failure: SystemBenchmarkFailure | None
    repetitions: tuple[int, ...]
    medians_us: tuple[int | None, ...]
    subtest_scores: tuple[int | None, ...]
    domain_scores: tuple[int | None, ...]
    global_score: int | None
    baseline_status: str
    baseline_global_score: int | None
    baseline_delta: int | None
    extended_mask: int
    diagnostics: tuple[SystemBenchmarkDiagnosticResult, ...]
    total_us: int
    test_ids: tuple[str, ...]
    domain_ids: tuple[str, ...]

    @property
    def passed(self) -> bool:
        return self.run_status == "PASS" and self.official and self.safe

    @property
    def official_passed(self) -> bool:
        return self.official and self.safe

    @property
    def calibration_passed(self) -> bool:
        return (
            self.run_status == "CALIBRATION"
            and not self.official
            and self.safe
            and all(
                diagnostic.status not in ("DIAG_FAIL", "UNSAFE")
                for diagnostic in self.diagnostics
            )
        )


class HarnessPort:
    def __init__(self, path: str, timeout: float, show_logs: bool = False) -> None:
        self.path = path
        self.timeout = timeout
        self.show_logs = show_logs
        self.fd: int | None = None
        self.original_attributes = None
        self.receive_buffer = bytearray()
        self.sequence = secrets.randbits(32) or 1

    def __enter__(self) -> "HarnessPort":
        try:
            self.fd = os.open(self.path, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
        except PermissionError as error:
            raise HarnessError(
                f"permission denied opening {self.path}; restore the temporary device ACL"
            ) from error
        except OSError as error:
            raise HarnessError(f"cannot open {self.path}: {error.strerror}") from error

        try:
            fcntl.ioctl(self.fd, getattr(termios, "TIOCEXCL", 0x540C))
            self.original_attributes = termios.tcgetattr(self.fd)
            attributes = termios.tcgetattr(self.fd)
            attributes[0] = 0
            attributes[1] = 0
            attributes[2] = termios.CLOCAL | termios.CREAD | termios.CS8
            attributes[3] = 0
            attributes[4] = _baud_constant()
            attributes[5] = _baud_constant()
            attributes[6][termios.VMIN] = 0
            attributes[6][termios.VTIME] = 0
            termios.tcsetattr(self.fd, termios.TCSANOW, attributes)
            termios.tcflush(self.fd, termios.TCIFLUSH)
        except Exception:
            os.close(self.fd)
            self.fd = None
            raise
        return self

    def __exit__(self, exc_type, exc_value, traceback) -> None:
        if self.fd is None:
            return
        if self.original_attributes is not None:
            try:
                termios.tcsetattr(self.fd, termios.TCSANOW, self.original_attributes)
            except termios.error:
                pass
        os.close(self.fd)
        self.fd = None

    def command(self, *fields: str) -> tuple[int, list[str]]:
        sequence = self._next_sequence()
        for field in fields:
            if "," in field or "\r" in field or "\n" in field:
                raise HarnessError("invalid protocol field")
        line = ",".join((PROTOCOL, str(sequence), *fields)) + "\r\n"
        self._write_all(line.encode("ascii"))
        return sequence, self._wait_for_sequence(sequence)

    def benchmark(self) -> BenchmarkResult:
        sequence = self._next_sequence()
        self._write_all(f"{PROTOCOL},{sequence},BENCH_START\r\n".encode("ascii"))
        response = self._wait_for_sequence(
            sequence, timeout=max(self.timeout, BENCHMARK_TIMEOUT)
        )
        return parse_benchmark_response(response)

    def game_fps(self) -> GameFpsResult:
        sequence = self._next_sequence()
        self._write_all(
            f"{PROTOCOL},{sequence},GAME_FPS_START\r\n".encode("ascii")
        )
        response = self._wait_for_sequence(
            sequence, timeout=max(self.timeout, BENCHMARK_TIMEOUT)
        )
        return parse_game_fps_response(response)

    def system_benchmark(
        self,
        request: SystemBenchmarkRequest,
        contract: (
            SystemBenchmarkContract | SystemBenchmarkCalibrationContract | None
        ) = None,
    ) -> SystemBenchmarkResult:
        if contract is None:
            contract = load_system_benchmark_contract()
        validate_system_benchmark_request(request, contract)

        sequence = self._next_sequence()
        if request.profile == "STANDARD":
            command = f"{PROTOCOL},{sequence},SYSTEM_BENCH_START,STANDARD\r\n"
            minimum_timeout = SYSTEM_BENCHMARK_STANDARD_TIMEOUT
        else:
            command = (
                f"{PROTOCOL},{sequence},SYSTEM_BENCH_START,EXTENDED,"
                f"{request.canonical_mask}\r\n"
            )
            minimum_timeout = SYSTEM_BENCHMARK_EXTENDED_TIMEOUT

        # This is deliberately the only write. A same-sequence ACK is returned
        # by _wait_for_sequence and rejected as a malformed final response.
        self._write_all(command.encode("ascii"))
        response = self._wait_for_sequence(
            sequence, timeout=max(self.timeout, minimum_timeout)
        )
        if isinstance(contract, SystemBenchmarkCalibrationContract):
            return parse_system_benchmark_calibration_response(
                response,
                contract,
                request=request,
                expected_sequence=sequence,
            )
        return parse_system_benchmark_response(
            response,
            contract,
            request=request,
            expected_sequence=sequence,
        )

    def capture_frame(self) -> tuple[int, int, bytes]:
        sequence = self._next_sequence()
        self._write_all(f"{PROTOCOL},{sequence},FB_GET,AUTO\r\n".encode("ascii"))

        begin = self._wait_for_sequence(sequence, expected="FB_BEGIN", timeout=self.timeout)
        if len(begin) != 8:
            raise HarnessError("malformed FB_BEGIN response")
        frame_number = _decimal(begin[3], "frame number")
        width = _decimal(begin[4], "frame width")
        height = _decimal(begin[5], "frame height")
        if begin[6] != "RGB565BE":
            raise HarnessError(f"unsupported framebuffer format: {begin[6]}")
        tile_count = _decimal(begin[7], "tile count")
        if not width or not height or width > 1024 or height > 1024:
            raise HarnessError(f"invalid framebuffer dimensions: {width}x{height}")
        if not tile_count or tile_count > 4096:
            raise HarnessError(f"invalid tile count: {tile_count}")

        frame = bytearray(width * height * 2)
        seen: set[int] = set()
        deadline = time.monotonic() + self.timeout
        while len(seen) < tile_count:
            fields = self._next_protocol_fields(deadline)
            response_sequence = _sequence_of(fields)
            if response_sequence == 0 and len(fields) >= 4 and fields[2] == "ERR":
                raise HarnessError("global protocol error: " + ",".join(fields[3:]))
            if response_sequence != sequence:
                continue
            if len(fields) >= 4 and fields[2] == "ERR":
                raise HarnessError(",".join(fields[3:]))
            if len(fields) != 11 or fields[2] != "FB_TILE":
                continue

            tile_frame = _decimal(fields[3], "tile frame number")
            index = _decimal(fields[4], "tile index")
            x = _decimal(fields[5], "tile x")
            y = _decimal(fields[6], "tile y")
            tile_width = _decimal(fields[7], "tile width")
            tile_height = _decimal(fields[8], "tile height")
            if tile_frame != frame_number:
                raise HarnessError("tile belongs to a different frame")
            if index >= tile_count or index in seen:
                raise HarnessError(f"invalid or duplicate tile index: {index}")
            if not tile_width or not tile_height or x + tile_width > width or y + tile_height > height:
                raise HarnessError(f"tile {index} is outside the framebuffer")

            try:
                data = base64.b64decode(fields[9], validate=True)
            except binascii.Error as error:
                raise HarnessError(f"invalid base64 in tile {index}") from error
            expected_bytes = tile_width * tile_height * 2
            if len(data) != expected_bytes:
                raise HarnessError(
                    f"tile {index} has {len(data)} bytes, expected {expected_bytes}"
                )
            expected_crc = _hexadecimal(fields[10], "tile CRC")
            actual_crc = zlib.crc32(data) & 0xFFFFFFFF
            if actual_crc != expected_crc:
                raise HarnessError(
                    f"tile {index} CRC mismatch: {actual_crc:08X} != {expected_crc:08X}"
                )

            row_bytes = tile_width * 2
            for row in range(tile_height):
                source = row * row_bytes
                destination = ((y + row) * width + x) * 2
                frame[destination:destination + row_bytes] = data[source:source + row_bytes]
            seen.add(index)
            deadline = time.monotonic() + self.timeout

        end = self._wait_for_sequence(sequence, expected="FB_END", deadline=deadline)
        if len(end) != 5 or _decimal(end[3], "end frame number") != frame_number:
            raise HarnessError("malformed FB_END response")
        expected_frame_crc = _hexadecimal(end[4], "frame CRC")
        actual_frame_crc = zlib.crc32(frame) & 0xFFFFFFFF
        if actual_frame_crc != expected_frame_crc:
            raise HarnessError(
                f"frame CRC mismatch: {actual_frame_crc:08X} != {expected_frame_crc:08X}"
            )
        return width, height, bytes(frame)

    def _next_sequence(self) -> int:
        self.sequence = (self.sequence + 1) & 0xFFFFFFFF
        if not self.sequence:
            self.sequence = 1
        return self.sequence

    def _wait_for_sequence(
        self,
        sequence: int,
        expected: str | None = None,
        timeout: float | None = None,
        deadline: float | None = None,
    ) -> list[str]:
        if deadline is None:
            deadline = time.monotonic() + (self.timeout if timeout is None else timeout)
        while True:
            fields = self._next_protocol_fields(deadline)
            response_sequence = _sequence_of(fields)
            if response_sequence == 0 and len(fields) >= 4 and fields[2] == "ERR":
                raise HarnessError("global protocol error: " + ",".join(fields[3:]))
            if response_sequence != sequence:
                continue
            if len(fields) >= 4 and fields[2] == "ERR":
                raise HarnessError(",".join(fields[3:]))
            if expected is None or (len(fields) >= 3 and fields[2] == expected):
                return fields

    def _next_protocol_fields(self, deadline: float) -> list[str]:
        marker = PROTOCOL + ","
        while True:
            line = self._read_line(deadline)
            anchor = line.find(marker)
            if anchor >= 0:
                return line[anchor:].split(",")
            if self.show_logs:
                print(line, file=sys.stderr)

    def _read_line(self, deadline: float) -> str:
        assert self.fd is not None
        while True:
            newline = self.receive_buffer.find(b"\n")
            if newline >= 0:
                raw = bytes(self.receive_buffer[:newline]).rstrip(b"\r")
                del self.receive_buffer[:newline + 1]
                return raw.decode("utf-8", errors="replace")

            remaining = deadline - time.monotonic()
            if remaining <= 0:
                raise HarnessError("timed out waiting for the WiPhone")
            readable, _, _ = select.select([self.fd], [], [], remaining)
            if not readable:
                raise HarnessError("timed out waiting for the WiPhone")
            try:
                chunk = os.read(self.fd, 4096)
            except BlockingIOError:
                continue
            if not chunk:
                raise HarnessError("serial device disconnected")
            self.receive_buffer.extend(chunk)
            if len(self.receive_buffer) > 16_384 and b"\n" not in self.receive_buffer:
                self.receive_buffer.clear()

    def _write_all(self, data: bytes) -> None:
        assert self.fd is not None
        offset = 0
        deadline = time.monotonic() + self.timeout
        while offset < len(data):
            try:
                written = os.write(self.fd, data[offset:])
            except BlockingIOError:
                remaining = deadline - time.monotonic()
                if remaining <= 0:
                    raise HarnessError("timed out writing to the WiPhone")
                _, writable, _ = select.select([], [self.fd], [], remaining)
                if not writable:
                    raise HarnessError("timed out writing to the WiPhone")
                continue
            offset += written


def _baud_constant() -> int:
    baud = getattr(termios, "B500000", None)
    if baud is None:
        raise HarnessError("this system's termios does not support 500000 baud")
    return baud


def _sequence_of(fields: list[str]) -> int | None:
    if len(fields) < 3 or fields[0] != PROTOCOL:
        return None
    text = fields[1]
    if not text or any(character < "0" or character > "9" for character in text):
        return None
    result = int(text, 10)
    if result > 0xFFFFFFFF:
        return None
    return result


def _decimal(value: str, label: str) -> int:
    if not value or any(character < "0" or character > "9" for character in value):
        raise HarnessError(f"invalid {label}: {value!r}")
    return int(value, 10)


def _signed_decimal(value: str, label: str) -> int:
    digits = value[1:] if value.startswith("-") else value
    if not digits or any(character < "0" or character > "9" for character in digits):
        raise HarnessError(f"invalid {label}: {value!r}")
    return int(value, 10)


def _hexadecimal(value: str, label: str) -> int:
    if not value or len(value) > 8 or any(
        character not in "0123456789abcdefABCDEF" for character in value
    ):
        raise HarnessError(f"invalid {label}: {value!r}")
    return int(value, 16)


def _bounded_uint(value: str, label: str, maximum: int) -> int:
    result = _decimal(value, label)
    if result > maximum:
        raise HarnessError(f"{label} exceeds its unsigned integer range: {value!r}")
    return result


def _bounded_int(value: str, label: str, minimum: int, maximum: int) -> int:
    result = _signed_decimal(value, label)
    if result < minimum or result > maximum:
        raise HarnessError(f"{label} exceeds its signed integer range: {value!r}")
    return result


def _benchmark_crc(value: str, label: str) -> str:
    if len(value) != 8 or any(
        character not in "0123456789abcdefABCDEF" for character in value
    ):
        raise HarnessError(f"invalid {label}: {value!r}")
    return value.upper()


def _protocol_atom(value: str, label: str) -> str:
    if not value or any(
        ord(character) < 0x21 or ord(character) > 0x7E or character in ",="
        for character in value
    ):
        raise HarnessError(f"invalid {label}: {value!r}")
    return value


def _validate_timing_summary(
    label: str, count: int, total: int, minimum: int, maximum: int
) -> None:
    if not count:
        if total or minimum or maximum:
            raise HarnessError(f"{label} timing values must be zero when count is zero")
        return
    if minimum > maximum or total < minimum * count or total > maximum * count:
        raise HarnessError(f"inconsistent {label} timing summary")


def _validate_late_summary(count: int, total: int, maximum: int) -> None:
    if not count:
        if total or maximum:
            raise HarnessError("late timing values must be zero when count is zero")
        return
    if not maximum or maximum > total or total > maximum * count:
        raise HarnessError("inconsistent late timing summary")


_SYSTEM_BENCHMARK_ID = re.compile(r"[A-Z][A-Z0-9_]{0,31}\Z")
_SYSTEM_BENCHMARK_BUILD_ID = re.compile(r"B1-[0-9A-F]{16}\Z")
_SYSTEM_BENCHMARK_CRC = re.compile(r"[0-9A-F]{8}\Z")
_SYSTEM_BENCHMARK_MASK = re.compile(r"[0-9A-F]{8}\Z")
_SYSTEM_BENCHMARK_STATUSES = {
    "PASS", "CALIBRATION", "INVALID", "BLOCKED", "FAIL", "UNSAFE",
    "CANCELLED", "SKIP", "DIAG_FAIL"
}
_SYSTEM_BENCHMARK_DIAGNOSTIC_WIRE_STATUSES = {
    "P": "PASS",
    "S": "SKIP",
    "F": "DIAG_FAIL",
    "U": "UNSAFE",
}
_SYSTEM_BENCHMARK_PERMISSIONS = {"always", "spiffs", "sd", "dma", "network"}


def _system_benchmark_identifier(value: str, label: str) -> str:
    if not isinstance(value, str) or not _SYSTEM_BENCHMARK_ID.fullmatch(value):
        raise HarnessError(f"invalid {label}: {value!r}")
    return value


def _system_benchmark_crc(value: str, label: str) -> str:
    if not isinstance(value, str) or not _SYSTEM_BENCHMARK_CRC.fullmatch(value):
        raise HarnessError(f"invalid {label}: {value!r}")
    return value


def _canonical_uint(value: str, label: str, maximum: int) -> int:
    result = _bounded_uint(value, label, maximum)
    if value != str(result):
        raise HarnessError(f"non-canonical {label}: {value!r}")
    return result


def _canonical_int(value: str, label: str, minimum: int, maximum: int) -> int:
    result = _bounded_int(value, label, minimum, maximum)
    if value != str(result):
        raise HarnessError(f"non-canonical {label}: {value!r}")
    return result


def _system_benchmark_bit(value: str, label: str) -> bool:
    if value not in ("0", "1"):
        raise HarnessError(f"invalid {label}: {value!r}")
    return value == "1"


def _system_benchmark_optional_bit(value: str, label: str) -> bool | None:
    if value == "-":
        return None
    return _system_benchmark_bit(value, label)


def _system_benchmark_optional_crc(value: str, label: str) -> str | None:
    if value == "-":
        return None
    return _system_benchmark_crc(value, label)


def _system_benchmark_optional_uint(
    value: str, label: str, maximum: int
) -> int | None:
    if value == "-":
        return None
    return _canonical_uint(value, label, maximum)


def _system_benchmark_optional_int(
    value: str, label: str, minimum: int, maximum: int
) -> int | None:
    if value == "-":
        return None
    return _canonical_int(value, label, minimum, maximum)


def _system_benchmark_list(
    value: str,
    count: int,
    label: str,
    maximum: int,
    allow_missing: bool,
) -> tuple[int | None, ...]:
    parts = value.split(";")
    if len(parts) != count or any(not part for part in parts):
        raise HarnessError(
            f"malformed {label} list: {len(parts)} entries, expected {count}"
        )
    result: list[int | None] = []
    for index, part in enumerate(parts):
        if part == "-":
            if not allow_missing:
                raise HarnessError(f"missing {label} value at index {index}")
            result.append(None)
        else:
            result.append(_canonical_uint(part, f"{label}[{index}]", maximum))
    return tuple(result)


def _system_benchmark_crc_list(
    value: str, count: int, label: str
) -> tuple[str | None, ...]:
    parts = value.split(";")
    if len(parts) != count or any(not part for part in parts):
        raise HarnessError(
            f"malformed {label} list: {len(parts)} entries, expected {count}"
        )
    return tuple(
        None if part == "-" else _system_benchmark_crc(part, f"{label}[{index}]")
        for index, part in enumerate(parts)
    )


def _system_benchmark_report_values(fields: list[str]) -> dict[str, str]:
    try:
        report_size = len(",".join(fields).encode("ascii"))
    except UnicodeEncodeError as error:
        raise HarnessError("System Benchmark response is not ASCII") from error
    if report_size > SYSTEM_BENCHMARK_MAX_REPORT_BYTES:
        raise HarnessError(
            f"System Benchmark response is {report_size} bytes; maximum is "
            f"{SYSTEM_BENCHMARK_MAX_REPORT_BYTES}"
        )
    if len(fields) < 4 or fields[0] != PROTOCOL or fields[2:4] != [
        "SYSTEM_BENCH", "V1"
    ]:
        raise HarnessError("malformed System Benchmark response header")

    keys: list[str] = []
    values: dict[str, str] = {}
    for field in fields[4:]:
        if field.count("=") != 1:
            raise HarnessError(f"malformed System Benchmark key=value field: {field!r}")
        key, value = field.split("=", 1)
        if not key or not value:
            raise HarnessError(f"malformed System Benchmark key=value field: {field!r}")
        if key in values:
            raise HarnessError(f"duplicate System Benchmark key: {key}")
        if key not in SYSTEM_BENCHMARK_KEYS:
            raise HarnessError(f"unknown System Benchmark key: {key}")
        keys.append(key)
        values[key] = value

    missing = [key for key in SYSTEM_BENCHMARK_KEYS if key not in values]
    if missing:
        raise HarnessError("missing System Benchmark keys: " + ",".join(missing))
    if tuple(keys) != SYSTEM_BENCHMARK_KEYS:
        raise HarnessError("System Benchmark keys are out of order")
    return values


def validate_system_benchmark_contract(contract: SystemBenchmarkContract) -> None:
    _system_benchmark_identifier(contract.standard_profile_id, "Standard profile ID")
    _system_benchmark_identifier(contract.extended_profile_id, "Extended profile ID")
    _system_benchmark_crc(contract.standard_profile_crc, "Standard profile CRC")
    _system_benchmark_crc(contract.extended_profile_crc, "Extended profile CRC")
    _system_benchmark_crc(contract.expected_work_crc, "expected work CRC")
    if (
        not isinstance(contract.max_score, int)
        or isinstance(contract.max_score, bool)
        or contract.max_score <= 0
        or contract.max_score > UINT32_MAX
    ):
        raise HarnessError("generated maximum score is out of range")
    if not isinstance(contract.repetitions, int) or isinstance(contract.repetitions, bool):
        raise HarnessError("invalid generated repetition count")
    if contract.repetitions <= 0 or contract.repetitions > UINT32_MAX:
        raise HarnessError("generated repetition count is out of range")

    test_count = len(contract.test_ids)
    if not test_count or len(set(contract.test_ids)) != test_count:
        raise HarnessError("generated test IDs must be non-empty and unique")
    if not contract.domain_ids or len(set(contract.domain_ids)) != len(contract.domain_ids):
        raise HarnessError("generated domain IDs must be non-empty and unique")
    for identifier in (*contract.test_ids, *contract.domain_ids):
        _system_benchmark_identifier(identifier, "generated identifier")
    if not (
        len(contract.test_domains)
        == len(contract.reference_times_us)
        == len(contract.expected_test_crcs)
        == test_count
    ):
        raise HarnessError("generated per-test profile arrays have different lengths")
    if any(domain not in contract.domain_ids for domain in contract.test_domains):
        raise HarnessError("generated test references an unknown domain")
    if any(domain not in contract.test_domains for domain in contract.domain_ids):
        raise HarnessError("generated domain contains no tests")
    for reference in contract.reference_times_us:
        if (
            not isinstance(reference, int)
            or isinstance(reference, bool)
            or reference <= 0
            or reference > UINT64_MAX
        ):
            raise HarnessError("generated reference time is out of range")
    for crc in contract.expected_test_crcs:
        _system_benchmark_crc(crc, "expected test CRC")
    if not contract.supported_hardware_crcs:
        raise HarnessError("generated profile has no compatible hardware CRC")
    for crc in contract.supported_hardware_crcs:
        _system_benchmark_crc(crc, "compatible hardware CRC")

    identifiers: set[str] = set()
    used_bits = 0
    for diagnostic in contract.diagnostics:
        _system_benchmark_identifier(diagnostic.identifier, "diagnostic ID")
        if diagnostic.identifier in identifiers:
            raise HarnessError("generated diagnostic IDs are not unique")
        identifiers.add(diagnostic.identifier)
        bit = diagnostic.mask_bit
        if not isinstance(bit, int) or isinstance(bit, bool) or bit < 0 or bit > UINT32_MAX:
            raise HarnessError("generated diagnostic mask bit is out of range")
        if bit and bit & (bit - 1):
            raise HarnessError("generated diagnostic mask bit is not a single bit")
        if bit & used_bits:
            raise HarnessError("generated diagnostic mask bits overlap")
        used_bits |= bit
        if diagnostic.permission not in _SYSTEM_BENCHMARK_PERMISSIONS:
            raise HarnessError("generated diagnostic has an unknown permission class")
        if not isinstance(diagnostic.reports_bytes, bool):
            raise HarnessError("generated diagnostic reports_bytes flag is not boolean")
        if (bit == 0) != (diagnostic.permission == "always"):
            raise HarnessError("generated diagnostic permission does not match its mask bit")
    if (
        not callable(contract.geomean)
        or not callable(contract.baseline_delta)
        or not callable(contract.aggregate_work_crc)
    ):
        raise HarnessError("generated profile scoring/CRC helpers are not callable")
    if not contract.geomean_unit_vectors:
        raise HarnessError("generated profile has no geomean unit vectors")
    for values, expected in contract.geomean_unit_vectors:
        if (
            not values
            or len(values) > max(len(contract.test_ids), len(contract.domain_ids))
            or any(
                not isinstance(value, int)
                or isinstance(value, bool)
                or value <= 0
                or value > contract.max_score
                for value in values
            )
            or not isinstance(expected, int)
            or isinstance(expected, bool)
            or expected <= 0
            or expected > contract.max_score
        ):
            raise HarnessError("generated geomean unit vector is out of range")
        try:
            actual = contract.geomean(values)
        except Exception as error:
            raise HarnessError(f"generated geomean unit vector failed: {error}") from error
        if actual != expected:
            raise HarnessError("generated geomean helper fails its unit vectors")
    try:
        expected_aggregate = contract.aggregate_work_crc(contract.expected_test_crcs)
    except Exception as error:
        raise HarnessError(f"generated aggregate work CRC failed: {error}") from error
    if expected_aggregate != contract.expected_work_crc:
        raise HarnessError("generated expected work CRC is inconsistent")


def validate_system_benchmark_calibration_contract(
    contract: SystemBenchmarkCalibrationContract,
) -> None:
    _system_benchmark_identifier(contract.standard_profile_id, "Standard profile ID")
    _system_benchmark_identifier(contract.extended_profile_id, "Extended profile ID")
    _system_benchmark_crc(contract.standard_profile_crc, "Standard profile CRC")
    _system_benchmark_crc(contract.extended_profile_crc, "Extended profile CRC")
    if (
        not isinstance(contract.repetitions, int)
        or isinstance(contract.repetitions, bool)
        or contract.repetitions <= 0
        or contract.repetitions > UINT32_MAX
    ):
        raise HarnessError("generated repetition count is out of range")
    if not contract.test_ids or len(set(contract.test_ids)) != len(contract.test_ids):
        raise HarnessError("generated test IDs must be non-empty and unique")
    if not contract.domain_ids or len(set(contract.domain_ids)) != len(contract.domain_ids):
        raise HarnessError("generated domain IDs must be non-empty and unique")
    for identifier in (*contract.test_ids, *contract.domain_ids):
        _system_benchmark_identifier(identifier, "generated identifier")
    identifiers: set[str] = set()
    used_bits = 0
    for diagnostic in contract.diagnostics:
        _system_benchmark_identifier(diagnostic.identifier, "diagnostic ID")
        if diagnostic.identifier in identifiers:
            raise HarnessError("generated diagnostic IDs are not unique")
        identifiers.add(diagnostic.identifier)
        bit = diagnostic.mask_bit
        if (
            not isinstance(bit, int)
            or isinstance(bit, bool)
            or bit < 0
            or bit > UINT32_MAX
            or (bit and bit & (bit - 1))
            or bit & used_bits
        ):
            raise HarnessError("generated diagnostic mask contract is invalid")
        used_bits |= bit
        if diagnostic.permission not in _SYSTEM_BENCHMARK_PERMISSIONS:
            raise HarnessError("generated diagnostic has an unknown permission class")
        if not isinstance(diagnostic.reports_bytes, bool):
            raise HarnessError("generated diagnostic reports_bytes flag is not boolean")
        if (bit == 0) != (diagnostic.permission == "always"):
            raise HarnessError("generated diagnostic permission does not match its mask bit")
    if not callable(contract.aggregate_work_crc):
        raise HarnessError("generated aggregate work CRC helper is not callable")


def _contract_mapping_value(data: Mapping[str, Any], key: str) -> Any:
    try:
        return data[key]
    except KeyError as error:
        raise HarnessError(f"generated profile mirror is missing {key!r}") from error


def _contract_from_mapping(
    data: Mapping[str, Any], module: Any
) -> SystemBenchmarkContract:
    diagnostics_value = _contract_mapping_value(data, "diagnostics")
    diagnostics: list[SystemBenchmarkDiagnosticContract] = []
    try:
        for item in diagnostics_value:
            if isinstance(item, SystemBenchmarkDiagnosticContract):
                diagnostics.append(item)
            else:
                diagnostics.append(
                    SystemBenchmarkDiagnosticContract(
                        identifier=item["identifier"],
                        mask_bit=item["mask_bit"],
                        permission=item["permission"],
                        reports_bytes=item.get("reports_bytes", False),
                    )
                )
        geomean_vectors: list[tuple[tuple[int, ...], int]] = []
        for item in _contract_mapping_value(data, "geomean_unit_vectors"):
            if isinstance(item, Mapping):
                geomean_vectors.append((tuple(item["values"]), item["expected"]))
            else:
                vector_values, expected = item
                geomean_vectors.append((tuple(vector_values), expected))
        geomean = data.get("geomean", getattr(module, "fixed_geomean", None))
        baseline_delta = data.get(
            "baseline_delta", getattr(module, "baseline_delta", None)
        )
        aggregate_work_crc = data.get(
            "aggregate_work_crc", getattr(module, "aggregate_work_crc", None)
        )
        contract = SystemBenchmarkContract(
            standard_profile_id=_contract_mapping_value(data, "standard_profile_id"),
            extended_profile_id=_contract_mapping_value(data, "extended_profile_id"),
            standard_profile_crc=_contract_mapping_value(data, "standard_profile_crc"),
            extended_profile_crc=_contract_mapping_value(data, "extended_profile_crc"),
            repetitions=_contract_mapping_value(data, "repetitions"),
            test_ids=tuple(_contract_mapping_value(data, "test_ids")),
            domain_ids=tuple(_contract_mapping_value(data, "domain_ids")),
            test_domains=tuple(_contract_mapping_value(data, "test_domains")),
            reference_times_us=tuple(
                _contract_mapping_value(data, "reference_times_us")
            ),
            expected_test_crcs=tuple(
                _contract_mapping_value(data, "expected_test_crcs")
            ),
            expected_work_crc=_contract_mapping_value(data, "expected_work_crc"),
            max_score=_contract_mapping_value(data, "max_score"),
            supported_hardware_crcs=frozenset(
                _contract_mapping_value(data, "supported_hardware_crcs")
            ),
            diagnostics=tuple(diagnostics),
            geomean=geomean,
            geomean_unit_vectors=tuple(geomean_vectors),
            baseline_delta=baseline_delta,
            aggregate_work_crc=aggregate_work_crc,
        )
    except (KeyError, TypeError, ValueError) as error:
        raise HarnessError(f"malformed generated profile mirror: {error}") from error
    validate_system_benchmark_contract(contract)
    return contract


def _calibration_contract_from_mapping(
    data: Mapping[str, Any], module: Any
) -> SystemBenchmarkCalibrationContract:
    diagnostics: list[SystemBenchmarkDiagnosticContract] = []
    try:
        for item in _contract_mapping_value(data, "diagnostics"):
            if isinstance(item, SystemBenchmarkDiagnosticContract):
                diagnostics.append(item)
            else:
                diagnostics.append(
                    SystemBenchmarkDiagnosticContract(
                        identifier=item["identifier"],
                        mask_bit=item["mask_bit"],
                        permission=item["permission"],
                        reports_bytes=item.get("reports_bytes", False),
                    )
                )
        aggregate_work_crc = data.get(
            "aggregate_work_crc", getattr(module, "aggregate_work_crc", None)
        )
        contract = SystemBenchmarkCalibrationContract(
            standard_profile_id=_contract_mapping_value(data, "standard_profile_id"),
            extended_profile_id=_contract_mapping_value(data, "extended_profile_id"),
            standard_profile_crc=_contract_mapping_value(data, "standard_profile_crc"),
            extended_profile_crc=_contract_mapping_value(data, "extended_profile_crc"),
            repetitions=_contract_mapping_value(data, "repetitions"),
            test_ids=tuple(_contract_mapping_value(data, "test_ids")),
            domain_ids=tuple(_contract_mapping_value(data, "domain_ids")),
            diagnostics=tuple(diagnostics),
            aggregate_work_crc=aggregate_work_crc,
        )
    except (KeyError, TypeError, ValueError) as error:
        raise HarnessError(f"malformed generated calibration contract: {error}") from error
    validate_system_benchmark_calibration_contract(contract)
    return contract


def _load_system_benchmark_profile_module() -> Any:
    profile_root = Path(__file__).resolve().parents[1] / "system_benchmark"
    candidates = (
        profile_root / "profile_v1_generated.py",
        profile_root / "system_benchmark_profile_v1.py",
        profile_root / "generated_profile_v1.py",
        profile_root / "generated" / "profile_v1.py",
    )
    path = next((candidate for candidate in candidates if candidate.is_file()), None)
    if path is None:
        raise HarnessError(
            "generated System Benchmark profile mirror was not found under "
            "tools/system_benchmark"
        )
    spec = importlib.util.spec_from_file_location("_wiphone_system_benchmark_profile", path)
    if spec is None or spec.loader is None:
        raise HarnessError(f"cannot load generated profile mirror: {path}")
    module = importlib.util.module_from_spec(spec)
    try:
        spec.loader.exec_module(module)
    except Exception as error:
        raise HarnessError(f"cannot import generated profile mirror: {error}") from error
    return module


def load_system_benchmark_contract() -> SystemBenchmarkContract:
    """Load the frozen generated host contract."""
    module = _load_system_benchmark_profile_module()
    data = getattr(module, "SYSTEM_BENCHMARK_HOST_CONTRACT", None)
    if not isinstance(data, Mapping):
        profile = getattr(module, "PROFILE", None)
        if isinstance(profile, Mapping):
            freeze_state = profile.get("standard", {}).get("freeze_state", "UNKNOWN")
            raise HarnessError(
                "generated profile mirror does not export the frozen "
                "SYSTEM_BENCHMARK_HOST_CONTRACT "
                f"(freeze_state={freeze_state})"
            )
        raise HarnessError(
            "generated profile mirror must export SYSTEM_BENCHMARK_HOST_CONTRACT"
        )
    return _contract_from_mapping(data, module)


def load_system_benchmark_calibration_contract() -> SystemBenchmarkCalibrationContract:
    """Load explicit non-official PRECALIBRATION metadata."""
    module = _load_system_benchmark_profile_module()
    data = getattr(module, "SYSTEM_BENCHMARK_CALIBRATION_CONTRACT", None)
    if not isinstance(data, Mapping):
        profile = getattr(module, "PROFILE", None)
        freeze_state = (
            profile.get("standard", {}).get("freeze_state", "UNKNOWN")
            if isinstance(profile, Mapping) else "UNKNOWN"
        )
        raise HarnessError(
            "generated profile mirror does not export the PRECALIBRATION "
            "SYSTEM_BENCHMARK_CALIBRATION_CONTRACT "
            f"(freeze_state={freeze_state})"
        )
    return _calibration_contract_from_mapping(data, module)


def validate_system_benchmark_request(
    request: SystemBenchmarkRequest,
    contract: SystemBenchmarkContract | SystemBenchmarkCalibrationContract,
) -> None:
    if isinstance(contract, SystemBenchmarkCalibrationContract):
        validate_system_benchmark_calibration_contract(contract)
    else:
        validate_system_benchmark_contract(contract)
    if request.profile not in ("STANDARD", "EXTENDED"):
        raise HarnessError(f"invalid System Benchmark profile: {request.profile!r}")
    if (
        not isinstance(request.extended_mask, int)
        or isinstance(request.extended_mask, bool)
        or request.extended_mask < 0
        or request.extended_mask > UINT32_MAX
    ):
        raise HarnessError("System Benchmark Extended mask is out of range")
    if not isinstance(request.allow_network, bool):
        raise HarnessError("invalid System Benchmark network authorization")
    network_mask = contract.permission_mask("network")
    if request.profile == "STANDARD":
        if request.extended_mask or request.allow_network:
            raise HarnessError("Extended permissions cannot be used with Standard")
        return
    unknown = request.extended_mask & ~contract.allowed_extended_mask
    if unknown:
        raise HarnessError(f"unknown Extended mask bits: {unknown:08X}")
    if request.extended_mask & network_mask and not request.allow_network:
        raise HarnessError("network diagnostic is not authorized by --allow-network")
    if request.allow_network and not request.extended_mask & network_mask:
        raise HarnessError("--allow-network did not select a generated network diagnostic")


def build_system_benchmark_request(
    profile: str,
    contract: SystemBenchmarkContract | SystemBenchmarkCalibrationContract,
    storage: Sequence[str] = (),
    allow_dma: bool = False,
    allow_network: bool = False,
) -> SystemBenchmarkRequest:
    normalized = profile.upper()
    storage_permissions = tuple(storage)
    if normalized == "STANDARD" and (storage_permissions or allow_dma or allow_network):
        raise HarnessError("Extended permissions cannot be used with Standard")

    mask = 0
    if normalized == "EXTENDED":
        for permission in storage_permissions:
            if permission not in ("spiffs", "sd"):
                raise HarnessError(f"unknown storage permission: {permission!r}")
            bit = contract.permission_mask(permission)
            if not bit:
                raise HarnessError(
                    f"generated Extended profile has no {permission} diagnostic"
                )
            mask |= bit
        if allow_dma:
            bit = contract.permission_mask("dma")
            if not bit:
                raise HarnessError("generated Extended profile has no DMA diagnostic")
            mask |= bit
        if allow_network:
            bit = contract.permission_mask("network")
            if not bit:
                raise HarnessError("generated Extended profile has no network diagnostic")
            mask |= bit

    request = SystemBenchmarkRequest(normalized, mask, allow_network)
    validate_system_benchmark_request(request, contract)
    return request


def _system_benchmark_score(reference_us: int, median_us: int) -> int:
    if median_us <= 0:
        raise HarnessError("System Benchmark median must be positive")
    numerator = reference_us * 1000
    quotient, remainder = divmod(numerator, median_us)
    score = quotient + (1 if remainder * 2 >= median_us else 0)
    if score <= 0 or score > UINT32_MAX:
        raise HarnessError("System Benchmark score is out of range")
    return score


def _checked_system_benchmark_geomean(
    contract: SystemBenchmarkContract, values: Sequence[int], label: str
) -> int:
    try:
        result = contract.geomean(tuple(values))
    except Exception as error:
        raise HarnessError(f"generated {label} geomean failed: {error}") from error
    if (
        not isinstance(result, int)
        or isinstance(result, bool)
        or result <= 0
        or result > UINT32_MAX
    ):
        raise HarnessError(f"generated {label} geomean is out of range")
    return result


def _parse_system_benchmark_failure(
    value: str, contract: SystemBenchmarkContract
) -> SystemBenchmarkFailure | None:
    if value == "-":
        return None
    parts = value.split(":")
    if len(parts) != 3:
        raise HarnessError("malformed System Benchmark fail value")
    test_id = _system_benchmark_identifier(parts[0], "failing test ID")
    try:
        index = contract.test_ids.index(test_id)
    except ValueError as error:
        raise HarnessError(f"unknown failing test ID: {test_id}") from error
    expected = _system_benchmark_crc(parts[1], "expected failure CRC")
    actual = _system_benchmark_crc(parts[2], "actual failure CRC")
    if expected != contract.expected_test_crcs[index]:
        raise HarnessError("failure expected CRC does not match generated golden")
    if actual == expected:
        raise HarnessError("failure actual CRC unexpectedly matches the golden")
    return SystemBenchmarkFailure(test_id, expected, actual)


def _parse_system_benchmark_diagnostics(
    value: str,
    profile: str,
    mask: int,
    contract: SystemBenchmarkContract | SystemBenchmarkCalibrationContract,
) -> tuple[SystemBenchmarkDiagnosticResult, ...]:
    if profile == "STANDARD":
        if value != "-":
            raise HarnessError("Standard result must not contain Extended diagnostics")
        return ()

    parts = value.split(";") if value != "-" else []
    if len(parts) != len(contract.diagnostics):
        raise HarnessError(
            f"malformed Extended diagnostic list: {len(parts)} entries, expected "
            f"{len(contract.diagnostics)}"
        )
    results: list[SystemBenchmarkDiagnosticResult] = []
    for index, (part, diagnostic) in enumerate(zip(parts, contract.diagnostics)):
        fields = part.split(":")
        if len(fields) != 3:
            raise HarnessError(f"malformed Extended diagnostic at index {index}")
        status_text, byte_text, duration_text = fields
        try:
            status = _SYSTEM_BENCHMARK_DIAGNOSTIC_WIRE_STATUSES[status_text]
        except KeyError as error:
            raise HarnessError(
                f"invalid Extended diagnostic status: {status_text!r}"
            ) from error
        identifier = diagnostic.identifier
        byte_count = _canonical_uint(
            byte_text, f"{identifier} byte count", UINT32_MAX
        )
        duration_us = _canonical_uint(
            duration_text, f"{identifier} duration", UINT32_MAX
        )
        selected = diagnostic.mask_bit == 0 or bool(mask & diagnostic.mask_bit)
        if not selected and (status != "SKIP" or byte_count or duration_us):
            raise HarnessError(f"unselected Extended diagnostic {identifier} did work")
        if status == "SKIP" and (byte_count or duration_us):
            raise HarnessError(f"skipped Extended diagnostic {identifier} has metrics")
        if status in ("PASS", "DIAG_FAIL", "UNSAFE") and not duration_us:
            raise HarnessError(f"executed Extended diagnostic {identifier} has no duration")
        if status == "PASS" and diagnostic.reports_bytes and not byte_count:
            raise HarnessError(f"Extended diagnostic {identifier} transferred zero bytes")
        results.append(
            SystemBenchmarkDiagnosticResult(
                identifier, status, byte_count, duration_us
            )
        )
    return tuple(results)


def parse_system_benchmark_calibration_response(
    fields: list[str],
    contract: SystemBenchmarkCalibrationContract,
    request: SystemBenchmarkRequest | None = None,
    expected_sequence: int | None = None,
) -> SystemBenchmarkResult:
    """Parse an explicit non-official PRECALIBRATION result."""
    validate_system_benchmark_calibration_contract(contract)
    values = _system_benchmark_report_values(fields)
    sequence = _canonical_uint(fields[1], "System Benchmark sequence", UINT32_MAX)
    if not sequence:
        raise HarnessError("System Benchmark sequence must be non-zero")
    if expected_sequence is not None and sequence != expected_sequence:
        raise HarnessError("System Benchmark response sequence does not match the command")

    run_status = values["run"]
    if run_status not in ("CALIBRATION", "CANCELLED", "UNSAFE"):
        raise HarnessError(
            f"calibration run returned unsupported status: {run_status!r}"
        )
    if _system_benchmark_bit(values["off"], "official acceptance"):
        raise HarnessError("PRECALIBRATION result cannot be official")
    safe = _system_benchmark_bit(values["safe"], "safe cleanup state")
    if (run_status == "UNSAFE") == safe:
        raise HarnessError("calibration status and cleanup safety are inconsistent")

    profile = values["p"]
    if profile not in ("STANDARD", "EXTENDED"):
        raise HarnessError(f"invalid System Benchmark result profile: {profile!r}")
    if request is None:
        request = SystemBenchmarkRequest(profile)
        if profile == "EXTENDED":
            if not _SYSTEM_BENCHMARK_MASK.fullmatch(values["xm"]):
                raise HarnessError(f"invalid Extended mask: {values['xm']!r}")
            request = SystemBenchmarkRequest(profile, int(values["xm"], 16), False)
            if request.extended_mask & contract.permission_mask("network"):
                raise HarnessError("network diagnostic result has no host authorization")
    validate_system_benchmark_request(request, contract)
    if request.profile != profile:
        raise HarnessError("System Benchmark result profile does not match the request")

    profile_id = _system_benchmark_identifier(values["pid"], "profile ID")
    profile_crc = _system_benchmark_crc(values["pc"], "profile CRC")
    if profile_id != contract.standard_profile_id or profile_crc != contract.standard_profile_crc:
        raise HarnessError("System Benchmark Standard profile identity mismatch")
    if profile == "STANDARD":
        if values["xid"] != "-" or values["xc"] != "-":
            raise HarnessError("Standard result contains an Extended profile identity")
        extended_profile_id = None
        extended_profile_crc = None
    else:
        extended_profile_id = _system_benchmark_identifier(
            values["xid"], "Extended profile ID"
        )
        extended_profile_crc = _system_benchmark_crc(
            values["xc"], "Extended profile CRC"
        )
        if (
            extended_profile_id != contract.extended_profile_id
            or extended_profile_crc != contract.extended_profile_crc
        ):
            raise HarnessError("System Benchmark Extended profile identity mismatch")

    build_id = values["bid"]
    if not _SYSTEM_BENCHMARK_BUILD_ID.fullmatch(build_id):
        raise HarnessError(f"invalid System Benchmark build ID: {build_id!r}")
    firmware = _protocol_atom(values["fw"], "System Benchmark firmware version")
    hardware_crc = _system_benchmark_crc(values["hw"], "hardware CRC")
    if hardware_crc == "00000000":
        raise HarnessError("calibration hardware CRC must be non-zero")
    if values["gold"] != "-" or values["fail"] != "-":
        raise HarnessError("PRECALIBRATION result contains frozen golden evidence")

    actual_crcs = _system_benchmark_crc_list(
        values["ac"], len(contract.test_ids), "actual CRC"
    )
    missing_crc_seen = False
    for actual_crc in actual_crcs:
        if actual_crc is None:
            missing_crc_seen = True
        elif missing_crc_seen:
            raise HarnessError("actual CRC list is not an ordered completed-test prefix")
        elif actual_crc == "00000000":
            raise HarnessError("completed calibration actual CRC must be non-zero")
    work_crc = _system_benchmark_optional_crc(values["wc"], "work CRC")
    try:
        expected_work_crc = contract.aggregate_work_crc(actual_crcs)
    except Exception as error:
        raise HarnessError(f"generated aggregate work CRC failed: {error}") from error
    if expected_work_crc is not None:
        expected_work_crc = _system_benchmark_crc(
            expected_work_crc, "generated aggregate work CRC"
        )
    if work_crc != expected_work_crc:
        raise HarnessError("reported work CRC does not match the calibration CRC list")

    repetitions_raw = _system_benchmark_list(
        values["n"], len(contract.test_ids), "repetition count", UINT32_MAX, False
    )
    repetitions = tuple(value for value in repetitions_raw if value is not None)
    medians = _system_benchmark_list(
        values["med"], len(contract.test_ids), "median", UINT32_MAX, True
    )
    for index, (count, median, actual_crc) in enumerate(
        zip(repetitions, medians, actual_crcs)
    ):
        complete = count == contract.repetitions
        empty = count == 0
        if not (complete or empty):
            raise HarnessError(
                f"invalid repetition count for {contract.test_ids[index]}"
            )
        if complete != (median is not None) or complete != (actual_crc is not None):
            raise HarnessError(
                "repetition count, median, and actual CRC presence are inconsistent"
            )
        if median == 0:
            raise HarnessError("calibration median must be positive")
    if run_status == "CALIBRATION" and any(
        count != contract.repetitions for count in repetitions
    ):
        raise HarnessError("successful calibration requires every workload result")

    subtest_scores = _system_benchmark_list(
        values["ss"], len(contract.test_ids), "subtest score", UINT32_MAX, True
    )
    domain_scores = _system_benchmark_list(
        values["ds"], len(contract.domain_ids), "domain score", UINT32_MAX, True
    )
    global_score = _system_benchmark_optional_uint(
        values["gs"], "global score", UINT32_MAX
    )
    if (
        any(score is not None for score in subtest_scores)
        or any(score is not None for score in domain_scores)
        or global_score is not None
    ):
        raise HarnessError("PRECALIBRATION result contains official scores")

    mask_text = values["xm"]
    if not _SYSTEM_BENCHMARK_MASK.fullmatch(mask_text):
        raise HarnessError(f"invalid Extended mask: {mask_text!r}")
    extended_mask = int(mask_text, 16)
    if extended_mask != request.extended_mask:
        raise HarnessError("reported Extended mask does not match the requested mask")
    if extended_mask & ~contract.allowed_extended_mask:
        raise HarnessError("reported Extended mask contains unknown bits")
    if extended_mask & contract.permission_mask("network") and not request.allow_network:
        raise HarnessError("network diagnostic was not authorized by the host")
    if profile == "STANDARD" and extended_mask:
        raise HarnessError("Standard result has a non-zero Extended mask")
    diagnostics = _parse_system_benchmark_diagnostics(
        values["xd"], profile, extended_mask, contract
    )
    diagnostic_statuses = {diagnostic.status for diagnostic in diagnostics}
    if run_status == "CALIBRATION" and "UNSAFE" in diagnostic_statuses:
        raise HarnessError("safe calibration contains an unsafe diagnostic")
    if profile == "EXTENDED" and any(
        status in diagnostic_statuses for status in ("PASS", "DIAG_FAIL", "UNSAFE")
    ) and any(count != contract.repetitions for count in repetitions):
        raise HarnessError("Extended diagnostics ran without a complete calibration core")
    if "UNSAFE" in diagnostic_statuses and run_status != "UNSAFE":
        raise HarnessError("unsafe Extended diagnostic did not mark calibration UNSAFE")

    baseline_status = values["bl"]
    if baseline_status not in ("NONE", "INCOMPATIBLE"):
        raise HarnessError("PRECALIBRATION cannot use a compatible baseline")
    if values["bg"] != "-" or values["bd"] != "-":
        raise HarnessError("PRECALIBRATION baseline contains score/delta")

    total_us = _canonical_uint(values["tm"], "total duration", UINT64_MAX)
    median_weight = contract.repetitions - contract.repetitions // 2
    minimum_total_us = median_weight * sum(
        median for median in medians if median is not None
    )
    if not total_us or total_us < minimum_total_us:
        raise HarnessError(
            "System Benchmark total duration is shorter than measured intervals"
        )

    return SystemBenchmarkResult(
        sequence=sequence,
        run_status=run_status,
        official=False,
        safe=safe,
        profile=profile,
        profile_id=profile_id,
        extended_profile_id=extended_profile_id,
        build_id=build_id,
        firmware=firmware,
        profile_crc=profile_crc,
        extended_profile_crc=extended_profile_crc,
        hardware_crc=hardware_crc,
        golden=None,
        work_crc=work_crc,
        actual_crcs=actual_crcs,
        failure=None,
        repetitions=repetitions,
        medians_us=medians,
        subtest_scores=subtest_scores,
        domain_scores=domain_scores,
        global_score=None,
        baseline_status=baseline_status,
        baseline_global_score=None,
        baseline_delta=None,
        extended_mask=extended_mask,
        diagnostics=diagnostics,
        total_us=total_us,
        test_ids=contract.test_ids,
        domain_ids=contract.domain_ids,
    )


def parse_system_benchmark_response(
    fields: list[str],
    contract: SystemBenchmarkContract,
    request: SystemBenchmarkRequest | None = None,
    expected_sequence: int | None = None,
) -> SystemBenchmarkResult:
    """Parse one exact final System Benchmark V1 response."""
    validate_system_benchmark_contract(contract)
    values = _system_benchmark_report_values(fields)
    sequence = _canonical_uint(fields[1], "System Benchmark sequence", UINT32_MAX)
    if not sequence:
        raise HarnessError("System Benchmark sequence must be non-zero")
    if expected_sequence is not None and sequence != expected_sequence:
        raise HarnessError("System Benchmark response sequence does not match the command")

    run_status = values["run"]
    if run_status not in _SYSTEM_BENCHMARK_STATUSES:
        raise HarnessError(f"invalid System Benchmark run status: {run_status!r}")
    official = _system_benchmark_bit(values["off"], "official acceptance")
    safe = _system_benchmark_bit(values["safe"], "safe cleanup state")
    profile = values["p"]
    if profile not in ("STANDARD", "EXTENDED"):
        raise HarnessError(f"invalid System Benchmark result profile: {profile!r}")

    if request is None:
        request = SystemBenchmarkRequest(profile)
        if profile == "EXTENDED":
            mask_text = values["xm"]
            if not _SYSTEM_BENCHMARK_MASK.fullmatch(mask_text):
                raise HarnessError(f"invalid Extended mask: {mask_text!r}")
            request = SystemBenchmarkRequest(profile, int(mask_text, 16), False)
            network_mask = contract.permission_mask("network")
            if request.extended_mask & network_mask:
                raise HarnessError("network diagnostic result has no host authorization")
    validate_system_benchmark_request(request, contract)
    if profile != request.profile:
        raise HarnessError("System Benchmark result profile does not match the request")

    profile_id = _system_benchmark_identifier(values["pid"], "profile ID")
    profile_crc = _system_benchmark_crc(values["pc"], "profile CRC")
    if profile_id != contract.standard_profile_id or profile_crc != contract.standard_profile_crc:
        raise HarnessError("System Benchmark Standard profile identity mismatch")
    if profile == "STANDARD":
        if values["xid"] != "-" or values["xc"] != "-":
            raise HarnessError("Standard result contains an Extended profile identity")
        extended_profile_id = None
        extended_profile_crc = None
    else:
        extended_profile_id = _system_benchmark_identifier(
            values["xid"], "Extended profile ID"
        )
        extended_profile_crc = _system_benchmark_crc(
            values["xc"], "Extended profile CRC"
        )
        if (
            extended_profile_id != contract.extended_profile_id
            or extended_profile_crc != contract.extended_profile_crc
        ):
            raise HarnessError("System Benchmark Extended profile identity mismatch")

    build_id = values["bid"]
    if not _SYSTEM_BENCHMARK_BUILD_ID.fullmatch(build_id):
        raise HarnessError(f"invalid System Benchmark build ID: {build_id!r}")
    firmware = _protocol_atom(values["fw"], "System Benchmark firmware version")
    hardware_crc = _system_benchmark_crc(values["hw"], "hardware CRC")
    golden = _system_benchmark_optional_bit(values["gold"], "golden state")
    work_crc = _system_benchmark_optional_crc(values["wc"], "work CRC")
    actual_crcs = _system_benchmark_crc_list(
        values["ac"], len(contract.test_ids), "actual CRC"
    )
    missing_crc_seen = False
    for actual_crc in actual_crcs:
        if actual_crc is None:
            missing_crc_seen = True
        elif missing_crc_seen:
            raise HarnessError("actual CRC list is not an ordered completed-test prefix")
    try:
        aggregate_work_crc = contract.aggregate_work_crc(actual_crcs)
    except Exception as error:
        raise HarnessError(f"generated aggregate work CRC failed: {error}") from error
    if aggregate_work_crc is not None:
        aggregate_work_crc = _system_benchmark_crc(
            aggregate_work_crc, "generated aggregate work CRC"
        )
    if work_crc != aggregate_work_crc:
        raise HarnessError("reported work CRC does not match the actual CRC list")
    failure = _parse_system_benchmark_failure(values["fail"], contract)

    repetitions_raw = _system_benchmark_list(
        values["n"], len(contract.test_ids), "repetition count", UINT32_MAX, False
    )
    repetitions = tuple(value for value in repetitions_raw if value is not None)
    medians = _system_benchmark_list(
        values["med"], len(contract.test_ids), "median", UINT32_MAX, True
    )
    for index, (count, median, actual_crc) in enumerate(
        zip(repetitions, medians, actual_crcs)
    ):
        complete = count == contract.repetitions
        empty = count == 0
        if not (complete or empty):
            raise HarnessError(
                f"invalid repetition count for {contract.test_ids[index]}"
            )
        if complete != (median is not None) or complete != (actual_crc is not None):
            raise HarnessError(
                "repetition count, median, and actual CRC presence are inconsistent"
            )
        if median == 0:
            raise HarnessError("System Benchmark median must be positive")
        if actual_crc == "00000000":
            raise HarnessError("completed System Benchmark actual CRC must be non-zero")

    subtest_scores = _system_benchmark_list(
        values["ss"], len(contract.test_ids), "subtest score", UINT32_MAX, True
    )
    domain_scores = _system_benchmark_list(
        values["ds"], len(contract.domain_ids), "domain score", UINT32_MAX, True
    )
    global_score = _system_benchmark_optional_uint(
        values["gs"], "global score", UINT32_MAX
    )

    if official:
        if not safe:
            raise HarnessError("unsafe result cannot receive official acceptance")
        if any(count != contract.repetitions for count in repetitions):
            raise HarnessError("official result has an invalid repetition count")
        if any(median is None for median in medians):
            raise HarnessError("official result is missing a median")
        expected_subtests = tuple(
            _system_benchmark_score(reference, median)
            for reference, median in zip(
                contract.reference_times_us,
                (value for value in medians if value is not None),
            )
        )
        if any(score > contract.max_score for score in expected_subtests):
            raise HarnessError("official subtest score exceeds the profile maximum")
        if subtest_scores != expected_subtests:
            raise HarnessError("System Benchmark subtest score tampering detected")

        expected_domains: list[int] = []
        for domain in contract.domain_ids:
            scores = [
                score
                for score, test_domain in zip(expected_subtests, contract.test_domains)
                if test_domain == domain
            ]
            expected_domains.append(
                _checked_system_benchmark_geomean(contract, scores, domain)
            )
        if domain_scores != tuple(expected_domains):
            raise HarnessError("System Benchmark domain score tampering detected")
        expected_global = _checked_system_benchmark_geomean(
            contract, expected_domains, "global"
        )
        if global_score != expected_global:
            raise HarnessError("System Benchmark global score tampering detected")
    else:
        if any(score is not None for score in subtest_scores):
            raise HarnessError("non-official result contains subtest scores")
        if any(score is not None for score in domain_scores) or global_score is not None:
            raise HarnessError("non-official result contains domain/global scores")

    if profile == "STANDARD":
        if run_status == "PASS":
            if not official:
                raise HarnessError("PASS Standard result is not official")
        elif run_status in (
            "INVALID", "BLOCKED", "FAIL", "UNSAFE", "CANCELLED"
        ):
            if official:
                raise HarnessError(f"{run_status} Standard result cannot be official")
        else:
            raise HarnessError(f"invalid Standard run status: {run_status}")
    else:
        if run_status in ("PASS", "SKIP", "DIAG_FAIL"):
            if not official:
                raise HarnessError(f"{run_status} Extended result lost its Standard score")
        elif run_status in (
            "INVALID", "BLOCKED", "FAIL", "UNSAFE", "CANCELLED"
        ):
            if official:
                raise HarnessError(f"{run_status} Extended result cannot be official")

    if run_status == "UNSAFE":
        if safe:
            raise HarnessError("UNSAFE result reports safe cleanup")
    elif not safe:
        raise HarnessError("unsafe cleanup must use run status UNSAFE")

    complete_matching_work = (
        work_crc == contract.expected_work_crc
        and actual_crcs == contract.expected_test_crcs
    )
    if complete_matching_work and golden is not True:
        raise HarnessError("complete matching work must report golden=1")

    mismatch_evidence = (
        golden is False
        or failure is not None
        or any(
            actual is not None and actual != expected
            for actual, expected in zip(actual_crcs, contract.expected_test_crcs)
        )
    )
    if official:
        if (
            golden is not True
            or work_crc != contract.expected_work_crc
            or actual_crcs != contract.expected_test_crcs
            or failure
        ):
            raise HarnessError("official result does not match generated work goldens")
    elif run_status == "INVALID" or (
        run_status == "UNSAFE" and mismatch_evidence
    ):
        if golden is not False or work_crc is None or failure is None:
            raise HarnessError("INVALID result lacks its golden mismatch evidence")
        failure_index = contract.test_ids.index(failure.test_id)
        if actual_crcs[failure_index] != failure.actual_crc:
            raise HarnessError("INVALID failure does not match the actual CRC list")
        if actual_crcs[:failure_index] != contract.expected_test_crcs[:failure_index]:
            raise HarnessError("INVALID failure is not the first mismatching test")
        if any(crc is not None for crc in actual_crcs[failure_index + 1:]):
            raise HarnessError("INVALID result continued after the golden mismatch")
        if any(repetitions[failure_index + 1:]) or any(
            median is not None for median in medians[failure_index + 1:]
        ):
            raise HarnessError("INVALID result measured tests after the golden mismatch")
        if all(
            actual is None or actual == expected
            for actual, expected in zip(actual_crcs, contract.expected_test_crcs)
        ):
            raise HarnessError("INVALID result has no mismatching actual CRC")
        if work_crc == contract.expected_work_crc:
            raise HarnessError("INVALID result unexpectedly matches the work golden")
    elif run_status == "BLOCKED":
        if (
            golden is not None
            or work_crc is not None
            or any(crc is not None for crc in actual_crcs)
            or failure is not None
        ):
            raise HarnessError("BLOCKED result contains workload evidence")
        if any(repetitions) or any(median is not None for median in medians):
            raise HarnessError("BLOCKED result contains measured workloads")
    else:
        if failure is not None or golden is False:
            raise HarnessError("golden mismatch must use run status INVALID")
        if any(
            actual is not None and actual != expected
            for actual, expected in zip(actual_crcs, contract.expected_test_crcs)
        ):
            raise HarnessError("non-INVALID result contains a golden mismatch")
        if golden is True and (
            work_crc != contract.expected_work_crc
            or actual_crcs != contract.expected_test_crcs
        ):
            raise HarnessError("work CRCs do not match the generated goldens")

    if run_status != "BLOCKED" and hardware_crc not in contract.supported_hardware_crcs:
        raise HarnessError("System Benchmark hardware is incompatible with the profile")

    mask_text = values["xm"]
    if not _SYSTEM_BENCHMARK_MASK.fullmatch(mask_text):
        raise HarnessError(f"invalid Extended mask: {mask_text!r}")
    extended_mask = int(mask_text, 16)
    if extended_mask != request.extended_mask:
        raise HarnessError("reported Extended mask does not match the requested mask")
    if extended_mask & ~contract.allowed_extended_mask:
        raise HarnessError("reported Extended mask contains unknown bits")
    network_mask = contract.permission_mask("network")
    if extended_mask & network_mask and not request.allow_network:
        raise HarnessError("network diagnostic was not authorized by the host")
    if profile == "STANDARD" and extended_mask:
        raise HarnessError("Standard result has a non-zero Extended mask")
    diagnostics = _parse_system_benchmark_diagnostics(
        values["xd"], profile, extended_mask, contract
    )

    if profile == "EXTENDED":
        diagnostic_statuses = {result.status for result in diagnostics}
        if official:
            if "UNSAFE" in diagnostic_statuses:
                raise HarnessError("official Extended result contains unsafe cleanup")
            if "DIAG_FAIL" in diagnostic_statuses:
                expected_extended_status = "DIAG_FAIL"
            elif "PASS" in diagnostic_statuses:
                expected_extended_status = "PASS"
            else:
                expected_extended_status = "SKIP"
            if run_status != expected_extended_status:
                raise HarnessError("Extended aggregate status does not match diagnostics")
        else:
            diagnostics_ran = any(
                status in diagnostic_statuses
                for status in ("PASS", "DIAG_FAIL", "UNSAFE")
            )
            valid_standard_evidence = (
                golden is True
                and work_crc == contract.expected_work_crc
                and actual_crcs == contract.expected_test_crcs
                and all(count == contract.repetitions for count in repetitions)
                and all(median is not None for median in medians)
            )
            if diagnostics_ran and (
                run_status not in ("UNSAFE", "CANCELLED")
                or not valid_standard_evidence
            ):
                raise HarnessError("Extended diagnostics ran without a valid Standard core")
            if "UNSAFE" in diagnostic_statuses and run_status != "UNSAFE":
                raise HarnessError("unsafe Extended diagnostic did not mark the run UNSAFE")

    baseline_status = values["bl"]
    if baseline_status not in ("NONE", "COMPATIBLE", "INCOMPATIBLE"):
        raise HarnessError(f"invalid baseline status: {baseline_status!r}")
    baseline_global_score = _system_benchmark_optional_uint(
        values["bg"], "baseline global score", contract.max_score
    )
    baseline_delta = _system_benchmark_optional_int(
        values["bd"], "baseline delta", INT32_MIN, INT32_MAX
    )
    if baseline_status == "COMPATIBLE":
        if not official or not safe:
            raise HarnessError("unsafe/non-official result cannot use a compatible baseline")
        if not baseline_global_score or baseline_delta is None or global_score is None:
            raise HarnessError("compatible baseline is missing score/delta")
        try:
            expected_delta = contract.baseline_delta(
                global_score, baseline_global_score
            )
        except Exception as error:
            raise HarnessError(f"generated baseline delta failed: {error}") from error
        if (
            not isinstance(expected_delta, int)
            or isinstance(expected_delta, bool)
            or expected_delta < INT32_MIN
            or expected_delta > INT32_MAX
        ):
            raise HarnessError("generated baseline delta is out of range")
        if baseline_delta != expected_delta:
            raise HarnessError("System Benchmark baseline delta tampering detected")
    elif baseline_global_score is not None or baseline_delta is not None:
        raise HarnessError("non-compatible baseline contains score/delta")

    total_us = _canonical_uint(values["tm"], "total duration", UINT64_MAX)
    if not total_us:
        raise HarnessError("System Benchmark total duration must be positive")
    median_weight = contract.repetitions - contract.repetitions // 2
    minimum_total_us = median_weight * sum(
        median for median in medians if median is not None
    )
    if total_us < minimum_total_us:
        raise HarnessError(
            "System Benchmark total duration is shorter than measured intervals"
        )

    return SystemBenchmarkResult(
        sequence=sequence,
        run_status=run_status,
        official=official,
        safe=safe,
        profile=profile,
        profile_id=profile_id,
        extended_profile_id=extended_profile_id,
        build_id=build_id,
        firmware=firmware,
        profile_crc=profile_crc,
        extended_profile_crc=extended_profile_crc,
        hardware_crc=hardware_crc,
        golden=golden,
        work_crc=work_crc,
        actual_crcs=actual_crcs,
        failure=failure,
        repetitions=repetitions,
        medians_us=medians,
        subtest_scores=subtest_scores,
        domain_scores=domain_scores,
        global_score=global_score,
        baseline_status=baseline_status,
        baseline_global_score=baseline_global_score,
        baseline_delta=baseline_delta,
        extended_mask=extended_mask,
        diagnostics=diagnostics,
        total_us=total_us,
        test_ids=contract.test_ids,
        domain_ids=contract.domain_ids,
    )


def parse_game_fps_response(fields: list[str]) -> GameFpsResult:
    """Parse a passive production-game completed-transfer sample."""
    if len(fields) != GAME_FPS_FIELD_COUNT:
        raise HarnessError(
            f"malformed game FPS response: {len(fields)} fields, "
            f"expected {GAME_FPS_FIELD_COUNT}"
        )
    if fields[0] != PROTOCOL or fields[2:5] != ["GAME_FPS", "GRAVITY", "V2"]:
        raise HarnessError("malformed game FPS response header")

    sequence = _bounded_uint(fields[1], "game FPS sequence", UINT32_MAX)
    if not sequence:
        raise HarnessError("game FPS sequence must be non-zero")
    status = fields[5]
    if status not in ("PASS", "FAIL"):
        raise HarnessError(f"invalid game FPS status: {status!r}")

    result = GameFpsResult(
        sequence=sequence,
        status=status,
        error=_protocol_atom(fields[6], "game FPS error"),
        intervals=_bounded_uint(fields[7], "completion interval count", UINT32_MAX),
        frames=_bounded_uint(fields[8], "rendered frame count", UINT32_MAX),
        wall_us=_bounded_uint(fields[9], "game FPS wall microseconds", UINT32_MAX),
        r_n=_bounded_uint(fields[10], "render timing count", UINT32_MAX),
        r_sum=_bounded_uint(fields[11], "render timing sum", UINT64_MAX),
        r_min=_bounded_uint(fields[12], "render timing minimum", UINT32_MAX),
        r_max=_bounded_uint(fields[13], "render timing maximum", UINT32_MAX),
        lcd_n=_bounded_uint(fields[14], "LCD timing count", UINT32_MAX),
        lcd_sum=_bounded_uint(fields[15], "LCD timing sum", UINT64_MAX),
        lcd_min=_bounded_uint(fields[16], "LCD timing minimum", UINT32_MAX),
        lcd_max=_bounded_uint(fields[17], "LCD timing maximum", UINT32_MAX),
        late_n=_bounded_uint(fields[18], "late timing count", UINT32_MAX),
        late_sum=_bounded_uint(fields[19], "late timing sum", UINT64_MAX),
        late_max=_bounded_uint(fields[20], "late timing maximum", UINT32_MAX),
        total_completions=_bounded_uint(
            fields[21], "total completed frame count", UINT32_MAX
        ),
    )

    if result.passed and result.error != "NONE":
        raise HarnessError("PASS game FPS result must report error NONE")
    if not result.passed and result.error == "NONE":
        raise HarnessError("FAIL game FPS result must report an error")
    if result.r_n != result.frames:
        raise HarnessError("render timing count does not match rendered frames")
    if result.lcd_n != result.intervals:
        raise HarnessError("LCD timing count does not match completion intervals")
    if result.intervals and not result.wall_us:
        raise HarnessError("wall time must be non-zero for completion intervals")

    _validate_timing_summary(
        "render", result.r_n, result.r_sum, result.r_min, result.r_max
    )
    _validate_timing_summary(
        "LCD", result.lcd_n, result.lcd_sum, result.lcd_min, result.lcd_max
    )
    _validate_late_summary(result.late_n, result.late_sum, result.late_max)

    if result.passed:
        if (
            result.intervals != GAME_FPS_INTERVALS
            or result.frames != GAME_FPS_INTERVALS
            or result.total_completions < GAME_FPS_INTERVALS + 1
        ):
            raise HarnessError("game FPS result violates fixed sample invariants")
        if result.lcd_min < BENCHMARK_LCD_MIN_US:
            raise HarnessError(
                f"physically impossible LCD minimum: {result.lcd_min} us"
            )
        if result.intervals * 1_000_000_000 > (
            result.wall_us * GAME_FPS_MAX_FPS_MILLI
        ):
            raise HarnessError(f"physically impossible FPS: {result.actual_fps:.3f}")
        if result.intervals * 1_000_000_000 < (
            result.wall_us * GAME_FPS_MIN_FPS_MILLI
        ):
            raise HarnessError(
                f"production game below 22 FPS: {result.actual_fps:.3f}"
            )

    return result


def parse_benchmark_response(fields: list[str]) -> BenchmarkResult:
    """Parse and validate one positional Gravity benchmark response."""
    if len(fields) != BENCHMARK_FIELD_COUNT:
        raise HarnessError(
            f"malformed benchmark response: {len(fields)} fields, "
            f"expected {BENCHMARK_FIELD_COUNT}"
        )
    if fields[0] != PROTOCOL or fields[2:5] != ["BENCH", "GRAVITY", "V2"]:
        raise HarnessError("malformed benchmark response header")

    sequence = _bounded_uint(fields[1], "benchmark sequence", UINT32_MAX)
    if not sequence:
        raise HarnessError("benchmark sequence must be non-zero")
    status = fields[5]
    if status not in ("PASS", "FAIL"):
        raise HarnessError(f"invalid benchmark status: {status!r}")

    result = BenchmarkResult(
        sequence=sequence,
        status=status,
        error=_protocol_atom(fields[6], "benchmark error"),
        profile=_protocol_atom(fields[7], "benchmark profile"),
        fw=_protocol_atom(fields[8], "firmware version"),
        width=_bounded_uint(fields[9], "display width", UINT32_MAX),
        height=_bounded_uint(fields[10], "display height", UINT32_MAX),
        fmt=_protocol_atom(fields[11], "display format"),
        spi_hz=_bounded_uint(fields[12], "SPI frequency", UINT32_MAX),
        cpu_mhz=_bounded_uint(fields[13], "CPU frequency", UINT32_MAX),
        profile_crc=_benchmark_crc(fields[14], "profile CRC"),
        steps=_bounded_uint(fields[15], "physics steps", UINT32_MAX),
        sim_ms=_bounded_uint(fields[16], "simulation milliseconds", UINT32_MAX),
        game_ms=_bounded_uint(fields[17], "game milliseconds", UINT32_MAX),
        frames=_bounded_uint(fields[18], "frame count", UINT32_MAX),
        pushes=_bounded_uint(fields[19], "LCD push count", UINT32_MAX),
        wall_us=_bounded_uint(fields[20], "wall microseconds", UINT64_MAX),
        finish=_bounded_int(fields[21], "finish value", INT32_MIN, INT32_MAX),
        finish_step=_bounded_uint(fields[22], "finish step", UINT32_MAX),
        work_crc=_benchmark_crc(fields[23], "work CRC"),
        frame_crc=_benchmark_crc(fields[24], "frame CRC"),
        p_n=_bounded_uint(fields[25], "physics timing count", UINT32_MAX),
        p_sum=_bounded_uint(fields[26], "physics timing sum", UINT64_MAX),
        p_min=_bounded_uint(fields[27], "physics timing minimum", UINT32_MAX),
        p_max=_bounded_uint(fields[28], "physics timing maximum", UINT32_MAX),
        r_n=_bounded_uint(fields[29], "render timing count", UINT32_MAX),
        r_sum=_bounded_uint(fields[30], "render timing sum", UINT64_MAX),
        r_min=_bounded_uint(fields[31], "render timing minimum", UINT32_MAX),
        r_max=_bounded_uint(fields[32], "render timing maximum", UINT32_MAX),
        lcd_n=_bounded_uint(fields[33], "LCD timing count", UINT32_MAX),
        lcd_sum=_bounded_uint(fields[34], "LCD timing sum", UINT64_MAX),
        lcd_min=_bounded_uint(fields[35], "LCD timing minimum", UINT32_MAX),
        lcd_max=_bounded_uint(fields[36], "LCD timing maximum", UINT32_MAX),
        late_n=_bounded_uint(fields[37], "late timing count", UINT32_MAX),
        late_sum=_bounded_uint(fields[38], "late timing sum", UINT64_MAX),
        late_max=_bounded_uint(fields[39], "late timing maximum", UINT32_MAX),
    )

    if result.passed and result.error != "NONE":
        raise HarnessError("PASS benchmark result must report error NONE")
    if not result.passed and result.error == "NONE":
        raise HarnessError("FAIL benchmark result must report an error")
    if result.profile != "GD240X320V3":
        raise HarnessError(f"unexpected benchmark profile: {result.profile}")
    if result.profile_crc != BENCHMARK_PROFILE_CRC:
        raise HarnessError(
            f"unexpected benchmark profile CRC: {result.profile_crc}"
        )
    if (result.width, result.height, result.fmt) != (240, 320, "RGB565"):
        raise HarnessError(
            f"unexpected benchmark display: {result.width}x{result.height} {result.fmt}"
        )
    if result.spi_hz != 40_000_000 or result.cpu_mhz != 240:
        raise HarnessError(
            f"unexpected benchmark clocks: SPI {result.spi_hz} Hz, "
            f"CPU {result.cpu_mhz} MHz"
        )
    if result.p_n != result.steps:
        raise HarnessError("physics timing count does not match physics steps")
    if result.r_n != result.frames:
        raise HarnessError("render timing count does not match frame count")
    if result.lcd_n != result.pushes:
        raise HarnessError("LCD timing count does not match LCD push count")
    if result.pushes and not result.wall_us:
        raise HarnessError("wall time must be non-zero when LCD pushes were measured")

    _validate_timing_summary(
        "physics", result.p_n, result.p_sum, result.p_min, result.p_max
    )
    _validate_timing_summary(
        "render", result.r_n, result.r_sum, result.r_min, result.r_max
    )
    _validate_timing_summary(
        "LCD", result.lcd_n, result.lcd_sum, result.lcd_min, result.lcd_max
    )
    _validate_late_summary(result.late_n, result.late_sum, result.late_max)

    if result.passed:
        if (
            result.work_crc != BENCHMARK_WORK_CRC
            or result.frame_crc != BENCHMARK_FRAME_CRC
        ):
            raise HarnessError("benchmark golden CRC mismatch")
        expected = (
            result.steps == 750
            and result.sim_ms == 15_000
            and result.frames == 300
            and result.pushes == 300
            and result.finish_step == 750
        )
        if not expected:
            raise HarnessError("benchmark result violates fixed V2 run invariants")
        if result.lcd_min < BENCHMARK_LCD_MIN_US:
            raise HarnessError(
                f"physically impossible LCD minimum: {result.lcd_min} us"
            )
        if result.pushes * 1_000_000_000 > (
            result.wall_us * BENCHMARK_MAX_FPS_MILLI
        ):
            raise HarnessError(f"physically impossible FPS: {result.actual_fps:.3f}")
        if result.pushes * 1_000_000_000 < (
            result.wall_us * BENCHMARK_MIN_FPS_MILLI
        ):
            raise HarnessError(f"benchmark below 22 FPS: {result.actual_fps:.3f}")

    return result


def _benchmark_average(total: int, count: int) -> float:
    return total / count if count else 0.0


def game_fps_output_lines(result: GameFpsResult) -> list[str]:
    """Return stable output for a production Gravity gameplay sample."""
    values: tuple[tuple[str, object], ...] = (
        ("measurement", "GRAVITY_PRODUCTION_GAME"),
        ("version", "V2"),
        ("status", result.status),
        ("error", result.error),
        ("intervals", result.intervals),
        ("frames", result.frames),
        ("wall_us", result.wall_us),
        ("fps", f"{result.actual_fps:.3f}"),
        ("r_n", result.r_n),
        ("r_sum", result.r_sum),
        ("r_min", result.r_min),
        ("r_max", result.r_max),
        ("r_avg", f"{_benchmark_average(result.r_sum, result.r_n):.3f}"),
        ("lcd_n", result.lcd_n),
        ("lcd_sum", result.lcd_sum),
        ("lcd_min", result.lcd_min),
        ("lcd_max", result.lcd_max),
        ("lcd_avg", f"{_benchmark_average(result.lcd_sum, result.lcd_n):.3f}"),
        ("late_n", result.late_n),
        ("late_sum", result.late_sum),
        ("late_max", result.late_max),
        ("late_avg", f"{_benchmark_average(result.late_sum, result.late_n):.3f}"),
        ("total_completions", result.total_completions),
    )
    return [f"{key}={value}" for key, value in values]


def benchmark_output_lines(result: BenchmarkResult) -> list[str]:
    """Return stable line-oriented key=value output for a benchmark result."""
    values: tuple[tuple[str, object], ...] = (
        ("benchmark", "GRAVITY"),
        ("version", "V2"),
        ("status", result.status),
        ("error", result.error),
        ("profile", result.profile),
        ("fw", result.fw),
        ("w", result.width),
        ("h", result.height),
        ("fmt", result.fmt),
        ("spi_hz", result.spi_hz),
        ("cpu_mhz", result.cpu_mhz),
        ("profile_crc", result.profile_crc),
        ("steps", result.steps),
        ("sim_ms", result.sim_ms),
        ("game_ms", result.game_ms),
        ("frames", result.frames),
        ("pushes", result.pushes),
        ("wall_us", result.wall_us),
        ("finish", result.finish),
        ("finish_step", result.finish_step),
        ("work_crc", result.work_crc),
        ("frame_crc", result.frame_crc),
        ("p_n", result.p_n),
        ("p_sum", result.p_sum),
        ("p_min", result.p_min),
        ("p_max", result.p_max),
        ("p_avg", f"{_benchmark_average(result.p_sum, result.p_n):.3f}"),
        ("r_n", result.r_n),
        ("r_sum", result.r_sum),
        ("r_min", result.r_min),
        ("r_max", result.r_max),
        ("r_avg", f"{_benchmark_average(result.r_sum, result.r_n):.3f}"),
        ("lcd_n", result.lcd_n),
        ("lcd_sum", result.lcd_sum),
        ("lcd_min", result.lcd_min),
        ("lcd_max", result.lcd_max),
        ("lcd_avg", f"{_benchmark_average(result.lcd_sum, result.lcd_n):.3f}"),
        ("late_n", result.late_n),
        ("late_sum", result.late_sum),
        ("late_max", result.late_max),
        ("late_avg", f"{_benchmark_average(result.late_sum, result.late_n):.3f}"),
        ("fps", f"{result.actual_fps:.3f}"),
    )
    return [f"{key}={value}" for key, value in values]


def _system_benchmark_output_value(value: object | None) -> object:
    if value is None:
        return "-"
    if isinstance(value, bool):
        return int(value)
    return value


def system_benchmark_output_lines(result: SystemBenchmarkResult) -> list[str]:
    """Return stable, privacy-preserving key=value output for the suite."""
    values: list[tuple[str, object]] = [
        ("benchmark", "SYSTEM_BENCH"),
        ("version", "V1"),
        ("run", result.run_status),
        ("official", int(result.official)),
        ("safe", int(result.safe)),
        ("profile", result.profile),
        ("profile_id", result.profile_id),
        (
            "extended_profile_id",
            _system_benchmark_output_value(result.extended_profile_id),
        ),
        ("build_id", result.build_id),
        ("firmware", result.firmware),
        ("profile_crc", result.profile_crc),
        (
            "extended_profile_crc",
            _system_benchmark_output_value(result.extended_profile_crc),
        ),
        ("hardware_crc", result.hardware_crc),
        ("golden", _system_benchmark_output_value(result.golden)),
        ("work_crc", _system_benchmark_output_value(result.work_crc)),
        (
            "failure",
            result.failure.wire_value() if result.failure is not None else "-",
        ),
    ]
    for test_id, count, median, actual_crc, score in zip(
        result.test_ids,
        result.repetitions,
        result.medians_us,
        result.actual_crcs,
        result.subtest_scores,
    ):
        values.extend((
            (f"test.{test_id}.repetitions", count),
            (f"test.{test_id}.median_us", _system_benchmark_output_value(median)),
            (f"test.{test_id}.actual_crc", _system_benchmark_output_value(actual_crc)),
            (f"test.{test_id}.score", _system_benchmark_output_value(score)),
        ))
    for domain_id, score in zip(result.domain_ids, result.domain_scores):
        values.append(
            (f"domain.{domain_id}.score", _system_benchmark_output_value(score))
        )
    values.extend((
        ("global_score", _system_benchmark_output_value(result.global_score)),
        ("baseline", result.baseline_status),
        (
            "baseline_global_score",
            _system_benchmark_output_value(result.baseline_global_score),
        ),
        ("baseline_delta", _system_benchmark_output_value(result.baseline_delta)),
        ("extended_mask", f"{result.extended_mask:08X}"),
    ))
    for diagnostic in result.diagnostics:
        values.extend((
            (f"extended.{diagnostic.identifier}.status", diagnostic.status),
            (f"extended.{diagnostic.identifier}.bytes", diagnostic.byte_count),
            (f"extended.{diagnostic.identifier}.duration_us", diagnostic.duration_us),
        ))
    values.append(("total_us", result.total_us))
    return [f"{key}={value}" for key, value in values]


def find_port(explicit: str | None) -> str:
    if explicit:
        return explicit
    matches = sorted(glob.glob("/dev/serial/by-id/*CP2104*"))
    if len(matches) != 1:
        if not matches:
            raise HarnessError("WiPhone CP2104 was not found under /dev/serial/by-id")
        raise HarnessError("multiple CP2104 devices found; select one with --port")
    return matches[0]


def png_from_rgb565be(width: int, height: int, frame: bytes) -> bytes:
    if len(frame) != width * height * 2:
        raise HarnessError("RGB565 framebuffer size does not match its dimensions")
    scanlines = bytearray((width * 3 + 1) * height)
    source = 0
    destination = 0
    for _ in range(height):
        scanlines[destination] = 0
        destination += 1
        for _ in range(width):
            value = (frame[source] << 8) | frame[source + 1]
            source += 2
            red = (value >> 11) & 0x1F
            green = (value >> 5) & 0x3F
            blue = value & 0x1F
            scanlines[destination] = (red * 255 + 15) // 31
            scanlines[destination + 1] = (green * 255 + 31) // 63
            scanlines[destination + 2] = (blue * 255 + 15) // 31
            destination += 3

    def chunk(kind: bytes, data: bytes) -> bytes:
        payload = kind + data
        return struct.pack(">I", len(data)) + payload + struct.pack(">I", zlib.crc32(payload) & 0xFFFFFFFF)

    return (
        b"\x89PNG\r\n\x1a\n"
        + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0))
        + chunk(b"IDAT", zlib.compress(scanlines, level=6))
        + chunk(b"IEND", b"")
    )


def write_private_file(path: Path, data: bytes, force: bool) -> None:
    if force:
        fd, temporary = tempfile.mkstemp(prefix=f".{path.name}.", dir=path.parent)
        temporary_path = Path(temporary)
        try:
            os.fchmod(fd, 0o600)
            _write_file_descriptor(fd, data)
            os.close(fd)
            fd = -1
            os.replace(temporary_path, path)
        except Exception:
            if fd >= 0:
                os.close(fd)
            try:
                temporary_path.unlink()
            except OSError:
                pass
            raise
        return

    try:
        fd = os.open(path, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
    except FileExistsError as error:
        raise HarnessError(f"refusing to overwrite {path}; pass --force to replace it") from error
    try:
        os.fchmod(fd, 0o600)
        _write_file_descriptor(fd, data)
    except Exception:
        os.close(fd)
        try:
            path.unlink()
        except OSError:
            pass
        raise
    os.close(fd)


def _write_file_descriptor(fd: int, data: bytes) -> None:
    view = memoryview(data)
    while view:
        written = os.write(fd, view)
        view = view[written:]
    os.fsync(fd)


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", help="serial device (default: the unique CP2104 by-id path)")
    parser.add_argument("--timeout", type=float, default=20.0, help="protocol timeout in seconds")
    parser.add_argument("--show-logs", action="store_true", help="print non-protocol firmware logs")
    subparsers = parser.add_subparsers(dest="command", required=True)
    subparsers.add_parser("ping")
    subparsers.add_parser("info")
    subparsers.add_parser("state")
    subparsers.add_parser("game-state")
    subparsers.add_parser("doom-state")
    subparsers.add_parser(
        "doom-audio", help="read read-only Doom SFX mixer telemetry"
    )
    subparsers.add_parser(
        "benchmark", help="run the deterministic Gravity Defied V1 benchmark"
    )
    system_benchmark = subparsers.add_parser(
        "system-benchmark", help="run the generated System Benchmark V1 profile"
    )
    system_benchmark.add_argument(
        "--calibration",
        action="store_true",
        help=(
            "explicitly accept a non-official PRECALIBRATION result; "
            "never performs official acceptance"
        ),
    )
    system_benchmark.add_argument(
        "--profile", required=True, choices=("standard", "extended")
    )
    system_benchmark.add_argument(
        "--storage",
        action="append",
        default=[],
        choices=("spiffs", "sd"),
        help="explicitly permit one Extended scratch target (repeatable)",
    )
    system_benchmark.add_argument(
        "--allow-dma",
        action="store_true",
        help="explicitly permit the Extended raw-DMA display diagnostic",
    )
    system_benchmark.add_argument(
        "--allow-network",
        action="store_true",
        help="explicitly permit the Extended network diagnostic",
    )
    subparsers.add_parser(
        "game-fps", help="measure completed LCD FPS in normal Gravity gameplay"
    )
    game_start = subparsers.add_parser("game-start")
    game_start.add_argument("set", type=int, choices=range(3))
    game_start.add_argument("track", type=int, choices=range(64))
    game_start.add_argument("league", type=int, choices=range(4))
    app = subparsers.add_parser("app")
    app.add_argument("name", choices=("gravity", "doom"))
    subparsers.add_parser("sync", help="release every key held by the host")

    key = subparsers.add_parser("key")
    key.add_argument("action", choices=("tap", "down", "up"))
    key.add_argument("name", type=str.upper, choices=KEYS)

    screenshot = subparsers.add_parser("screenshot")
    screenshot.add_argument("output", type=Path)
    screenshot.add_argument("--force", action="store_true")
    return parser


def main() -> int:
    args = build_parser().parse_args()
    try:
        system_contract = None
        system_request = None
        if args.command == "system-benchmark":
            system_contract = (
                load_system_benchmark_calibration_contract()
                if args.calibration
                else load_system_benchmark_contract()
            )
            system_request = build_system_benchmark_request(
                args.profile,
                system_contract,
                storage=args.storage,
                allow_dma=args.allow_dma,
                allow_network=args.allow_network,
            )
        path = find_port(args.port)
        with HarnessPort(path, args.timeout, args.show_logs) as harness:
            if args.command == "ping":
                _, response = harness.command("PING")
                if len(response) != 4 or response[2:4] != ["OK", "PONG"]:
                    raise HarnessError("unexpected PING response")
                print("PONG")
            elif args.command == "info":
                _, response = harness.command("INFO")
                if len(response) != 9 or response[2] != "INFO":
                    raise HarnessError("malformed INFO response")
                width = _decimal(response[4], "display width")
                height = _decimal(response[5], "display height")
                free_heap = _decimal(response[6], "free heap")
                free_psram = _decimal(response[7], "free PSRAM")
                held_mask = _hexadecimal(response[8], "held mask")
                print(f"firmware={response[3]}")
                print(f"display={width}x{height}")
                print(f"free_heap={free_heap}")
                print(f"free_psram={free_psram}")
                print(f"held_mask=0x{held_mask:08X}")
            elif args.command == "state":
                _, response = harness.command("STATE")
                if len(response) != 6 or response[2] != "STATE":
                    raise HarnessError("malformed STATE response")
                locked = _decimal(response[3], "locked state")
                current_app = _decimal(response[4], "current app")
                current_menu = _decimal(response[5], "current menu")
                if locked > 1:
                    raise HarnessError(f"invalid locked state: {locked}")
                print(f"locked={locked}")
                print(f"current_app=0x{current_app:04X}")
                print(f"current_menu={current_menu}")
            elif args.command == "game-state":
                _, response = harness.command("GAME")
                if len(response) != 12 or response[2:4] != ["GAME", "GRAVITY"]:
                    raise HarnessError("malformed GAME response")
                app_view = _decimal(response[4], "game view")
                session_state = _decimal(response[5], "session state")
                selected_set = _signed_decimal(response[6], "selected set")
                selected_track = _signed_decimal(response[7], "selected track")
                selected_league = _signed_decimal(response[8], "selected league")
                open_track = _signed_decimal(response[9], "open track")
                open_league = _signed_decimal(response[10], "open league")
                elapsed_ms = _decimal(response[11], "elapsed milliseconds")
                print(f"view={app_view}")
                print(f"session_state={session_state}")
                print(f"set={selected_set}")
                print(f"track={selected_track}")
                print(f"league={selected_league}")
                print(f"open_track={open_track}")
                print(f"open_league={open_league}")
                print(f"elapsed_ms={elapsed_ms}")
            elif args.command == "doom-state":
                _, response = harness.command("DOOM")
                if len(response) != 19 or response[2] != "DOOM":
                    raise HarnessError("malformed DOOM response")
                active = _decimal(response[3], "Doom active state")
                runtime_running = _decimal(response[4], "Doom runtime state")
                runtime_failed = _decimal(response[5], "Doom failure state")
                stack_free = _decimal(response[6], "Doom free stack")
                display_ready_calls = _decimal(
                    response[7], "Doom display-ready calls"
                )
                submitted_frames = _decimal(response[8], "Doom submitted frames")
                completed_frames = _decimal(response[9], "Doom completed frames")
                completion_span_us = _decimal(response[10], "Doom completion span")
                last_transfer_us = _decimal(response[11], "Doom last transfer duration")
                stage = _decimal(response[12], "Doom engine stage")
                guards_valid = _decimal(response[13], "Doom framebuffer guards")
                frame_crc = _benchmark_crc(response[14], "Doom frame CRC")
                palette_crc = _benchmark_crc(response[15], "Doom palette CRC")
                unique_indexes = _decimal(response[16], "Doom unique color indexes")
                dominant_pixels = _decimal(response[17], "Doom dominant pixel count")
                if (active > 1 or runtime_running > 1 or runtime_failed > 1 or
                        guards_valid > 1):
                    raise HarnessError("invalid DOOM boolean state")
                if unique_indexes > 256 or dominant_pixels > 320 * 240:
                    raise HarnessError("invalid DOOM frame diagnostics")
                print(f"active={active}")
                print(f"runtime_running={runtime_running}")
                print(f"runtime_failed={runtime_failed}")
                print(f"stack_free={stack_free}")
                print(f"display_ready_calls={display_ready_calls}")
                print(f"submitted_frames={submitted_frames}")
                print(f"completed_frames={completed_frames}")
                print(f"completion_span_us={completion_span_us}")
                print(f"last_transfer_us={last_transfer_us}")
                print(f"stage={stage}")
                print(f"framebuffer_guards_valid={guards_valid}")
                print(f"frame_crc={frame_crc}")
                print(f"palette_crc={palette_crc}")
                print(f"unique_indexes={unique_indexes}")
                print(f"dominant_pixels={dominant_pixels}")
                if completed_frames > 1 and completion_span_us > 0:
                    fps = (completed_frames - 1) * 1_000_000 / completion_span_us
                    print(f"completed_fps={fps:.3f}")
                print(f"error={response[18]}")
            elif args.command == "doom-audio":
                _, response = harness.command("DOOM_AUDIO")
                if len(response) != 12 or response[2] != "DOOM_AUDIO":
                    raise HarnessError("malformed DOOM_AUDIO response")
                running = _decimal(response[3], "Doom audio running state")
                mixed_blocks = _decimal(response[4], "Doom audio mixed blocks")
                submitted_blocks = _decimal(
                    response[5], "Doom audio submitted blocks"
                )
                write_failures = _decimal(response[6], "Doom audio write failures")
                active_channels = _decimal(
                    response[7], "Doom audio active channels"
                )
                mic_peak = _decimal(response[8], "Doom audio microphone peak")
                music_ready = _decimal(response[9], "Doom music ready state")
                music_song_active = _decimal(
                    response[10], "Doom music song active state"
                )
                music_peak = _decimal(response[11], "Doom music render peak")
                if running > 1:
                    raise HarnessError("invalid DOOM_AUDIO running state")
                print(f"running={running}")
                print(f"mixed_blocks={mixed_blocks}")
                print(f"submitted_blocks={submitted_blocks}")
                print(f"write_failures={write_failures}")
                print(f"active_channels={active_channels}")
                print(f"mic_peak={mic_peak}")
                print(f"music_ready={music_ready}")
                print(f"music_song_active={music_song_active}")
                print(f"music_peak={music_peak}")
            elif args.command == "game-start":
                _, response = harness.command(
                    "GAME_START", str(args.set), str(args.track), str(args.league)
                )
                if len(response) != 4 or response[2:4] != ["OK", "GAME_STARTED"]:
                    raise HarnessError("unexpected GAME_START response")
                print(f"started set={args.set} track={args.track} league={args.league}")
            elif args.command == "benchmark":
                result = harness.benchmark()
                for line in benchmark_output_lines(result):
                    print(line)
                if not result.passed:
                    return 1
            elif args.command == "system-benchmark":
                assert system_contract is not None and system_request is not None
                result = harness.system_benchmark(system_request, system_contract)
                for line in system_benchmark_output_lines(result):
                    print(line)
                accepted = (
                    result.calibration_passed if args.calibration else result.passed
                )
                if not accepted:
                    return 1
            elif args.command == "game-fps":
                result = harness.game_fps()
                for line in game_fps_output_lines(result):
                    print(line)
                if not result.passed:
                    return 1
            elif args.command == "app":
                app_name = args.name.upper()
                _, response = harness.command("APP", app_name)
                if len(response) != 4 or response[2:4] != ["OK", app_name]:
                    raise HarnessError("unexpected APP response")
                print(f"{app_name} started")
            elif args.command == "sync":
                _, response = harness.command("SYNC")
                if len(response) != 4 or response[2:4] != ["OK", "SYNCED"]:
                    raise HarnessError("unexpected SYNC response")
                print("all host-held keys released")
            elif args.command == "key":
                action = {"tap": "TAP", "down": "KD", "up": "KU"}[args.action]
                _, response = harness.command("KEY", action, args.name)
                if len(response) != 7 or response[2:4] != ["OK", "KEY"]:
                    raise HarnessError("unexpected KEY response")
                held_mask = _hexadecimal(response[6], "held mask")
                print(f"{args.name} {args.action}; held_mask=0x{held_mask:08X}")
            elif args.command == "screenshot":
                width, height, frame = harness.capture_frame()
                png = png_from_rgb565be(width, height, frame)
                write_private_file(args.output, png, args.force)
                print(f"saved {width}x{height} screenshot to {args.output}")
    except HarnessError as error:
        print(f"error: {error}", file=sys.stderr)
        return 1
    except OSError as error:
        print(f"error: {error}", file=sys.stderr)
        return 1
    except KeyboardInterrupt:
        print("interrupted", file=sys.stderr)
        return 130
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
