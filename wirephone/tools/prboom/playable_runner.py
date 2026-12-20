#!/usr/bin/env python3
"""Reset playable PrBoom and validate sustained UART health telemetry."""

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
from typing import Any

from profile_tools import Profile, ProfileError, load_profile

DEFAULT_PORT = (
    "/dev/serial/by-id/usb-Silicon_Labs_CP2104_USB_to_UART_Bridge_"
    "Controller_027D43CA-if00-port0"
)
BOOT_PREFIX = "PRBOOM_PLAY_BOOT,V1,"
TELEMETRY_PREFIX = "PRBOOM_PLAY,V1,"
BOOT_KEYS = ("status", "error", "bid", "sid")
TELEMETRY_KEYS = (
    "gametic",
    "frames",
    "fps_milli",
    "tps_milli",
    "skipped",
    "render_us",
    "stage_us",
    "convert_us",
    "lcd_us",
    "stack_free",
    "lcd_stack_free",
    "heap_ok",
    "internal_free",
    "internal_largest",
    "psram_free",
    "psram_largest",
)
DECIMAL_RE = re.compile(r"0|[1-9][0-9]*")
BUILD_ID_RE = re.compile(r"PRBOOM-[0-9A-F]{16}")
SHA256_RE = re.compile(r"[0-9a-f]{64}")
PANIC_MARKERS = (
    "Guru Meditation",
    "assert failed",
    "Task watchdog",
    "WDT reset",
    "panic'ed",
    "abort() was called",
    "Stack canary watchpoint",
    "CORRUPT HEAP",
    "Brownout detector",
)


class PlayableError(RuntimeError):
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
        raise PlayableError(f"cannot read artifact manifest: {error}") from error
    if not isinstance(data, dict):
        raise PlayableError("artifact manifest must be an object")
    identity = data.get("identity")
    build_id = data.get("build_id")
    source_sha256 = data.get("sha256")
    manifest_profile = data.get("profile")
    if (
        data.get("schema") != 1
        or data.get("flavor") != "PLAYABLE"
        or not isinstance(identity, dict)
        or identity.get("flavor") != "PLAYABLE"
        or not isinstance(build_id, str)
        or BUILD_ID_RE.fullmatch(build_id) is None
        or not isinstance(source_sha256, str)
        or SHA256_RE.fullmatch(source_sha256) is None
        or build_id != f"PRBOOM-{source_sha256[:16].upper()}"
    ):
        raise PlayableError("invalid playable artifact source identity")
    canonical_identity = (
        json.dumps(identity, ensure_ascii=True, separators=(",", ":"), sort_keys=True)
        + "\n"
    ).encode("ascii")
    if hashlib.sha256(canonical_identity).hexdigest() != source_sha256:
        raise PlayableError("artifact source identity digest mismatch")
    if (
        not isinstance(manifest_profile, dict)
        or identity.get("profile_crc32") != profile.crc32
        or identity.get("profile_sha256") != profile.sha256
        or manifest_profile.get("id") != profile.data["profile_id"]
        or manifest_profile.get("crc32") != profile.crc32
        or manifest_profile.get("sha256") != profile.sha256
    ):
        raise PlayableError("artifact profile identity mismatch")

    artifacts = data.get("artifacts")
    if not isinstance(artifacts, list):
        raise PlayableError("artifact file list is missing")
    app_seen = False
    for entry in artifacts:
        if not isinstance(entry, dict) or set(entry) != {"path", "sha256", "size"}:
            raise PlayableError("malformed artifact file entry")
        name = entry["path"]
        digest = entry["sha256"]
        size = entry["size"]
        if (
            not isinstance(name, str)
            or Path(name).name != name
            or not isinstance(digest, str)
            or SHA256_RE.fullmatch(digest) is None
            or not isinstance(size, int)
            or isinstance(size, bool)
            or size <= 0
        ):
            raise PlayableError("invalid artifact file identity")
        artifact = path.parent / name
        if (
            not artifact.is_file()
            or artifact.stat().st_size != size
            or sha256_file(artifact) != digest
        ):
            raise PlayableError(f"artifact file does not match manifest: {name}")
        app_seen |= name == "PrBoomPlayable.ino.bin"
    if not app_seen:
        raise PlayableError("playable app binary is missing")
    return {"build_id": build_id, "source_sha256": source_sha256}


