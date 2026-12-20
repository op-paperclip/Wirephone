#!/usr/bin/env python3
"""Build the standalone playable WiPhone PrBoom app without copying the IWAD."""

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

from build_host import ENGINE_SOURCES
from build_target import (
    ARDUINO_CLI_VERSION,
    ARDUINO_ESP32_VERSION,
    BuildError,
    FQBN,
    SOURCE_DATE_EPOCH,
    command_prefix,
    section_totals,
    sha256_file,
    validate_app_layout,
    validate_partition_layout,
    validate_wad,
    verify_toolchain,
)
from prepare_engine import apply_patch
from profile_tools import Profile, ProfileError, load_profile, render_c_header

C_FLAGS = (
    "-std=gnu99 -DHAVE_CONFIG_H -DWIPHONE_ESP32_TARGET "
    "-DWIPHONE_PRBOOM_PLAYABLE -O2 -fsigned-char -fno-common -fwrapv "
    "-fno-strict-overflow -ffunction-sections -fdata-sections "
    "-Wno-pointer-to-int-cast -Wno-int-to-pointer-cast"
)
CPP_FLAGS = (
    "-DWIPHONE_ESP32_TARGET -DWIPHONE_PRBOOM_PLAYABLE -O2 "
    "-fno-common -fwrapv -fno-strict-overflow -ffunction-sections -fdata-sections"
)
ARTIFACT_NAMES = (
    "PrBoomPlayable.ino.bin",
    "PrBoomPlayable.ino.elf",
    "PrBoomPlayable.ino.map",
    "PrBoomPlayable.ino.partitions.bin",
)


def iter_inputs(tool_root: Path, partition_path: Path) -> Iterable[Path]:
    roots = (
        tool_root / "build_host.py",
        tool_root / "build_playable.py",
        tool_root / "build_target.py",
        tool_root / "prepare_engine.py",
        tool_root / "profile.json",
        tool_root / "profile_tools.py",
        tool_root / "patches",
        tool_root / "playable",
        tool_root / "target" / "RawWadVfs.cpp",
        tool_root / "target" / "RawWadVfs.h",
        tool_root / "vendor-source.sha256",
        tool_root / "vendor",
        partition_path,
    )
    for root in roots:
        if root.is_file():
            yield root
        elif root.is_dir():
            for path in sorted(root.rglob("*")):
                if path.is_file() and "__pycache__" not in path.parts:
                    yield path


def source_manifest(
    tool_root: Path,
    partition_path: Path,
    profile: Profile,
    toolchain: dict[str, str],
) -> dict[str, Any]:
    repository = tool_root.parents[1]
    inputs = []
    for path in iter_inputs(tool_root, partition_path):
        try:
            relative = path.relative_to(repository).as_posix()
        except ValueError:
            relative = path.name
        inputs.append(
            {"path": relative, "sha256": sha256_file(path), "size": path.stat().st_size}
        )
    identity = {
        "arduino_cli_version": ARDUINO_CLI_VERSION,
        "arduino_esp32_version": ARDUINO_ESP32_VERSION,
        "c_flags": C_FLAGS,
        "cpp_flags": CPP_FLAGS,
        "engine_sources": list(ENGINE_SOURCES),
        "flavor": "PLAYABLE",
        "fqbn": FQBN,
        "inputs": inputs,
        "linker_map_flag": "-Wl,-Map,<BUILD>/PrBoomPlayable.ino.map",
        "profile_crc32": profile.crc32,
        "profile_sha256": profile.sha256,
        "schema": 1,
        "staged_engine_include_flag": "-I<SKETCH>/src/engine",
        "toolchain": toolchain,
    }
    canonical = (
        json.dumps(identity, ensure_ascii=True, separators=(",", ":"), sort_keys=True)
        + "\n"
    ).encode("ascii")
    digest = hashlib.sha256(canonical).hexdigest()
    return {
        "build_id": f"PRBOOM-{digest[:16].upper()}",
        "identity": identity,
        "sha256": digest,
    }


