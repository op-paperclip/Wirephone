#!/usr/bin/env python3
"""Validate and serialize the frozen Retro-Go PrBoom benchmark profile."""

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
PROFILE_ID_RE = re.compile(r"[A-Z0-9_]{1,63}")
CHECKPOINT_TICS = (1, 93, 1000, 2500, 4000, 5026)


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


def _require_keys(value: Any, expected: set[str], label: str) -> None:
    if not isinstance(value, dict):
        raise ProfileError(f"{label} must be an object")
    actual = set(value)
    if actual != expected:
        raise ProfileError(
            f"{label} keys mismatch: missing={sorted(expected - actual)}, "
            f"unknown={sorted(actual - expected)}"
        )


def _positive_integer(value: Any, label: str) -> int:
    if not isinstance(value, int) or isinstance(value, bool) or value <= 0:
        raise ProfileError(f"invalid {label}")
    return value


def load_profile(path: Path) -> Profile:
    try:
        data = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as error:
        raise ProfileError(f"cannot read profile {path}: {error}") from error

    _require_keys(
        data,
        {"schema", "profile_id", "engine", "layout", "wad", "demo", "runtime"},
        "profile",
    )
    _require_keys(
        data["engine"],
        {
            "repository",
            "retro_go_commit",
            "retro_go_root_tree",
            "component_path",
            "upstream_component_tree",
            "filtered_vendor_tree",
            "version",
        },
        "engine",
    )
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
            "expected_commands",
            "expected_markers",
            "state_crc_format",
            "state_crc_format_name",
            "expected_state_crc32",
            "checkpoints",
        },
        "demo",
    )
    _require_keys(
        data["runtime"],
        {
            "minimum_tics_per_second",
            "framebuffer_bytes",
            "video",
            "audio",
            "network",
            "uart_baud",
            "cpu_frequency_mhz",
            "task_stack_bytes",
            "task_core",
            "task_priority",
            "minimum_stack_free_bytes",
            "minimum_internal_free_bytes",
            "minimum_internal_largest_bytes",
            "timing_capacity",
            "psram_allocation_policy",
        },
        "runtime",
    )

    if data["schema"] != 1:
        raise ProfileError("unsupported profile schema")
    if not isinstance(data["profile_id"], str) or not PROFILE_ID_RE.fullmatch(
        data["profile_id"]
    ):
        raise ProfileError("invalid profile_id")

    engine = data["engine"]
    if engine["repository"] != "https://github.com/ducalex/retro-go.git":
        raise ProfileError("unexpected engine repository")
    for key in (
        "retro_go_commit",
        "retro_go_root_tree",
        "upstream_component_tree",
        "filtered_vendor_tree",
    ):
        if not isinstance(engine[key], str) or not re.fullmatch(r"[0-9a-f]{40}", engine[key]):
            raise ProfileError(f"invalid engine identity: {key}")
    if engine["component_path"] != "prboom-go/components/prboom" or engine["version"] != "2.5.0":
        raise ProfileError("unexpected engine component/version")

    layout = data["layout"]
    for key in ("app_partition_address", "app_partition_size", "wad_address"):
        _positive_integer(layout[key], f"layout value: {key}")
    if layout["app_partition_address"] != 0x10000 or layout["app_partition_size"] != 0x640000:
        raise ProfileError("profile does not match the WiPhone app0 layout")
    if layout["wad_address"] != 0x200000 or layout["wad_address"] & 0xFFF:
        raise ProfileError("WAD address must be the frozen erase-sector-aligned address")

    wad = data["wad"]
    if wad["vfs_path"] != "/wad/doom1.wad":
        raise ProfileError("unexpected WAD VFS path")
    _positive_integer(wad["size"], "WAD size")
    if not isinstance(wad["sha256"], str) or not SHA256_RE.fullmatch(wad["sha256"]):
        raise ProfileError("invalid WAD SHA-256")
    app_end = layout["app_partition_address"] + layout["app_partition_size"]
    wad_end = layout["wad_address"] + wad["size"]
    if layout["wad_address"] <= layout["app_partition_address"] or wad_end > app_end:
        raise ProfileError("WAD range is outside app0")

    demo = data["demo"]
    if demo["name"] != "demo1":
        raise ProfileError("only DEMO1 is supported")
    _positive_integer(demo["size"], "demo size")
    if not isinstance(demo["sha256"], str) or not SHA256_RE.fullmatch(demo["sha256"]):
        raise ProfileError("invalid demo SHA-256")
    if not isinstance(demo["crc32"], str) or not CRC32_RE.fullmatch(demo["crc32"]):
        raise ProfileError("invalid demo CRC-32")
    if demo["expected_gametics"] != 5026 or demo["expected_commands"] != 5026:
        raise ProfileError("unexpected frozen gametic/command count")
    if demo["expected_markers"] != 1:
        raise ProfileError("unexpected frozen marker count")
    if demo["state_crc_format"] != 3 or demo["state_crc_format_name"] != "retro-go-prboom-2.5.0-canonical-v3":
        raise ProfileError("unsupported state CRC format")
    state_crc = demo["expected_state_crc32"]
    if state_crc is not None and (
        not isinstance(state_crc, str) or not CRC32_RE.fullmatch(state_crc)
    ):
        raise ProfileError("invalid expected state CRC-32")
    checkpoints = demo["checkpoints"]
    _require_keys(checkpoints, {str(tic) for tic in CHECKPOINT_TICS}, "checkpoints")
    for tic in CHECKPOINT_TICS:
        if not isinstance(checkpoints[str(tic)], str) or not CRC32_RE.fullmatch(
            checkpoints[str(tic)]
        ):
            raise ProfileError(f"invalid checkpoint CRC at tic {tic}")
    if state_crc is not None and checkpoints[str(CHECKPOINT_TICS[-1])] != state_crc:
        raise ProfileError("final checkpoint does not match expected state CRC")

    runtime = data["runtime"]
    if runtime["minimum_tics_per_second"] != 35:
        raise ProfileError("unexpected performance gate")
    if runtime["framebuffer_bytes"] != 0 or any(
        runtime[key] is not False for key in ("video", "audio", "network")
    ):
        raise ProfileError("target must be strictly headless")
    expected_runtime = {
        "uart_baud": 500000,
        "cpu_frequency_mhz": 240,
        "task_stack_bytes": 64 * 1024,
        "task_core": 1,
        "task_priority": 2,
        "minimum_stack_free_bytes": 4 * 1024,
        "minimum_internal_free_bytes": 16 * 1024,
        "minimum_internal_largest_bytes": 8 * 1024,
        "timing_capacity": 8192,
    }
    for key, expected in expected_runtime.items():
        if runtime[key] != expected:
            raise ProfileError(f"unexpected runtime contract: {key}")
    if runtime["psram_allocation_policy"] != "PRBOOM_DEDICATED_PSRAM_V1":
        raise ProfileError("unexpected PSRAM allocation policy")

    canonical = (
        json.dumps(data, ensure_ascii=True, separators=(",", ":"), sort_keys=True) + "\n"
    ).encode("ascii")
    return Profile(
        data=data,
        canonical=canonical,
        sha256=hashlib.sha256(canonical).hexdigest(),
        crc32=f"{zlib.crc32(canonical) & 0xFFFFFFFF:08X}",
    )


