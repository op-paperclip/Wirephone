#!/usr/bin/env python3
"""Build and optionally run the pinned headless Retro-Go PrBoom host."""

from __future__ import annotations

import argparse
import hashlib
import json
import math
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import zlib
from pathlib import Path
from typing import Any

from profile_tools import ProfileError, load_profile as load_validated_profile

SOURCE_DATE_EPOCH = "1768847964"
ENGINE_SOURCES = (
    "am_map.c", "d_client.c", "d_deh.c", "d_items.c", "d_main.c",
    "doomdef.c", "doomstat.c", "dstrings.c", "f_finale.c", "f_wipe.c",
    "g_game.c", "hu_lib.c", "hu_stuff.c", "info.c", "lprintf.c",
    "m_argv.c", "m_bbox.c", "m_cheat.c", "m_menu.c", "m_misc.c",
    "m_random.c", "p_ceilng.c", "p_doors.c", "p_enemy.c", "p_floor.c",
    "p_genlin.c", "p_inter.c", "p_lights.c", "p_map.c", "p_maputl.c",
    "p_mobj.c", "p_plats.c", "p_pspr.c", "p_saveg.c", "p_setup.c",
    "p_sight.c", "p_spec.c", "p_switch.c", "p_telept.c", "p_tick.c",
    "p_user.c", "r_bsp.c", "r_data.c", "r_demo.c", "r_draw.c",
    "r_filter.c", "r_fps.c", "r_main.c", "r_patch.c", "r_plane.c",
    "r_segs.c", "r_sky.c", "r_things.c", "s_sound.c", "sounds.c",
    "st_lib.c", "st_stuff.c", "tables.c", "v_video.c", "version.c",
    "w_wad.c", "wi_stuff.c", "z_zone.c",
)
SHARED_SOURCES = ("d_bench.c", "d_bench_state.c")
C_FLAGS = (
    "-std=gnu99",
    "-O2",
    "-fno-common",
    "-fsigned-char",
    "-fwrapv",
    "-fno-strict-overflow",
    "-ffunction-sections",
    "-fdata-sections",
    "-Wno-pointer-to-int-cast",
    "-Wno-int-to-pointer-cast",
    "-frandom-seed=WIPHONE_RETRO_GO_PRBOOM_DEMO1_V1",
    "-DHAVE_CONFIG_H",
    "-DWIPHONE_PRBOOM_BENCHMARK",
)
RESULT_KEYS = (
    "status", "error", "gametics", "commands", "marker", "g_tickers",
    "p_tickers", "elapsed_us",
    "tics_per_second", "state_crc_format", "state_crc", "checkpoints",
    "samples", "sum_us", "min_us", "p50_us", "p95_us", "p99_us",
    "max_us", "framebuffer_bytes", "video", "audio", "network",
)
DECIMAL_FIELDS = {
    "gametics", "commands", "marker", "g_tickers", "p_tickers", "elapsed_us",
    "state_crc_format",
    "samples", "sum_us", "min_us", "p50_us", "p95_us", "p99_us",
    "max_us", "framebuffer_bytes", "video", "audio", "network",
}
CRC_RE = re.compile(r"^[0-9A-F]{8}$")
DECIMAL_RE = re.compile(r"^(0|[1-9][0-9]*)$")


class BuildError(RuntimeError):
    pass