def stage_sketch(
    tool_root: Path,
    partition_path: Path,
    profile: Profile,
    manifest: dict[str, Any],
    sketch: Path,
) -> None:
    engine = sketch / "src" / "engine"
    subprocess.run(
        [sys.executable, os.fspath(tool_root / "prepare_engine.py"), os.fspath(engine)],
        check=True,
    )
    # The pinned v_video.c is CRLF. Normalize only the playable staging copy so
    # the owned playable patch remains a normal, reviewable LF patch.
    video_source = engine / "v_video.c"
    video_source.write_bytes(video_source.read_bytes().replace(b"\r\n", b"\n"))
    apply_patch(engine, tool_root / "playable" / "0001-wiphone-playable-runtime.patch")

    allowed = set(ENGINE_SOURCES)
    missing = sorted(name for name in allowed if not (engine / name).is_file())
    if missing:
        raise BuildError("missing target engine sources: " + ", ".join(missing))
    for source in engine.glob("*.c"):
        if source.name not in allowed:
            source.unlink()

    for name in ("RawWadVfs.cpp", "RawWadVfs.h"):
        shutil.copy2(tool_root / "target" / name, engine / name)
    for name in (
        "platform_esp32_playable.c",
        "WiPhonePrBoomHardware.cpp",
        "WiPhonePrBoomHardware.h",
    ):
        shutil.copy2(tool_root / "playable" / name, engine / name)
    shutil.copy2(tool_root / "playable" / "PrBoomPlayable.ino",
                 sketch / "PrBoomPlayable.ino")
    shutil.copy2(partition_path, sketch / "partitions.csv")
    (engine / "WiphonePrBoomProfile.h").write_text(
        render_c_header(profile, manifest["build_id"], manifest["sha256"]),
        encoding="ascii",
    )


def compile_sketch(
    sketch: Path,
    build: Path,
    app_capacity: int,
    config: Path,
    container: str | None,
) -> None:
    include = f"-I{sketch / 'src' / 'engine'}"
    command = [
        *command_prefix(container),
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
        f"compiler.c.extra_flags={C_FLAGS} {include}",
        "--build-property",
        f"compiler.cpp.extra_flags={CPP_FLAGS} {include}",
        "--build-property",
        f"compiler.c.elf.extra_flags=-Wl,-Map,{build / 'PrBoomPlayable.ino.map'}",
        os.fspath(sketch),
    ]
    environment = os.environ.copy()
    environment["SOURCE_DATE_EPOCH"] = SOURCE_DATE_EPOCH
    completed = subprocess.run(command, env=environment, check=False)
    if completed.returncode != 0:
        raise BuildError(f"Arduino compile failed with exit code {completed.returncode}")


def publish_artifacts(
    build: Path,
    artifact: Path,
    profile: Profile,
    manifest: dict[str, Any],
    wad_metadata: dict[str, Any] | None,
    sections: dict[str, Any],
) -> dict[str, Any]:
    app = build / "PrBoomPlayable.ino.bin"
    elf = build / "PrBoomPlayable.ino.elf"
    if not app.is_file() or not elf.is_file():
        raise BuildError("Arduino compile did not produce playable app BIN and ELF")
    app_layout = validate_app_layout(profile, app.stat().st_size)
    app_layout["sha256"] = sha256_file(app)

    artifact.mkdir()
    artifacts = []
    for name in ARTIFACT_NAMES:
        source = build / name
        if source.is_file():
            target = artifact / name
            shutil.copy2(source, target)
            artifacts.append(
                {"path": name, "sha256": sha256_file(target), "size": target.stat().st_size}
            )
    layout = profile.data["layout"]
    result = {
        **manifest,
        "app": app_layout,
        "artifacts": artifacts,
        "flavor": "PLAYABLE",
        "layout": {
            "app_partition_address": layout["app_partition_address"],
            "app_partition_size": layout["app_partition_size"],
            "wad_address": layout["wad_address"],
            "wad_end_address": layout["wad_address"] + profile.data["wad"]["size"],
        },
        "profile": {
            "crc32": profile.crc32,
            "id": profile.data["profile_id"],
            "sha256": profile.sha256,
        },
        "schema": 1,
        "section_totals": sections,
        "wad": {
            "flash_address": layout["wad_address"],
            "metadata_verified": wad_metadata is not None,
            "sha256": profile.data["wad"]["sha256"],
            "size": profile.data["wad"]["size"],
        },
    }
    (artifact / "build-manifest.json").write_text(
        json.dumps(result, indent=2, sort_keys=True) + "\n", encoding="ascii"
    )
    return result


