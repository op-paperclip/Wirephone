#!/usr/bin/env python3
"""Build and optionally run the pinned headless FPDoom host reference."""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import zlib
from pathlib import Path
from typing import Any

from profile_tools import Profile, ProfileError, load_profile

C_FLAGS = (
    "-std=gnu99",
    "-Os",
    "-fno-common",
    "-fsigned-char",
    "-fwrapv",
    "-fno-strict-overflow",
    "-ffunction-sections",
    "-fdata-sections",
    "-DWIPHONE_HEADLESS_BENCHMARK",
    "-DNORMALUNIX",
    "-DLINUX",
    "-DEMBEDDED",
    "-DNORANGECHECKING",
)
EXCLUDED_ENGINE_SOURCES = {"i_main.c", "i_system.c", "i_video.c"}


class BuildError(RuntimeError):
    pass


def sha256_file(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as source:
        for chunk in iter(lambda: source.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def copy_shared(tool_root: Path, engine: Path) -> None:
    for name in ("d_bench.c", "d_bench.h", "d_bench_state.c", "d_bench_state.h"):
        source = tool_root / "shared" / name
        if not source.is_file():
            raise BuildError(f"missing shared benchmark source: {name}")
        shutil.copy2(source, engine / name)


def validate_wad(path: Path, profile: Profile) -> dict[str, Any]:
    if not path.is_file():
        raise BuildError(f"IWAD not found: {path}")
    wad = profile.data["wad"]
    if path.stat().st_size != wad["size"] or sha256_file(path) != wad["sha256"]:
        raise BuildError("private IWAD size or SHA-256 does not match profile")

    with path.open("rb") as source:
        header = source.read(12)
        if len(header) != 12 or header[:4] != b"IWAD":
            raise BuildError("invalid IWAD header")
        lump_count, directory_offset = struct.unpack("<II", header[4:])
        if directory_offset > wad["size"] or lump_count > (wad["size"] - directory_offset) // 16:
            raise BuildError("invalid IWAD directory bounds")
        source.seek(directory_offset)
        demo_entry = None
        for _ in range(lump_count):
            entry = source.read(16)
            offset, size = struct.unpack("<II", entry[:8])
            if offset > wad["size"] or size > wad["size"] - offset:
                raise BuildError("invalid IWAD lump bounds")
            if entry[8:16].rstrip(b"\0").upper() == b"DEMO1":
                if demo_entry is not None:
                    raise BuildError("duplicate DEMO1 lump")
                demo_entry = (offset, size)
        if demo_entry is None:
            raise BuildError("DEMO1 lump not found")
        source.seek(demo_entry[0])
        demo = source.read(demo_entry[1])

    expected_demo = profile.data["demo"]
    demo_sha = hashlib.sha256(demo).hexdigest()
    demo_crc = f"{zlib.crc32(demo) & 0xFFFFFFFF:08X}"
    if (
        len(demo) != expected_demo["size"]
        or demo_sha != expected_demo["sha256"]
        or demo_crc != expected_demo["crc32"]
    ):
        raise BuildError("DEMO1 identity does not match profile")
    return {
        "demo_crc32": demo_crc,
        "demo_sha256": demo_sha,
        "demo_size": len(demo),
        "wad_sha256": wad["sha256"],
        "wad_size": wad["size"],
    }


def parse_result(stdout: str, profile: Profile) -> dict[str, Any]:
    lines = [line for line in stdout.splitlines() if line.startswith("FPDOOM_BENCH,V1,")]
    if len(lines) != 1:
        raise BuildError(f"expected one final benchmark line, got {len(lines)}")
    fields: dict[str, str] = {}
    for token in lines[0].split(",")[2:]:
        if "=" not in token:
            raise BuildError("malformed benchmark result token")
        key, value = token.split("=", 1)
        if key in fields:
            raise BuildError(f"duplicate benchmark result key: {key}")
        fields[key] = value

    required = {
        "status", "error", "gametics", "elapsed_us", "tics_per_second",
        "state_crc", "samples", "sum_us", "min_us", "p50_us", "p95_us",
        "p99_us", "max_us", "zone_bytes", "framebuffer_bytes",
    }
    if set(fields) != required:
        raise BuildError("benchmark result keys do not match V1 contract")
    if fields["status"] != "PASS" or fields["error"] != "-":
        raise BuildError(f"host benchmark failed: {fields['error']}")

    gametics = int(fields["gametics"])
    elapsed = int(fields["elapsed_us"])
    samples = int(fields["samples"])
    total = int(fields["sum_us"])
    state_crc = fields["state_crc"]
    if gametics != profile.data["demo"]["expected_gametics"]:
        raise BuildError(f"unexpected gametic count: {gametics}")
    if samples != gametics or total != elapsed:
        raise BuildError("timing sample contract mismatch")
    if fields["zone_bytes"] != str(profile.data["runtime"]["zone_bytes"]):
        raise BuildError("zone size mismatch")
    if fields["framebuffer_bytes"] != "0":
        raise BuildError("headless build allocated a framebuffer")
    if profile.is_frozen and state_crc != profile.data["demo"]["expected_state_crc32"]:
        raise BuildError("state CRC does not match frozen profile")

    return {
        "elapsed_us": elapsed,
        "gametics": gametics,
        "samples": samples,
        "state_crc32": state_crc,
        "tic_us": {
            key: int(fields[key])
            for key in ("min_us", "p50_us", "p95_us", "p99_us", "max_us")
        },
        "tics_per_second": fields["tics_per_second"],
    }


def build(tool_root: Path, cc: str, binary: Path, map_path: Path, temporary: Path) -> None:
    engine = temporary / "engine"
    subprocess.run(
        [sys.executable, str(tool_root / "prepare_engine.py"), str(engine)],
        check=True,
    )
    copy_shared(tool_root, engine)
    sources = [
        path
        for path in sorted(engine.glob("*.c"))
        if path.name not in EXCLUDED_ENGINE_SOURCES
    ]
    command = [
        cc,
        *C_FLAGS,
        "-I",
        os.fspath(engine),
        *(os.fspath(path) for path in sources),
        os.fspath(tool_root / "host" / "platform_host.c"),
        "-Wl,--gc-sections",
        f"-Wl,-Map,{map_path}",
        "-lm",
        "-o",
        os.fspath(binary),
    ]
    subprocess.run(command, check=True)


def parse_arguments() -> argparse.Namespace:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", required=True, type=Path)
    parser.add_argument("--cc", default="cc")
    parser.add_argument("--run", action="store_true")
    parser.add_argument("--wad", type=Path)
    return parser.parse_args()


def main() -> int:
    try:
        options = parse_arguments()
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
        if options.run and not options.wad:
            raise BuildError("--run requires --wad")

        profile = load_profile(tool_root / "profile.json")
        wad_metadata = (
            validate_wad(options.wad.expanduser().resolve(), profile)
            if options.wad
            else None
        )
        output.mkdir(parents=True)
        binary = output / "fpdoom-headless"
        map_path = output / "fpdoom-headless.map"
        with tempfile.TemporaryDirectory(prefix="fpdoom-host-") as temporary_name:
            temporary = Path(temporary_name)
            build(tool_root, options.cc, binary, map_path, temporary)
            result = None
            if options.run:
                run_directory = temporary / "run"
                run_directory.mkdir()
                (run_directory / "doom1.wad").symlink_to(options.wad.expanduser().resolve())
                completed = subprocess.run(
                    [os.fspath(binary), "-timedemo", "demo1", "-nodraw", "-nosound"],
                    cwd=run_directory,
                    check=False,
                    capture_output=True,
                    text=True,
                    timeout=180,
                )
                if completed.returncode != 0:
                    raise BuildError(
                        f"host benchmark exited {completed.returncode}: {completed.stderr.strip()}"
                    )
                result = parse_result(completed.stdout, profile)

        manifest = {
            "binary": {
                "path": binary.name,
                "sha256": sha256_file(binary),
                "size": binary.stat().st_size,
            },
            "compile_flags": list(C_FLAGS),
            "engine": profile.data["engine"],
            "profile": {
                "crc32": profile.crc32,
                "frozen": profile.is_frozen,
                "id": profile.data["profile_id"],
                "sha256": profile.sha256,
            },
            "result": result,
            "schema": 1,
            "wad": wad_metadata,
        }
        (output / "build-manifest.json").write_text(
            json.dumps(manifest, indent=2, sort_keys=True) + "\n", encoding="ascii"
        )
        print(f"host -> {output}")
        if result:
            print(
                f"gametics={result['gametics']} state_crc={result['state_crc32']} "
                f"tics_per_second={result['tics_per_second']}"
            )
        return 0
    except (
        BuildError,
        ProfileError,
        OSError,
        subprocess.CalledProcessError,
        subprocess.TimeoutExpired,
        ValueError,
    ) as error:
        print(f"error: {error}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    raise SystemExit(main())