def sha256_file(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as source:
        for chunk in iter(lambda: source.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def load_profile(path: Path) -> tuple[dict[str, Any], str]:
    profile = load_validated_profile(path)
    return profile.data, profile.sha256


def validate_wad(path: Path, profile: dict[str, Any]) -> dict[str, Any]:
    if not path.is_file():
        raise BuildError(f"IWAD not found: {path}")
    expected_wad = profile["wad"]
    if (path.stat().st_size != expected_wad["size"]
            or sha256_file(path) != expected_wad["sha256"]):
        raise BuildError("external IWAD size or SHA-256 does not match profile")

    with path.open("rb") as source:
        header = source.read(12)
        if len(header) != 12 or header[:4] != b"IWAD":
            raise BuildError("invalid IWAD header")
        lump_count, directory_offset = struct.unpack("<II", header[4:])
        wad_size = expected_wad["size"]
        if directory_offset > wad_size or lump_count > (wad_size - directory_offset) // 16:
            raise BuildError("invalid IWAD directory bounds")
        source.seek(directory_offset)
        demo_entry: tuple[int, int] | None = None
        for _ in range(lump_count):
            entry = source.read(16)
            if len(entry) != 16:
                raise BuildError("truncated IWAD directory")
            offset, size = struct.unpack("<II", entry[:8])
            if offset > wad_size or size > wad_size - offset:
                raise BuildError("invalid IWAD lump bounds")
            if entry[8:16].rstrip(b"\0").upper() == b"DEMO1":
                if demo_entry is not None:
                    raise BuildError("duplicate DEMO1 lump")
                demo_entry = (offset, size)
        if demo_entry is None:
            raise BuildError("DEMO1 lump not found")
        source.seek(demo_entry[0])
        demo = source.read(demo_entry[1])

    expected_demo = profile["demo"]
    demo_sha256 = hashlib.sha256(demo).hexdigest()
    demo_crc32 = f"{zlib.crc32(demo) & 0xFFFFFFFF:08X}"
    if (len(demo) != expected_demo["size"]
            or demo_sha256 != expected_demo["sha256"]
            or demo_crc32 != expected_demo["crc32"]):
        raise BuildError("DEMO1 identity does not match profile")
    if len(demo) != 13 + expected_demo["expected_commands"] * 4 + 1:
        raise BuildError("DEMO1 is not the pinned 13+commands*4+marker stream")
    if demo[-1] != 0x80:
        raise BuildError("DEMO1 terminal marker mismatch")

    return {
        "demo_crc32": demo_crc32,
        "demo_sha256": demo_sha256,
        "demo_size": len(demo),
        "wad_sha256": expected_wad["sha256"],
        "wad_size": expected_wad["size"],
    }


def parse_checkpoints(value: str) -> dict[str, str]:
    checkpoints: dict[str, str] = {}
    for token in value.split(";"):
        if ":" not in token:
            raise BuildError("malformed checkpoint token")
        tic, crc = token.split(":", 1)
        if not DECIMAL_RE.fullmatch(tic) or not CRC_RE.fullmatch(crc):
            raise BuildError("malformed checkpoint value")
        if tic in checkpoints:
            raise BuildError("duplicate checkpoint tic")
        checkpoints[tic] = crc
    return checkpoints


def parse_result(stdout: str, profile: dict[str, Any]) -> dict[str, Any]:
    lines = [line for line in stdout.splitlines() if line.startswith("PRBOOM_BENCH,")]
    if len(lines) != 1:
        raise BuildError(f"expected one final benchmark line, got {len(lines)}")
    tokens = lines[0].split(",")
    if tokens[:2] != ["PRBOOM_BENCH", "V1"]:
        raise BuildError("benchmark result prefix/version mismatch")

    fields: dict[str, str] = {}
    order: list[str] = []
    for token in tokens[2:]:
        if token.count("=") != 1:
            raise BuildError("malformed benchmark result token")
        key, value = token.split("=", 1)
        if key in fields:
            raise BuildError(f"duplicate benchmark result key: {key}")
        fields[key] = value
        order.append(key)
    if tuple(order) != RESULT_KEYS:
        raise BuildError("benchmark result keys/order do not match V1 contract")
    for key in DECIMAL_FIELDS:
        if not DECIMAL_RE.fullmatch(fields[key]):
            raise BuildError(f"invalid decimal field: {key}")
    if not CRC_RE.fullmatch(fields["state_crc"]):
        raise BuildError("invalid state CRC")
    try:
        tics_per_second = float(fields["tics_per_second"])
    except ValueError as error:
        raise BuildError("invalid tics_per_second") from error
    if not math.isfinite(tics_per_second) or tics_per_second <= 0:
        raise BuildError("invalid tics_per_second")

    if fields["status"] != "PASS" or fields["error"] != "-":
        raise BuildError(f"host benchmark failed: {fields['error']}")
    numbers = {key: int(fields[key]) for key in DECIMAL_FIELDS}
    demo = profile["demo"]
    runtime = profile["runtime"]
    if numbers["gametics"] != demo["expected_gametics"]:
        raise BuildError("unexpected gametic count")
    if numbers["commands"] != demo["expected_commands"]:
        raise BuildError("unexpected command count")
    if numbers["marker"] != demo["expected_markers"]:
        raise BuildError("unexpected marker count")
    if numbers["g_tickers"] != demo["expected_gametics"]:
        raise BuildError("unexpected G_Ticker count")
    if numbers["p_tickers"] != demo["expected_gametics"]:
        raise BuildError("unexpected P_Ticker count")
    if numbers["samples"] != numbers["gametics"]:
        raise BuildError("timing sample count mismatch")
    if numbers["elapsed_us"] == 0 or numbers["sum_us"] != numbers["elapsed_us"]:
        raise BuildError("timing sum contract mismatch")
    percentiles = [numbers[key] for key in ("min_us", "p50_us", "p95_us", "p99_us", "max_us")]
    if percentiles != sorted(percentiles):
        raise BuildError("timing percentiles are not monotonic")
    if percentiles[-1] == 0 or numbers["sum_us"] < percentiles[-1]:
        raise BuildError("timing distribution is inconsistent with sum")
    calculated_tps = numbers["gametics"] * 1_000_000.0 / numbers["elapsed_us"]
    if abs(calculated_tps - tics_per_second) > 0.001:
        raise BuildError("tics_per_second is inconsistent with elapsed_us")
    if tics_per_second < runtime["minimum_tics_per_second"]:
        raise BuildError("host result is below minimum tics per second")
    if numbers["state_crc_format"] != demo["state_crc_format"]:
        raise BuildError("state CRC format mismatch")
    if fields["state_crc"] != demo["expected_state_crc32"]:
        raise BuildError("state CRC does not match frozen profile")
    checkpoints = parse_checkpoints(fields["checkpoints"])
    if checkpoints != demo["checkpoints"]:
        raise BuildError("state checkpoints do not match frozen profile")
    expected_runtime = {
        "framebuffer_bytes": runtime["framebuffer_bytes"],
        "video": int(runtime["video"]),
        "audio": int(runtime["audio"]),
        "network": int(runtime["network"]),
    }
    for key, expected in expected_runtime.items():
        if numbers[key] != expected:
            raise BuildError(f"disabled subsystem contract mismatch: {key}")

    return {
        "checkpoints": checkpoints,
        "elapsed_us": numbers["elapsed_us"],
        "gametics": numbers["gametics"],
        "state_crc32": fields["state_crc"],
        "tic_us": dict(zip(("min", "p50", "p95", "p99", "max"), percentiles)),
        "tics_per_second": fields["tics_per_second"],
    }


def compile_host(tool_root: Path, engine: Path, cc: str, binary: Path,
                 temporary: Path, sanitizers: bool) -> tuple[list[str], list[str]]:
    missing = [name for name in ENGINE_SOURCES if not (engine / name).is_file()]
    if missing:
        raise BuildError("missing staged engine sources: " + ", ".join(missing))
    flags = list(C_FLAGS)
    if sanitizers:
        flags = [flag for flag in flags if flag != "-O2"]
        flags.extend(("-O1", "-fno-omit-frame-pointer", "-fsanitize=address,undefined"))
    flags.extend((
        f"-ffile-prefix-map={temporary}=.",
        f"-ffile-prefix-map={tool_root}=tools/prboom",
    ))
    sources = [f"engine/{name}" for name in ENGINE_SOURCES]
    sources.extend(os.fspath(tool_root / "shared" / name) for name in SHARED_SOURCES)
    sources.append(os.fspath(tool_root / "host" / "platform_host.c"))
    command = [
        cc,
        *flags,
        "-I", "engine",
        "-I", os.fspath(tool_root / "shared"),
        *sources,
        "-Wl,--gc-sections",
        "-Wl,--build-id=none",
        "-lm",
        "-o", os.fspath(binary),
    ]
    environment = os.environ.copy()
    environment["SOURCE_DATE_EPOCH"] = SOURCE_DATE_EPOCH
    subprocess.run(command, cwd=temporary, env=environment, check=True)
    def normalize(token: str) -> str:
        return (
            token.replace(os.fspath(temporary), "<STAGING>")
            .replace(os.fspath(binary.parent), "<OUTPUT>")
            .replace(os.fspath(tool_root), "tools/prboom")
        )

    normalized_flags = [normalize(token) for token in flags]
    normalized_command = [normalize(token) for token in command]
    return normalized_flags, normalized_command


def parse_arguments() -> argparse.Namespace:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", required=True, type=Path)
    parser.add_argument("--cc", default="cc")
    parser.add_argument("--wad", type=Path)
    parser.add_argument("--runs", type=int, default=0)
    parser.add_argument("--sanitizers", action="store_true")
    return parser.parse_args()


def main() -> int:
    publish_root: Path | None = None
    try:
        options = parse_arguments()
        if options.runs < 0 or options.runs > 20:
            raise BuildError("--runs must be between 0 and 20")
        if options.runs and options.wad is None:
            raise BuildError("--runs requires --wad")

        tool_root = Path(__file__).resolve().parent
        repository = tool_root.parents[1]
        output = options.output.expanduser().resolve()
        if output.exists():
            raise BuildError(f"output already exists: {output}")
        try:
            output.relative_to(repository)
        except ValueError:
            pass
        else:
            raise BuildError("output must be outside the WiPhone repository")

        profile, profile_sha256 = load_profile(tool_root / "profile.json")
        wad = options.wad.expanduser().resolve() if options.wad else None
        wad_metadata = validate_wad(wad, profile) if wad else None

        output.parent.mkdir(parents=True, exist_ok=True)
        publish_root = Path(tempfile.mkdtemp(prefix=f".{output.name}-", dir=output.parent))
        artifact = publish_root / "artifact"
        artifact.mkdir()
        binary_name = "prboom-headless-sanitized" if options.sanitizers else "prboom-headless"
        binary = artifact / binary_name

        with tempfile.TemporaryDirectory(prefix="prboom-host-") as temporary_name:
            temporary = Path(temporary_name)
            engine = temporary / "engine"
            subprocess.run(
                [sys.executable, os.fspath(tool_root / "prepare_engine.py"), os.fspath(engine)],
                check=True,
            )
            flags, normalized_command = compile_host(
                tool_root, engine, options.cc, binary, temporary, options.sanitizers
            )

            results: list[dict[str, Any]] = []
            for _ in range(options.runs):
                run_directory = temporary / f"run-{len(results) + 1}"
                run_directory.mkdir()
                command = [
                    os.fspath(binary),
                    "-iwad", os.fspath(wad),
                    "-timedemo", "demo1",
                    "-nodraw", "-noblit", "-nosound",
                    "-config", "/dev/null",
                ]
                environment = os.environ.copy()
                if options.sanitizers:
                    environment.setdefault("ASAN_OPTIONS", "detect_leaks=0")
                    environment.setdefault("UBSAN_OPTIONS", "halt_on_error=1")
                completed = subprocess.run(
                    command,
                    cwd=run_directory,
                    env=environment,
                    check=False,
                    capture_output=True,
                    text=True,
                    timeout=180,
                )
                if completed.returncode != 0:
                    raise BuildError(
                        f"host benchmark exited {completed.returncode}: {completed.stderr.strip()}"
                    )
                if completed.stderr:
                    raise BuildError("host benchmark wrote to stderr")
                results.append(parse_result(completed.stdout, profile))
            if results:
                identities = {
                    (
                        result["state_crc32"],
                        tuple(result["checkpoints"].items()),
                    )
                    for result in results
                }
                if len(identities) != 1:
                    raise BuildError("host runs produced different canonical states")

        manifest = {
            "binary": {
                "path": binary.name,
                "sha256": sha256_file(binary),
                "size": binary.stat().st_size,
            },
            "build_command": normalized_command,
            "compile_flags": flags,
            "engine": profile["engine"],
            "profile": {
                "id": profile["profile_id"],
                "sha256": profile_sha256,
            },
            "results": results,
            "sanitizers": options.sanitizers,
            "schema": 1,
            "source_date_epoch": int(SOURCE_DATE_EPOCH),
            "wad": wad_metadata,
        }
        (artifact / "build-manifest.json").write_text(
            json.dumps(manifest, indent=2, sort_keys=True) + "\n", encoding="ascii"
        )
        artifact.rename(output)
        shutil.rmtree(publish_root)
        publish_root = None

        print(f"host -> {output}")
        if results:
            print(
                f"runs={len(results)} gametics={results[0]['gametics']} "
                f"state_crc={results[0]['state_crc32']}"
            )
        return 0
    except (
        BuildError,
        ProfileError,
        OSError,
        subprocess.CalledProcessError,
        subprocess.TimeoutExpired,
        ValueError,
        KeyError,
        json.JSONDecodeError,
    ) as error:
        print(f"error: {error}", file=sys.stderr)
        return 2
    finally:
        if publish_root is not None:
            shutil.rmtree(publish_root, ignore_errors=True)


if __name__ == "__main__":
    raise SystemExit(main())
