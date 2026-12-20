#!/usr/bin/env python3
"""Reset a standalone PrBoom target and validate its strict UART report."""

from __future__ import annotations

import argparse
import fcntl
import hashlib
import json
import os
import re
import select
import struct
import sys
import termios
import time
from pathlib import Path
from typing import Any, Iterable

from profile_tools import Profile, ProfileError, load_profile

DEFAULT_PORT = (
    "/dev/serial/by-id/usb-Silicon_Labs_CP2104_USB_to_UART_Bridge_"
    "Controller_027D43CA-if00-port0"
)
RESULT_PREFIX = "PRBOOM_BENCH,V1,"
REQUIRED_KEYS = (
    "status", "error", "pid", "pc", "bid", "sid", "gametics", "commands", "marker",
    "g_tickers", "p_tickers", "elapsed_us", "tps_milli", "state_crc_format",
    "state_crc", "checkpoints", "samples", "sum_us", "min_us", "p50_us",
    "p95_us", "p99_us", "max_us", "stack_free", "heap_ok", "internal_free",
    "internal_largest", "psram_free", "psram_largest", "psram_policy",
    "psram_zone_count", "psram_zone_bytes", "timing_psram", "states_psram",
    "mobjinfo_psram", "tables_rom", "wadmeta_psram", "framebuffer_bytes", "video", "audio",
    "network",
)
DECIMAL_RE = re.compile(r"0|[1-9][0-9]*")
CRC_RE = re.compile(r"[0-9A-F]{8}")
BUILD_ID_RE = re.compile(r"PRBOOM-[0-9A-F]{16}")
SHA256_RE = re.compile(r"[0-9a-f]{64}")
REQUIRED_ARTIFACTS = {
    "PrBoomBenchmark.ino.bin",
    "PrBoomBenchmark.ino.elf",
    "PrBoomBenchmark.ino.map",
    "PrBoomBenchmark.ino.partitions.bin",
}
PANIC_MARKERS = (
    "Guru Meditation",
    "assert failed",
    "Task watchdog",
    "WDT reset",
    "panic'ed",
    "abort() was called",
    "Stack canary watchpoint",
    "CORRUPT HEAP",
)


class HardwareError(RuntimeError):
    pass


