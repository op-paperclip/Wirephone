#!/usr/bin/env python3
"""Validate and serialize the FPDoom benchmark profile."""

from __future__ import annotations

import hashlib
import json
import re
import zlib
from dataclasses import dataclass
from pathlib import Path
from typing import Any

SHA256_RE = re.compile(r"[0-9a-f]{64}")
CRC32_RE = re.compile(r"[0-9A-F]{8}")


class ProfileError(ValueError):
    pass


@dataclass(frozen=True)
class Profile:
    data: dict[str, Any]
    canonical: bytes
    sha256: str
    crc32: str

    @property
    def is_frozen(self) -> bool:
        return self.data["demo"]["expected_state_crc32"] is not None


def _require_keys(value: dict[str, Any], expected: set[str], label: str) -> None:
    actual = set(value)
    if actual != expected:
        missing = sorted(expected - actual)
        unknown = sorted(actual - expected)
        raise ProfileError(f"{label} keys mismatch: missing={missing}, unknown={unknown}")


def load_profile(path: Path) -> Profile:
    try:
        data = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as error:
        raise ProfileError(f"cannot read profile {path}: {error}") from error
    if not isinstance(data, dict):
        raise ProfileError("profile root must be an object")

    _require_keys(
        data,
        {"schema", "profile_id", "engine", "layout", "wad", "demo", "runtime"},
        "profile",
    )
    _require_keys(data["engine"], {"id_doom_commit", "fpdoom_commit"}, "engine")
    _require_keys(
        data["layout"],
        {"app_partition_address", "app_partition_size", "wad_address"},
        "layout",
    )
    _require_keys(data["wad"], {"vfs_path", "size", "sha256"}, "wad")
    _require_keys(
        data["demo"],
        {
            "name",
            "size",
            "sha256",
            "crc32",
            "expected_gametics",
            "state_crc_format",
            "expected_state_crc32",
        },
        "demo",
    )
    _require_keys(
        data["runtime"],
        {
            "zone_bytes",
            "minimum_tics_per_second",
            "video",
            "audio",
            "network",
        },
        "runtime",
    )

    if data["schema"] != 1:
        raise ProfileError("unsupported profile schema")
    if not isinstance(data["profile_id"], str) or not re.fullmatch(
        r"[A-Z0-9_]{1,63}", data["profile_id"]
    ):
        raise ProfileError("profile_id must use 1-63 uppercase identifier characters")
    for key in ("id_doom_commit", "fpdoom_commit"):
        value = data["engine"][key]
        if not isinstance(value, str) or not re.fullmatch(r"[0-9a-f]{40}", value):
            raise ProfileError(f"invalid engine commit: {key}")

    layout = data["layout"]
    for key in ("app_partition_address", "app_partition_size", "wad_address"):
        if not isinstance(layout[key], int) or layout[key] < 0:
            raise ProfileError(f"invalid layout value: {key}")
    if layout["app_partition_address"] != 0x10000 or layout["app_partition_size"] != 0x640000:
        raise ProfileError("profile does not match the WiPhone app0 layout")
    if layout["wad_address"] & 0xFFF:
        raise ProfileError("WAD address must be erase-sector aligned")

    wad = data["wad"]
    if wad["vfs_path"] != "/wad/doom1.wad":
        raise ProfileError("unexpected WAD VFS path")
    if not isinstance(wad["size"], int) or wad["size"] <= 12:
        raise ProfileError("invalid WAD size")
    if not isinstance(wad["sha256"], str) or not SHA256_RE.fullmatch(wad["sha256"]):
        raise ProfileError("invalid WAD SHA-256")

    app_end = layout["app_partition_address"] + layout["app_partition_size"]
    wad_end = layout["wad_address"] + wad["size"]
    if layout["wad_address"] < layout["app_partition_address"] or wad_end > app_end:
        raise ProfileError("WAD range is outside app0")

    demo = data["demo"]
    if demo["name"] != "demo1":
        raise ProfileError("only DEMO1 is supported")
    if not isinstance(demo["size"], int) or demo["size"] <= 0:
        raise ProfileError("invalid demo size")
    if not isinstance(demo["sha256"], str) or not SHA256_RE.fullmatch(demo["sha256"]):
        raise ProfileError("invalid demo SHA-256")
    if not isinstance(demo["crc32"], str) or not CRC32_RE.fullmatch(demo["crc32"]):
        raise ProfileError("invalid demo CRC-32")
    if not isinstance(demo["expected_gametics"], int) or demo["expected_gametics"] <= 0:
        raise ProfileError("invalid expected gametic count")
    if demo["state_crc_format"] != 2:
        raise ProfileError("unsupported state CRC format")
    state_crc = demo["expected_state_crc32"]
    if state_crc is not None and (
        not isinstance(state_crc, str) or not CRC32_RE.fullmatch(state_crc)
    ):
        raise ProfileError("invalid expected state CRC-32")

    runtime = data["runtime"]
    if runtime["zone_bytes"] != 3 * 1024 * 1024:
        raise ProfileError("FPDoom profile requires a 3 MiB zone")
    if not isinstance(runtime["minimum_tics_per_second"], int) or runtime[
        "minimum_tics_per_second"
    ] <= 0:
        raise ProfileError("invalid performance gate")
    if any(runtime[key] is not False for key in ("video", "audio", "network")):
        raise ProfileError("headless profile must disable video, audio, and network")

    canonical = (
        json.dumps(data, ensure_ascii=True, separators=(",", ":"), sort_keys=True) + "\n"
    ).encode("ascii")
    return Profile(
        data=data,
        canonical=canonical,
        sha256=hashlib.sha256(canonical).hexdigest(),
        crc32=f"{zlib.crc32(canonical) & 0xFFFFFFFF:08X}",
    )


