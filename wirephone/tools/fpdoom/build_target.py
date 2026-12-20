#!/usr/bin/env python3
"""Build the standalone WiPhone FPDoom app0 image without copying the IWAD."""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path
from typing import Any, Iterable

from profile_tools import Profile, ProfileError, load_profile, render_c_header

FQBN = (
    "esp32:esp32:esp32wrover:"
    "FlashFreq=80,FlashMode=dio,PartitionScheme=default,DebugLevel=none"
)
EXCLUDED_ENGINE_SOURCES = {"i_main.c", "i_system.c", "i_video.c"}
C_FLAGS = (
    "-DWIPHONE_HEADLESS_BENCHMARK -DWIPHONE_ESP32_TARGET "
    "-DNORMALUNIX -DLINUX -DEMBEDDED -DNORANGECHECKING "
    "-fsigned-char -fno-common -fwrapv -fno-strict-overflow"
)
CPP_FLAGS = "-fno-common -fwrapv -fno-strict-overflow"


class BuildError(RuntimeError):
    pass


def sha256_file(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as source:
        for chunk in iter(lambda: source.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def iter_inputs(tool_root: Path) -> Iterable[Path]:
    roots = [
        tool_root / "prepare_engine.py",
        tool_root / "profile.json",
        tool_root / "profile_tools.py",
        tool_root / "patches",
        tool_root / "shared",
        tool_root / "target",
        tool_root / "vendor",
    ]
    for root in roots:
        if root.is_file():
            yield root
        elif root.is_dir():
            for path in sorted(root.rglob("*")):
                if path.is_file() and "__pycache__" not in path.parts:
                    yield path


def source_manifest(tool_root: Path, profile: Profile) -> dict[str, Any]:
    inputs = []
    for path in iter_inputs(tool_root):
        inputs.append(
            {
                "path": path.relative_to(tool_root).as_posix(),
                "sha256": sha256_file(path),
                "size": path.stat().st_size,
            }
        )
    identity = {
        "schema": 1,
        "profile_crc32": profile.crc32,
        "profile_sha256": profile.sha256,
        "fqbn": FQBN,
        "c_flags": C_FLAGS,
        "cpp_flags": CPP_FLAGS,
        "inputs": inputs,
    }
    canonical = (
        json.dumps(identity, ensure_ascii=True, separators=(",", ":"), sort_keys=True)
        + "\n"
    ).encode("ascii")
    digest = hashlib.sha256(canonical).hexdigest()
    return {"build_id": f"D1-{digest[:16].upper()}", "identity": identity, "sha256": digest}


def copy_shared_sources(tool_root: Path, engine: Path) -> None:
    shared = tool_root / "shared"
    required = ("d_bench.c", "d_bench.h", "d_bench_state.c", "d_bench_state.h")
    missing = [name for name in required if not (shared / name).is_file()]
    if missing:
        raise BuildError(f"missing shared benchmark sources: {', '.join(missing)}")
    for name in required:
        shutil.copy2(shared / name, engine / name)


def stage_sketch(tool_root: Path, profile: Profile, sketch: Path) -> None:
    engine = sketch / "src" / "engine"
    subprocess.run(
        [sys.executable, str(tool_root / "prepare_engine.py"), str(engine)],
        check=True,
    )
    for name in EXCLUDED_ENGINE_SOURCES:
        (engine / name).unlink()
    copy_shared_sources(tool_root, engine)

    target = tool_root / "target"
    for name in ("RawWadVfs.cpp", "RawWadVfs.h", "platform_esp32.c"):
        shutil.copy2(target / name, engine / name)
    shutil.copy2(target / "FPDoomBenchmark.ino", sketch / "FPDoomBenchmark.ino")
    shutil.copy2(tool_root.parents[1] / "partitions.csv", sketch / "partitions.csv")
    (engine / "WiphoneDoomProfile.h").write_text(
        render_c_header(profile), encoding="ascii"
    )


def compile_sketch(sketch: Path, build: Path, app_capacity: int, container: str | None) -> None:
    config = Path.home() / ".local/share/wi-phone-arduino/arduino-cli.yaml"
    command = []
    if container:
        command.extend(("distrobox", "enter", container, "--"))
    command.extend(
        (
            "arduino-cli",
            "compile",
            "--config-file",
            os.fspath(config),
            "--fqbn",
            FQBN,
            "--build-path",
            os.fspath(build),
            "--clean",
            "--build-property",
            f"upload.maximum_size={app_capacity}",
            "--build-property",
            f"compiler.c.extra_flags={C_FLAGS}",
            "--build-property",
            f"compiler.cpp.extra_flags={CPP_FLAGS}",
            os.fspath(sketch),
        )
    )
    completed = subprocess.run(command, check=False)
    if completed.returncode != 0:
        raise BuildError(f"Arduino compile failed with exit code {completed.returncode}")


def validate_wad(path: Path, profile: Profile) -> dict[str, Any]:
    expected = profile.data["wad"]
    if not path.is_file():
        raise BuildError(f"IWAD not found: {path}")
    size = path.stat().st_size
    digest = sha256_file(path)
    if size != expected["size"] or digest != expected["sha256"]:
        raise BuildError("private IWAD size or SHA-256 does not match profile")
    return {"size": size, "sha256": digest}


def copy_artifacts(
    build: Path,
    output: Path,
    profile: Profile,
    manifest: dict[str, Any],
    wad_metadata: dict[str, Any] | None,
) -> None:
    app = build / "FPDoomBenchmark.ino.bin"
    if not app.is_file():
        raise BuildError("Arduino compile did not produce the app binary")

    layout = profile.data["layout"]
    app_capacity = layout["wad_address"] - layout["app_partition_address"]
    app_size = app.stat().st_size
    if app_size > app_capacity:
        raise BuildError(
            f"app image overlaps reserved IWAD range: {app_size} > {app_capacity}"
        )

    output.mkdir(parents=False)
    artifacts = []
    for name in (
        "FPDoomBenchmark.ino.bin",
        "FPDoomBenchmark.ino.elf",
        "FPDoomBenchmark.ino.map",
        "FPDoomBenchmark.ino.partitions.bin",
        "partitions.csv",
    ):
        source = build / name
        if source.is_file():
            target = output / name
            shutil.copy2(source, target)
            artifacts.append(
                {
                    "path": name,
                    "size": target.stat().st_size,
                    "sha256": sha256_file(target),
                }
            )

    result = {
        **manifest,
        "app": {
            "flash_address": layout["app_partition_address"],
            "maximum_size_before_wad": app_capacity,
            "size": app_size,
            "sha256": sha256_file(app),
        },
        "artifacts": artifacts,
        "profile": {
            "crc32": profile.crc32,
            "frozen": profile.is_frozen,
            "id": profile.data["profile_id"],
            "sha256": profile.sha256,
        },
        "wad": {
            "flash_address": layout["wad_address"],
            "metadata_verified": wad_metadata is not None,
            "size": profile.data["wad"]["size"],
            "sha256": profile.data["wad"]["sha256"],
        },
    }
    (output / "build-manifest.json").write_text(
        json.dumps(result, indent=2, sort_keys=True) + "\n", encoding="ascii"
    )


def parse_arguments() -> argparse.Namespace:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", required=True, type=Path)
    parser.add_argument("--wad", type=Path, help="verify private IWAD metadata; never copied")
    parser.add_argument("--allow-prefreeze", action="store_true")
    parser.add_argument("--container", default="wi-phone")
    parser.add_argument("--no-distrobox", action="store_true")
    parser.add_argument("--temp-root", type=Path, default=Path.home() / ".cache/wi-phone")
    return parser.parse_args()


def main() -> int:
    try:
        options = parse_arguments()
        tool_root = Path(__file__).resolve().parent
        output = options.output.expanduser().resolve()
        if output.exists():
            raise BuildError(f"output already exists: {output}")
        try:
            output.relative_to(tool_root.parents[1])
        except ValueError:
            pass
        else:
            raise BuildError("output must be outside the WiPhone repository")

        profile = load_profile(tool_root / "profile.json")
        if not profile.is_frozen and not options.allow_prefreeze:
            raise BuildError("profile state CRC is not frozen; use --allow-prefreeze only for development")
        wad_metadata = validate_wad(options.wad.expanduser().resolve(), profile) if options.wad else None
        manifest = source_manifest(tool_root, profile)
        temp_root = options.temp_root.expanduser().resolve()
        temp_root.mkdir(parents=True, exist_ok=True)

        with tempfile.TemporaryDirectory(prefix="fpdoom-target-", dir=temp_root) as temporary:
            root = Path(temporary)
            sketch = root / "FPDoomBenchmark"
            build = root / "build"
            sketch.mkdir()
            stage_sketch(tool_root, profile, sketch)
            layout = profile.data["layout"]
            app_capacity = layout["wad_address"] - layout["app_partition_address"]
            compile_sketch(
                sketch,
                build,
                app_capacity,
                None if options.no_distrobox else options.container,
            )
            copy_artifacts(build, output, profile, manifest, wad_metadata)
        print(f"{manifest['build_id']} -> {output}")
        return 0
    except (BuildError, ProfileError, OSError, subprocess.CalledProcessError) as error:
        print(f"error: {error}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    raise SystemExit(main())