def render_c_header(profile: Profile, build_id: str, source_sha256: str) -> str:
    if re.fullmatch(r"PRBOOM-[0-9A-F]{16}", build_id) is None:
        raise ProfileError("invalid target build ID")
    if SHA256_RE.fullmatch(source_sha256) is None:
        raise ProfileError("invalid target source SHA-256")
    data = profile.data
    layout = data["layout"]
    wad = data["wad"]
    demo = data["demo"]
    runtime = data["runtime"]
    digest = bytes.fromhex(wad["sha256"])
    digest_lines = []
    for offset in range(0, len(digest), 8):
        digest_lines.append(
            "    " + ", ".join(f"0x{value:02X}" for value in digest[offset : offset + 8]) + ","
        )
    checkpoint_tics = ", ".join(f"{tic}u" for tic in CHECKPOINT_TICS)
    checkpoint_crcs = ", ".join(
        f"0x{demo['checkpoints'][str(tic)]}u" for tic in CHECKPOINT_TICS
    )
    state_crc = demo["expected_state_crc32"]

    return "\n".join(
        [
            "#pragma once",
            "",
            "#include <stdint.h>",
            "",
            f'#define WIPHONE_PRBOOM_PROFILE_ID "{data["profile_id"]}"',
            f"#define WIPHONE_PRBOOM_PROFILE_CRC32 0x{profile.crc32}u",
            f'#define WIPHONE_PRBOOM_BUILD_ID "{build_id}"',
            f'#define WIPHONE_PRBOOM_SOURCE_SHA256 "{source_sha256}"',
            f"#define WIPHONE_PRBOOM_APP_PARTITION_ADDRESS 0x{layout['app_partition_address']:08X}u",
            f"#define WIPHONE_PRBOOM_APP_PARTITION_SIZE 0x{layout['app_partition_size']:08X}u",
            f"#define WIPHONE_PRBOOM_WAD_ADDRESS 0x{layout['wad_address']:08X}u",
            f'#define WIPHONE_PRBOOM_WAD_VFS_PATH "{wad["vfs_path"]}"',
            f"#define WIPHONE_PRBOOM_WAD_SIZE {wad['size']}u",
            f"#define WIPHONE_PRBOOM_EXPECTED_GAMETICS {demo['expected_gametics']}u",
            f"#define WIPHONE_PRBOOM_EXPECTED_COMMANDS {demo['expected_commands']}u",
            f"#define WIPHONE_PRBOOM_EXPECTED_MARKERS {demo['expected_markers']}u",
            f"#define WIPHONE_PRBOOM_STATE_CRC_FORMAT {demo['state_crc_format']}u",
            f"#define WIPHONE_PRBOOM_EXPECTED_STATE_CRC_VALID {1 if state_crc else 0}",
            f"#define WIPHONE_PRBOOM_EXPECTED_STATE_CRC32 0x{state_crc or '00000000'}u",
            f"#define WIPHONE_PRBOOM_MINIMUM_TICS_PER_SECOND {runtime['minimum_tics_per_second']}u",
            f"#define WIPHONE_PRBOOM_UART_BAUD {runtime['uart_baud']}u",
            f"#define WIPHONE_PRBOOM_CPU_FREQUENCY_MHZ {runtime['cpu_frequency_mhz']}u",
            f"#define WIPHONE_PRBOOM_TASK_STACK_BYTES {runtime['task_stack_bytes']}u",
            f"#define WIPHONE_PRBOOM_TASK_CORE {runtime['task_core']}",
            f"#define WIPHONE_PRBOOM_TASK_PRIORITY {runtime['task_priority']}u",
            f"#define WIPHONE_PRBOOM_MINIMUM_STACK_FREE_BYTES {runtime['minimum_stack_free_bytes']}u",
            f"#define WIPHONE_PRBOOM_MINIMUM_INTERNAL_FREE_BYTES {runtime['minimum_internal_free_bytes']}u",
            f"#define WIPHONE_PRBOOM_MINIMUM_INTERNAL_LARGEST_BYTES {runtime['minimum_internal_largest_bytes']}u",
            f"#define WIPHONE_PRBOOM_TIMING_CAPACITY {runtime['timing_capacity']}u",
            f'#define WIPHONE_PRBOOM_PSRAM_POLICY "{runtime["psram_allocation_policy"]}"',
            "",
            f"#define WIPHONE_PRBOOM_CHECKPOINT_COUNT {len(CHECKPOINT_TICS)}u",
            "static const uint32_t WIPHONE_PRBOOM_CHECKPOINT_TICS[WIPHONE_PRBOOM_CHECKPOINT_COUNT] = {",
            f"    {checkpoint_tics}",
            "};",
            "static const uint32_t WIPHONE_PRBOOM_CHECKPOINT_CRC32[WIPHONE_PRBOOM_CHECKPOINT_COUNT] = {",
            f"    {checkpoint_crcs}",
            "};",
            "static const uint8_t WIPHONE_PRBOOM_WAD_SHA256[32] = {",
            *digest_lines,
            "};",
            "",
        ]
    )