def sha256_file(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as source:
        for chunk in iter(lambda: source.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def load_artifact_identity(path: Path, profile: Profile) -> dict[str, str]:
    try:
        data = json.loads(path.read_text(encoding="ascii"))
    except (OSError, UnicodeError, json.JSONDecodeError) as error:
        raise HardwareError(f"cannot read artifact manifest: {error}") from error
    if not isinstance(data, dict):
        raise HardwareError("artifact manifest must be an object")
    build_id = data.get("build_id")
    source_sha256 = data.get("sha256")
    identity = data.get("identity")
    manifest_profile = data.get("profile")
    artifacts = data.get("artifacts")
    if (
        not isinstance(build_id, str)
        or BUILD_ID_RE.fullmatch(build_id) is None
        or not isinstance(source_sha256, str)
        or SHA256_RE.fullmatch(source_sha256) is None
        or build_id != f"PRBOOM-{source_sha256[:16].upper()}"
    ):
        raise HardwareError("invalid artifact source identity")
    if not isinstance(identity, dict) or not isinstance(manifest_profile, dict):
        raise HardwareError("artifact manifest identity is missing")
    canonical_identity = (
        json.dumps(identity, ensure_ascii=True, separators=(",", ":"), sort_keys=True)
        + "\n"
    ).encode("ascii")
    if hashlib.sha256(canonical_identity).hexdigest() != source_sha256:
        raise HardwareError("artifact source identity digest mismatch")
    if (
        identity.get("profile_crc32") != profile.crc32
        or identity.get("profile_sha256") != profile.sha256
        or manifest_profile.get("crc32") != profile.crc32
        or manifest_profile.get("sha256") != profile.sha256
        or manifest_profile.get("id") != profile.data["profile_id"]
    ):
        raise HardwareError("artifact profile identity mismatch")
    if not isinstance(artifacts, list):
        raise HardwareError("artifact file list is missing")
    names: set[str] = set()
    for entry in artifacts:
        if not isinstance(entry, dict) or set(entry) != {"path", "sha256", "size"}:
            raise HardwareError("malformed artifact file entry")
        name = entry["path"]
        expected_digest = entry["sha256"]
        expected_size = entry["size"]
        if (
            not isinstance(name, str)
            or not name
            or Path(name).name != name
            or name in names
            or not isinstance(expected_digest, str)
            or SHA256_RE.fullmatch(expected_digest) is None
            or not isinstance(expected_size, int)
            or isinstance(expected_size, bool)
            or expected_size <= 0
        ):
            raise HardwareError("invalid artifact file identity")
        names.add(name)
        artifact_path = path.parent / name
        if (
            not artifact_path.is_file()
            or artifact_path.stat().st_size != expected_size
            or sha256_file(artifact_path) != expected_digest
        ):
            raise HardwareError(f"artifact file does not match manifest: {name}")
    if not REQUIRED_ARTIFACTS.issubset(names):
        raise HardwareError("artifact manifest is missing required target files")
    return {"build_id": build_id, "source_sha256": source_sha256}


def parse_checkpoints(value: str) -> dict[str, str]:
    checkpoints: dict[str, str] = {}
    for token in value.split(";"):
        if token.count(":") != 1:
            raise HardwareError("malformed checkpoint token")
        tic, crc = token.split(":", 1)
        if DECIMAL_RE.fullmatch(tic) is None or CRC_RE.fullmatch(crc) is None:
            raise HardwareError("malformed checkpoint value")
        if tic in checkpoints:
            raise HardwareError("duplicate checkpoint tic")
        checkpoints[tic] = crc
    return checkpoints


def parse_result(
    line: str, profile: Profile, artifact_identity: dict[str, str]
) -> dict[str, Any]:
    if not line.startswith(RESULT_PREFIX):
        raise HardwareError("not a PRBOOM V1 result")
    fields: dict[str, str] = {}
    for token in line[len(RESULT_PREFIX) :].split(","):
        if token.count("=") != 1:
            raise HardwareError("malformed result token")
        key, value = token.split("=", 1)
        if key in fields:
            raise HardwareError(f"duplicate result key: {key}")
        fields[key] = value
    if tuple(fields) != REQUIRED_KEYS:
        raise HardwareError("result key order does not match PRBOOM V1 contract")
    if fields["pid"] != profile.data["profile_id"] or fields["pc"] != profile.crc32:
        raise HardwareError("profile identity mismatch")
    if (
        fields["bid"] != artifact_identity.get("build_id")
        or fields["sid"] != artifact_identity.get("source_sha256")
    ):
        raise HardwareError("artifact source identity mismatch")
    if fields["status"] != "PASS" or fields["error"] != "-":
        raise HardwareError(f"benchmark status {fields['status']}: {fields['error']}")

    numeric_names = tuple(
        key for key in REQUIRED_KEYS
        if key not in {
            "status", "error", "pid", "pc", "bid", "sid", "state_crc", "checkpoints",
            "psram_policy",
        }
    )
    for name in numeric_names:
        if DECIMAL_RE.fullmatch(fields[name]) is None:
            raise HardwareError(f"invalid decimal result field: {name}")
    if CRC_RE.fullmatch(fields["state_crc"]) is None:
        raise HardwareError("invalid state CRC field")
    numeric = {name: int(fields[name], 10) for name in numeric_names}

    demo = profile.data["demo"]
    runtime = profile.data["runtime"]
    if numeric["gametics"] != demo["expected_gametics"]:
        raise HardwareError("gametic count mismatch")
    if numeric["commands"] != demo["expected_commands"]:
        raise HardwareError("command count mismatch")
    if numeric["marker"] != demo["expected_markers"]:
        raise HardwareError("marker count mismatch")
    if numeric["g_tickers"] != demo["expected_gametics"] or numeric["p_tickers"] != demo["expected_gametics"]:
        raise HardwareError("ticker count mismatch")
    if numeric["samples"] != demo["expected_gametics"]:
        raise HardwareError("per-tic sample count mismatch")
    if numeric["elapsed_us"] <= 0 or numeric["sum_us"] != numeric["elapsed_us"]:
        raise HardwareError("elapsed/sample timing mismatch")
    expected_tps_milli = numeric["gametics"] * 1_000_000_000 // numeric["elapsed_us"]
    if numeric["tps_milli"] != expected_tps_milli:
        raise HardwareError("tps_milli does not match elapsed_us")
    if numeric["tps_milli"] < runtime["minimum_tics_per_second"] * 1000:
        raise HardwareError("performance gate failed")
    percentiles = [
        numeric[name] for name in ("min_us", "p50_us", "p95_us", "p99_us", "max_us")
    ]
    if percentiles != sorted(percentiles) or percentiles[-1] == 0 or numeric["sum_us"] < percentiles[-1]:
        raise HardwareError("timing distribution is invalid")
    if numeric["state_crc_format"] != demo["state_crc_format"]:
        raise HardwareError("state CRC format mismatch")
    if fields["state_crc"] != demo["expected_state_crc32"]:
        raise HardwareError("state CRC mismatch")
    checkpoints = parse_checkpoints(fields["checkpoints"])
    if checkpoints != demo["checkpoints"]:
        raise HardwareError("checkpoint contract mismatch")

    if numeric["stack_free"] < runtime["minimum_stack_free_bytes"]:
        raise HardwareError("stack reserve gate failed")
    if numeric["heap_ok"] != 1:
        raise HardwareError("heap integrity gate failed")
    if numeric["internal_free"] < runtime["minimum_internal_free_bytes"] or numeric[
        "internal_largest"
    ] < runtime["minimum_internal_largest_bytes"]:
        raise HardwareError("internal heap reserve gate failed")
    if numeric["psram_free"] == 0 or numeric["psram_largest"] == 0:
        raise HardwareError("PSRAM telemetry gate failed")
    if fields["psram_policy"] != runtime["psram_allocation_policy"]:
        raise HardwareError("PSRAM allocation policy mismatch")
    if numeric["psram_zone_count"] == 0 or numeric["psram_zone_bytes"] == 0:
        raise HardwareError("PSRAM zone coverage gate failed")
    if any(
        numeric[name] != 1
        for name in (
            "timing_psram", "states_psram", "mobjinfo_psram", "tables_rom",
            "wadmeta_psram",
        )
    ):
        raise HardwareError("required PSRAM pointer/template capability gate failed")
    if numeric["framebuffer_bytes"] != runtime["framebuffer_bytes"] or any(
        numeric[name] != 0 for name in ("video", "audio", "network")
    ):
        raise HardwareError("headless subsystem contract violated")

    return {
        **numeric,
        "checkpoints": checkpoints,
        "state_crc32": fields["state_crc"],
    }


def parse_uart_transcript(
    lines: Iterable[str], profile: Profile, artifact_identity: dict[str, str]
) -> dict[str, Any]:
    results: list[str] = []
    for raw in lines:
        line = raw.rstrip("\r\n")
        if any(marker in line for marker in PANIC_MARKERS):
            raise HardwareError(f"panic marker on UART: {line}")
        if line.startswith("PRBOOM_BOOT,V1,status=FAIL,") or line.startswith("PRBOOM_FATAL,V1,"):
            raise HardwareError(line)
        if line.startswith(RESULT_PREFIX):
            results.append(line)
    if len(results) != 1:
        raise HardwareError(f"expected one PRBOOM result, got {len(results)}")
    return parse_result(results[0], profile, artifact_identity)


class SerialPort:
    def __init__(self, path: str, show_logs: bool) -> None:
        self.path = path
        self.show_logs = show_logs
        self.fd: int | None = None
        self.original = None
        self.buffer = bytearray()

    def __enter__(self) -> "SerialPort":
        self.fd = os.open(self.path, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
        try:
            fcntl.ioctl(self.fd, getattr(termios, "TIOCEXCL", 0x540C))
            self.original = termios.tcgetattr(self.fd)
            attributes = termios.tcgetattr(self.fd)
            baud = getattr(termios, "B500000", None)
            if baud is None:
                raise HardwareError("termios does not support 500000 baud")
            attributes[0] = 0
            attributes[1] = 0
            attributes[2] = termios.CLOCAL | termios.CREAD | termios.CS8
            attributes[3] = 0
            attributes[4] = baud
            attributes[5] = baud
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
        if self.original is not None:
            try:
                termios.tcsetattr(self.fd, termios.TCSANOW, self.original)
            except termios.error:
                pass
        os.close(self.fd)
        self.fd = None

    def hard_reset(self) -> None:
        if self.fd is None:
            raise HardwareError("serial port is closed")
        rts_value = getattr(termios, "TIOCM_RTS", 0x004)
        dtr_value = getattr(termios, "TIOCM_DTR", 0x002)
        clear_modem = getattr(termios, "TIOCMBIC", 0x5417)
        set_modem = getattr(termios, "TIOCMBIS", 0x5416)
        released = struct.pack("I", rts_value | dtr_value)
        rts = struct.pack("I", rts_value)
        fcntl.ioctl(self.fd, clear_modem, released)
        time.sleep(0.05)
        fcntl.ioctl(self.fd, set_modem, rts)
        time.sleep(0.1)
        fcntl.ioctl(self.fd, clear_modem, rts)
        time.sleep(0.1)

    def wait_result(self, timeout: float) -> str:
        if self.fd is None:
            raise HardwareError("serial port is closed")
        deadline = time.monotonic() + timeout
        settle_deadline: float | None = None
        result_line: str | None = None
        while time.monotonic() < (settle_deadline if settle_deadline is not None else deadline):
            active_deadline = settle_deadline if settle_deadline is not None else deadline
            readable, _, _ = select.select(
                [self.fd], [], [], min(0.25, max(0.0, active_deadline - time.monotonic()))
            )
            if not readable:
                continue
            chunk = os.read(self.fd, 4096)
            if not chunk:
                continue
            self.buffer.extend(chunk)
            if len(self.buffer) > 65536:
                del self.buffer[: len(self.buffer) - 65536]
            while b"\n" in self.buffer:
                raw, _, remainder = self.buffer.partition(b"\n")
                self.buffer = bytearray(remainder)
                line = raw.rstrip(b"\r").decode("utf-8", "replace")
                if self.show_logs:
                    print(line, file=sys.stderr)
                if any(marker in line for marker in PANIC_MARKERS):
                    raise HardwareError(f"panic marker on UART: {line}")
                if line.startswith("PRBOOM_BOOT,V1,status=FAIL,") or line.startswith("PRBOOM_FATAL,V1,"):
                    raise HardwareError(line)
                if line.startswith(RESULT_PREFIX):
                    if result_line is not None:
                        raise HardwareError("duplicate PRBOOM benchmark result")
                    result_line = line
                    settle_deadline = time.monotonic() + 0.25
        if result_line is not None:
            return result_line
        raise HardwareError("timed out waiting for PRBOOM benchmark result")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--manifest", required=True, type=Path)
    parser.add_argument("--port", default=DEFAULT_PORT)
    parser.add_argument("--timeout", type=float, default=180.0)
    parser.add_argument("--show-logs", action="store_true")
    options = parser.parse_args()
    try:
        profile = load_profile(Path(__file__).resolve().parent / "profile.json")
        artifact_identity = load_artifact_identity(
            options.manifest.expanduser().resolve(), profile
        )
        with SerialPort(options.port, options.show_logs) as port:
            port.hard_reset()
            line = port.wait_result(options.timeout)
        result = parse_result(line, profile, artifact_identity)
        print(
            f"PASS gametics={result['gametics']} state_crc={result['state_crc32']} "
            f"tps={result['tps_milli'] / 1000:.3f} p95_us={result['p95_us']} "
            f"stack_free={result['stack_free']}"
        )
        return 0
    except (HardwareError, ProfileError, OSError, termios.error) as error:
        print(f"error: {error}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    raise SystemExit(main())