def parse_arguments() -> argparse.Namespace:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", required=True, type=Path)
    parser.add_argument("--wad", type=Path, help="verify external IWAD metadata; never copied")
    parser.add_argument("--container", default="wi-phone")
    parser.add_argument("--no-distrobox", action="store_true")
    parser.add_argument("--temp-root", type=Path, default=Path("/dev/shm"))
    return parser.parse_args()


def main() -> int:
    publish_root: Path | None = None
    staging_root: Path | None = None
    try:
        options = parse_arguments()
        tool_root = Path(__file__).resolve().parent
        repository = tool_root.parents[1]
        partition_path = repository / "partitions.csv"
        output = options.output.expanduser().resolve()
        if output.exists():
            raise BuildError(f"output already exists: {output}")
        try:
            output.relative_to(repository)
        except ValueError:
            pass
        else:
            raise BuildError("output must be outside the WiPhone repository")

        temp_root = options.temp_root.expanduser().resolve()
        try:
            temp_root.relative_to(Path("/dev/shm"))
        except ValueError as error:
            raise BuildError("target temporary root must be under /dev/shm") from error
        temp_root.mkdir(parents=True, exist_ok=True)

        profile = load_profile(tool_root / "profile.json")
        validate_partition_layout(partition_path, profile)
        wad_metadata = (
            validate_wad(options.wad.expanduser().resolve(), profile)
            if options.wad else None
        )
        config = Path.home() / ".local/share/wi-phone-arduino/arduino-cli.yaml"
        container = None if options.no_distrobox else options.container
        toolchain = verify_toolchain(config, container)
        manifest = source_manifest(tool_root, partition_path, profile, toolchain)

        output.parent.mkdir(parents=True, exist_ok=True)
        publish_root = Path(tempfile.mkdtemp(prefix=f".{output.name}-", dir=output.parent))
        artifact = publish_root / "artifact"
        staging_path = temp_root / f"prboom-playable-{manifest['sha256'][:24]}"
        try:
            staging_path.mkdir(mode=0o700)
        except FileExistsError as error:
            raise BuildError(
                f"deterministic staging directory already exists: {staging_path}"
            ) from error
        staging_root = staging_path
        root = staging_root
        sketch = root / "PrBoomPlayable"
        build = root / "build"
        sketch.mkdir()
        stage_sketch(tool_root, partition_path, profile, manifest, sketch)
        app_capacity = (
            profile.data["layout"]["wad_address"]
            - profile.data["layout"]["app_partition_address"]
        )
        compile_sketch(sketch, build, app_capacity, config, container)
        sections = section_totals(
            build / "PrBoomPlayable.ino.elf", config, container
        )
        result = publish_artifacts(
            build, artifact, profile, manifest, wad_metadata, sections
        )
        shutil.rmtree(staging_root)
        staging_root = None
        artifact.rename(output)
        shutil.rmtree(publish_root)
        publish_root = None
        print(
            f"{manifest['build_id']} -> {output} "
            f"app_end=0x{result['app']['end_address']:X} "
            f"margin={result['app']['margin_before_wad']}"
        )
        return 0
    except (
        BuildError,
        ProfileError,
        OSError,
        subprocess.CalledProcessError,
        ValueError,
        json.JSONDecodeError,
    ) as error:
        print(f"error: {error}", file=sys.stderr)
        return 2
    finally:
        if staging_root is not None:
            shutil.rmtree(staging_root, ignore_errors=True)
        if publish_root is not None:
            shutil.rmtree(publish_root, ignore_errors=True)


if __name__ == "__main__":
    raise SystemExit(main())