def parse_fields(line: str, prefix: str, keys: tuple[str, ...]) -> dict[str, str]:
    if not line.startswith(prefix):
        raise PlayableError("unexpected UART record prefix")
    fields: dict[str, str] = {}
    for token in line[len(prefix) :].split(","):
        if token.count("=") != 1:
            raise PlayableError("malformed UART record token")
        key, value = token.split("=", 1)
        if key in fields:
            raise PlayableError(f"duplicate UART record key: {key}")
        fields[key] = value
    if tuple(fields) != keys:
        raise PlayableError("UART record key order does not match the playable V1 contract")
    return fields


def parse_boot(line: str, identity: dict[str, str]) -> None:
    fields = parse_fields(line, BOOT_PREFIX, BOOT_KEYS)
    if fields["status"] != "PASS" or fields["error"] != "-":
        raise PlayableError(f"playable boot failed: {fields['error']}")
    if (
        fields["bid"] != identity["build_id"]
        or fields["sid"] != identity["source_sha256"]
    ):
        raise PlayableError(
            "running playable build identity mismatch: "
            f"expected {identity['build_id']}/{identity['source_sha256']}, "
            f"got {fields['bid']}/{fields['sid']}"
        )


def parse_telemetry(line: str) -> dict[str, int]:
    fields = parse_fields(line, TELEMETRY_PREFIX, TELEMETRY_KEYS)
    for key, value in fields.items():
        if DECIMAL_RE.fullmatch(value) is None:
            raise PlayableError(f"invalid decimal telemetry field: {key}")
    return {key: int(value, 10) for key, value in fields.items()}


def validate_samples(
    samples: list[dict[str, int]], profile: Profile, minimum_samples: int
) -> dict[str, int]:
    if len(samples) < minimum_samples:
        raise PlayableError(
            f"expected at least {minimum_samples} telemetry records, got {len(samples)}"
        )
    for previous, current in zip(samples, samples[1:]):
        if current["gametic"] <= previous["gametic"]:
            raise PlayableError("gametic telemetry did not advance")
        if current["frames"] <= previous["frames"]:
            raise PlayableError("completed-frame telemetry did not advance")
        if current["skipped"] < previous["skipped"]:
            raise PlayableError("skipped-frame counter moved backwards")

    runtime = profile.data["runtime"]
    for sample in samples:
        if sample["heap_ok"] != 1:
            raise PlayableError("heap integrity gate failed")
        if sample["stack_free"] < runtime["minimum_stack_free_bytes"]:
            raise PlayableError("PrBoom stack reserve gate failed")
        if sample["lcd_stack_free"] < 512:
            raise PlayableError("LCD worker stack reserve gate failed")
        if (
            sample["internal_free"] < runtime["minimum_internal_free_bytes"]
            or sample["internal_largest"] < runtime["minimum_internal_largest_bytes"]
        ):
            raise PlayableError("internal heap reserve gate failed")
        if sample["psram_free"] == 0 or sample["psram_largest"] == 0:
            raise PlayableError("PSRAM reserve gate failed")
        if sample["lcd_us"] == 0 or sample["lcd_us"] >= 45000:
            raise PlayableError("LCD transfer latency gate failed")
        if not 18000 <= sample["fps_milli"] <= 24000:
            raise PlayableError("visual FPS gate failed")
        if not 33000 <= sample["tps_milli"] <= 37000:
            raise PlayableError("35 Hz game-tic cadence gate failed")
    return samples[-1]