def render_c_header(profile: Profile) -> str:
    data = profile.data
    layout = data["layout"]
    wad = data["wad"]
    demo = data["demo"]
    runtime = data["runtime"]
    state_crc = demo["expected_state_crc32"]
    digest = bytes.fromhex(wad["sha256"])
    digest_lines = []
    for offset in range(0, len(digest), 8):
        values = ", ".join(f"0x{value:02X}" for value in digest[offset : offset + 8])
        digest_lines.append(f"    {values},")

    return "\n".join(
        [
            "#pragma once",
            "",
            "#include <stdint.h>",
            "",
            f'#define WIPHONE_DOOM_PROFILE_ID "{data["profile_id"]}"',
            f"#define WIPHONE_DOOM_PROFILE_CRC32 0x{profile.crc32}u",
            f"#define WIPHONE_DOOM_APP_PARTITION_ADDRESS 0x{layout['app_partition_address']:08X}u",
            f"#define WIPHONE_DOOM_APP_PARTITION_SIZE 0x{layout['app_partition_size']:08X}u",
            f"#define WIPHONE_DOOM_WAD_ADDRESS 0x{layout['wad_address']:08X}u",
            f"#define WIPHONE_DOOM_WAD_SIZE {wad['size']}u",
            f"#define WIPHONE_DOOM_ZONE_BYTES {runtime['zone_bytes']}u",
            f"#define WIPHONE_DOOM_MINIMUM_TICS_PER_SECOND {runtime['minimum_tics_per_second']}u",
            f"#define WIPHONE_DOOM_EXPECTED_GAMETICS {demo['expected_gametics']}u",
            f"#define WIPHONE_DOOM_STATE_CRC_FORMAT {demo['state_crc_format']}u",
            f"#define WIPHONE_DOOM_EXPECTED_STATE_CRC_VALID {1 if state_crc else 0}",
            f"#define WIPHONE_DOOM_EXPECTED_STATE_CRC32 0x{state_crc or '00000000'}u",
            "",
            "static const uint8_t WIPHONE_DOOM_WAD_SHA256[32] = {",
            *digest_lines,
            "};",
            "",
        ]
    )
