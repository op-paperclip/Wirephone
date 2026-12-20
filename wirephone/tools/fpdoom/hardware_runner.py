#!/usr/bin/env python3
"""Reset the standalone WiPhone benchmark and validate its final UART report."""

from __future__ import annotations

import argparse
import fcntl
import os
import select
import struct
import sys
import termios
import time
from pathlib import Path
from typing import Any

from profile_tools import Profile, ProfileError, load_profile

DEFAULT_PORT = (
    "/dev/serial/by-id/usb-Silicon_Labs_CP2104_USB_to_UART_Bridge_Controller_027D43CA-if00-port0"
)
RESULT_PREFIX = "FPDOOM_BENCH,V1,"
REQUIRED_KEYS = (
    "status", "error", "pid", "pc", "gametics", "elapsed_us", "tps_milli",
    "state_crc", "samples", "sum_us", "min_us", "p50_us", "p95_us", "p99_us",
    "max_us", "zone_bytes", "stack_free", "heap_ok", "internal_free",
    "internal_largest", "psram_free", "psram_largest", "video", "audio", "network",
)
PANIC_MARKERS = ("Guru Meditation", "assert failed", "Task watchdog", "WDT reset", "panic'ed")


class HardwareError(RuntimeError):
    pass


def parse_result(line: str, profile: Profile, allow_prefreeze: bool = False) -> dict[str, Any]:
    if not line.startswith(RESULT_PREFIX):
        raise HardwareError("not an FPDoom V1 result")
    fields: dict[str, str] = {}
    for token in line[len(RESULT_PREFIX) :].split(","):
        if "=" not in token:
            raise HardwareError("malformed result token")
        key, value = token.split("=", 1)
        if key in fields:
            raise HardwareError(f"duplicate result key: {key}")
        fields[key] = value
    if tuple(fields) != REQUIRED_KEYS:
        raise HardwareError("result key order does not match V1 contract")

    if fields["pid"] != profile.data["profile_id"] or fields["pc"] != profile.crc32:
        raise HardwareError("profile identity mismatch")
    if fields["status"] != "PASS" or fields["error"] != "-":
        if not (allow_prefreeze and fields["status"] == "FAIL" and fields["error"] == "PREFREEZE"):
            raise HardwareError(f"benchmark status {fields['status']}: {fields['error']}")

    numeric_names = (
        "gametics", "elapsed_us", "tps_milli", "samples", "sum_us", "min_us",
        "p50_us", "p95_us", "p99_us", "max_us", "zone_bytes", "stack_free",
        "heap_ok", "internal_free", "internal_largest", "psram_free", "psram_largest",
        "video", "audio", "network",
    )
    try:
        numeric = {name: int(fields[name], 10) for name in numeric_names}
        state_crc = int(fields["state_crc"], 16)
    except ValueError as error:
        raise HardwareError("invalid numeric result field") from error

    demo = profile.data["demo"]
    runtime = profile.data["runtime"]
    if numeric["gametics"] != demo["expected_gametics"]:
        raise HardwareError("gametic count mismatch")
    if numeric["samples"] != numeric["gametics"]:
        raise HardwareError("per-tic sample count mismatch")
    if numeric["elapsed_us"] <= 0 or numeric["sum_us"] != numeric["elapsed_us"]:
        raise HardwareError("elapsed/sample timing mismatch")
    if numeric["tps_milli"] < runtime["minimum_tics_per_second"] * 1000:
        raise HardwareError("performance gate failed")
    percentiles = [numeric[name] for name in ("min_us", "p50_us", "p95_us", "p99_us", "max_us")]
    if percentiles != sorted(percentiles):
        raise HardwareError("timing percentiles are not monotonic")
    if numeric["zone_bytes"] != runtime["zone_bytes"]:
        raise HardwareError("zone size mismatch")
    if numeric["stack_free"] < 4096 or numeric["heap_ok"] != 1:
        raise HardwareError("stack or heap integrity gate failed")
    if any(numeric[name] != 0 for name in ("video", "audio", "network")):
        raise HardwareError("headless subsystem contract violated")
    if profile.is_frozen:
        if state_crc != int(demo["expected_state_crc32"], 16):
            raise HardwareError("state CRC mismatch")
    elif not allow_prefreeze:
        raise HardwareError("profile state CRC is not frozen")

    return {**numeric, "state_crc32": f"{state_crc:08X}"}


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
        rts = struct.pack("I", getattr(termios, "TIOCM_RTS", 0x004))
        fcntl.ioctl(self.fd, getattr(termios, "TIOCMBIS", 0x5416), rts)
        time.sleep(0.1)
        fcntl.ioctl(self.fd, getattr(termios, "TIOCMBIC", 0x5417), rts)

    def wait_result(self, timeout: float) -> str:
        if self.fd is None:
            raise HardwareError("serial port is closed")
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            readable, _, _ = select.select([self.fd], [], [], min(0.25, deadline - time.monotonic()))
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
                if line.startswith("FPDOOM_BOOT,V1,status=FAIL,") or line.startswith("FPDOOM_FATAL,V1,"):
                    raise HardwareError(line)
                if line.startswith(RESULT_PREFIX):
                    return line
        raise HardwareError("timed out waiting for FPDoom benchmark result")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", default=DEFAULT_PORT)
    parser.add_argument("--timeout", type=float, default=180.0)
    parser.add_argument("--show-logs", action="store_true")
    parser.add_argument("--allow-prefreeze", action="store_true")
    options = parser.parse_args()

    try:
        profile = load_profile(Path(__file__).resolve().parent / "profile.json")
        with SerialPort(options.port, options.show_logs) as port:
            port.hard_reset()
            line = port.wait_result(options.timeout)
        result = parse_result(line, profile, options.allow_prefreeze)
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