class SerialMonitor:
    def __init__(self, path: str, show_logs: bool) -> None:
        self.path = path
        self.show_logs = show_logs
        self.fd: int | None = None
        self.original = None
        self.buffer = bytearray()

    def __enter__(self) -> "SerialMonitor":
        self.fd = os.open(self.path, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
        try:
            fcntl.ioctl(self.fd, getattr(termios, "TIOCEXCL", 0x540C))
            self.original = termios.tcgetattr(self.fd)
            attributes = termios.tcgetattr(self.fd)
            baud = getattr(termios, "B500000", None)
            if baud is None:
                raise PlayableError("termios does not support 500000 baud")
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
            raise PlayableError("serial port is closed")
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

    def monitor(
        self, timeout: float, identity: dict[str, str]
    ) -> list[dict[str, int]]:
        if self.fd is None:
            raise PlayableError("serial port is closed")
        deadline = time.monotonic() + timeout
        boots = 0
        samples: list[dict[str, int]] = []
        while time.monotonic() < deadline:
            readable, _, _ = select.select(
                [self.fd], [], [], min(0.25, max(0.0, deadline - time.monotonic()))
            )
            if not readable:
                continue
            chunk = os.read(self.fd, 4096)
            if not chunk:
                continue
            self.buffer.extend(chunk)
            if len(self.buffer) > 65536:
                raise PlayableError("UART transcript exceeded the bounded buffer")
            while b"\n" in self.buffer:
                raw, _, remainder = self.buffer.partition(b"\n")
                self.buffer = bytearray(remainder)
                line = raw.rstrip(b"\r").decode("utf-8", "replace")
                boot_position = line.find(BOOT_PREFIX)
                telemetry_position = line.find(TELEMETRY_PREFIX)
                if boot_position >= 0:
                    line = line[boot_position:]
                elif telemetry_position >= 0:
                    line = line[telemetry_position:]
                if self.show_logs and (
                    line.startswith("PRBOOM_") or line.startswith("rst:")
                ):
                    print(line, file=sys.stderr)
                if any(marker in line for marker in PANIC_MARKERS):
                    raise PlayableError(f"panic marker on UART: {line}")
                if line.startswith("PRBOOM_PLAY_FATAL,V1,"):
                    raise PlayableError(line)
                if line.startswith(BOOT_PREFIX):
                    parse_boot(line, identity)
                    boots += 1
                    if boots != 1:
                        raise PlayableError("playable firmware rebooted during acceptance")
                elif line.startswith(TELEMETRY_PREFIX):
                    if boots == 0:
                        continue
                    samples.append(parse_telemetry(line))
        if boots != 1:
            raise PlayableError(f"expected one playable boot record, got {boots}")
        return samples


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--manifest", required=True, type=Path)
    parser.add_argument("--port", default=DEFAULT_PORT)
    parser.add_argument("--timeout", type=float, default=35.0)
    parser.add_argument("--minimum-samples", type=int, default=4)
    parser.add_argument("--show-logs", action="store_true")
    options = parser.parse_args()
    try:
        if options.timeout <= 0 or options.minimum_samples <= 0:
            raise PlayableError("timeout and minimum sample count must be positive")
        profile = load_profile(Path(__file__).resolve().parent / "profile.json")
        identity = load_artifact_identity(
            options.manifest.expanduser().resolve(), profile
        )
        with SerialMonitor(options.port, options.show_logs) as monitor:
            monitor.hard_reset()
            samples = monitor.monitor(options.timeout, identity)
        final = validate_samples(samples, profile, options.minimum_samples)
        print(
            f"PASS bid={identity['build_id']} samples={len(samples)} "
            f"gametic={final['gametic']} frames={final['frames']} "
            f"fps={final['fps_milli'] / 1000:.3f} "
            f"tps={final['tps_milli'] / 1000:.3f} "
            f"render_us={final['render_us']} stage_us={final['stage_us']} "
            f"convert_us={final['convert_us']} "
            f"lcd_us={final['lcd_us']} skipped={final['skipped']} "
            f"stack_free={final['stack_free']} "
            f"lcd_stack_free={final['lcd_stack_free']} "
            f"internal_free={final['internal_free']} "
            f"psram_free={final['psram_free']}"
        )
        return 0
    except (PlayableError, ProfileError, OSError, termios.error) as error:
        print(f"error: {error}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    raise SystemExit(main())
