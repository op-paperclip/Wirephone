#!/usr/bin/env python3
"""Build the standalone WiPhone Retro-Go PrBoom app without copying the IWAD."""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path
from typing import Any, Iterable

from build_host import ENGINE_SOURCES
from profile_tools import Profile, ProfileError, load_profile, render_c_header

FQBN = (
    "esp32:esp32:esp32wrover:"
    "FlashFreq=80,FlashMode=dio,PartitionScheme=default,DebugLevel=none"
)
ARDUINO_CLI_VERSION = "1.5.1"
ARDUINO_ESP32_VERSION = "1.0.5"
SOURCE_DATE_EPOCH = "1768847964"
C_FLAGS = (
    "-std=gnu99 -DHAVE_CONFIG_H -DWIPHONE_PRBOOM_BENCHMARK "
    "-DWIPHONE_ESP32_TARGET -fsigned-char -fno-common -fwrapv "
    "-fno-strict-overflow -ffunction-sections -fdata-sections "
    "-Wno-pointer-to-int-cast -Wno-int-to-pointer-cast"
)
CPP_FLAGS = (
    "-DWIPHONE_PRBOOM_BENCHMARK -DWIPHONE_ESP32_TARGET "
    "-fno-common -fwrapv -fno-strict-overflow -ffunction-sections -fdata-sections"
)
ARTIFACT_NAMES = (
    "PrBoomBenchmark.ino.bin",
    "PrBoomBenchmark.ino.elf",
    "PrBoomBenchmark.ino.map",
    "PrBoomBenchmark.ino.partitions.bin",
)


class BuildError(RuntimeError):
    pass


def sha256_file(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as source:
        for chunk in iter(lambda: source.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def package_tree_sha256(root: Path) -> str:
    if not root.is_dir():
        raise BuildError(f"toolchain package directory not found: {root}")
    digest = hashlib.sha256()
    for path in sorted(root.rglob("*"), key=lambda item: item.relative_to(root).as_posix()):
        relative = path.relative_to(root).as_posix().encode("utf-8")
        mode = path.lstat().st_mode & 0o777
        if path.is_symlink():
            digest.update(b"L\0" + relative + b"\0" + f"{mode:o}".encode("ascii") + b"\0")
            digest.update(os.fsencode(os.readlink(path)) + b"\n")
        elif path.is_file():
            digest.update(b"F\0" + relative + b"\0" + f"{mode:o}".encode("ascii") + b"\0")
            digest.update(str(path.stat().st_size).encode("ascii") + b"\0")
            digest.update(sha256_file(path).encode("ascii") + b"\n")
    return digest.hexdigest()


def validate_wad(path: Path, profile: Profile) -> dict[str, Any]:
    expected = profile.data["wad"]
    if not path.is_file():
        raise BuildError(f"IWAD not found: {path}")
    size = path.stat().st_size
    digest = sha256_file(path)
    if size != expected["size"] or digest != expected["sha256"]:
        raise BuildError("external IWAD size or SHA-256 does not match profile")
    return {"size": size, "sha256": digest}


def parse_partitions(path: Path) -> dict[str, tuple[int, int]]:
    partitions: dict[str, tuple[int, int]] = {}
    for raw in path.read_text(encoding="ascii").splitlines():
        line = raw.strip()
        if not line or line.startswith("#"):
            continue
        fields = [field.strip() for field in line.split(",")]
        if len(fields) < 5:
            raise BuildError("malformed partitions.csv")
        name, offset_text, size_text = fields[0], fields[3], fields[4]
        try:
            offset = int(offset_text, 0)
            size = int(size_text, 0)
        except ValueError as error:
            raise BuildError("invalid partitions.csv address") from error
        if name in partitions:
            raise BuildError(f"duplicate partition: {name}")
        partitions[name] = (offset, size)
    return partitions


def validate_partition_layout(path: Path, profile: Profile) -> None:
    partitions = parse_partitions(path)
    expected = (
        profile.data["layout"]["app_partition_address"],
        profile.data["layout"]["app_partition_size"],
    )
    if partitions.get("app0") != expected:
        raise BuildError("partitions.csv app0 does not match frozen profile")


def validate_app_layout(profile: Profile, app_size: int) -> dict[str, int]:
    if not isinstance(app_size, int) or app_size <= 0:
        raise BuildError("invalid app binary size")
    layout = profile.data["layout"]
    app_address = layout["app_partition_address"]
    wad_address = layout["wad_address"]
    app_end = app_address + app_size
    if app_end > wad_address:
        raise BuildError(
            f"app image overlaps raw WAD: end=0x{app_end:X} wad=0x{wad_address:X}"
        )
    return {
        "flash_address": app_address,
        "end_address": app_end,
        "maximum_size_before_wad": wad_address - app_address,
        "margin_before_wad": wad_address - app_end,
        "size": app_size,
    }


def iter_inputs(tool_root: Path, partition_path: Path) -> Iterable[Path]:
    roots = (
        tool_root / "build_host.py",
        tool_root / "build_target.py",
        tool_root / "prepare_engine.py",
        tool_root / "profile.json",
        tool_root / "profile_tools.py",
        tool_root / "patches",
        tool_root / "shared",
        tool_root / "target",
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
        "fqbn": FQBN,
        "inputs": inputs,
        "profile_crc32": profile.crc32,
        "profile_sha256": profile.sha256,
        "linker_map_flag": "-Wl,-Map,<BUILD>/PrBoomBenchmark.ino.map",
        "staged_engine_include_flag": "-I<SKETCH>/src/engine",
        "toolchain": toolchain,
        "schema": 1,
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


def copy_shared_sources(tool_root: Path, engine: Path) -> None:
    for name in ("d_bench.c", "d_bench.h", "d_bench_state.c", "d_bench_state.h"):
        source = tool_root / "shared" / name
        if not source.is_file():
            raise BuildError(f"missing shared benchmark source: {name}")
        shutil.copy2(source, engine / name)


def stage_sketch(
    tool_root: Path,
    partition_path: Path,
    profile: Profile,
    source_identity: dict[str, Any],
    sketch: Path,
) -> None:
    engine = sketch / "src" / "engine"
    subprocess.run(
        [sys.executable, os.fspath(tool_root / "prepare_engine.py"), os.fspath(engine)],
        check=True,
    )
    allowed = set(ENGINE_SOURCES)
    missing = sorted(name for name in allowed if not (engine / name).is_file())
    if missing:
        raise BuildError("missing target engine sources: " + ", ".join(missing))
    for source in engine.glob("*.c"):
        if source.name not in allowed:
            source.unlink()
    copy_shared_sources(tool_root, engine)
    for name in ("RawWadVfs.cpp", "RawWadVfs.h", "platform_esp32.c"):
        shutil.copy2(tool_root / "target" / name, engine / name)
    shutil.copy2(tool_root / "target" / "PrBoomBenchmark.ino", sketch / "PrBoomBenchmark.ino")
    shutil.copy2(partition_path, sketch / "partitions.csv")
    (engine / "WiphonePrBoomProfile.h").write_text(
        render_c_header(
            profile,
            source_identity["build_id"],
            source_identity["sha256"],
        ),
        encoding="ascii",
    )


def command_prefix(container: str | None) -> list[str]:
    return [] if container is None else ["distrobox", "enter", container, "--"]


def verify_toolchain(config: Path, container: str | None) -> dict[str, str]:
    prefix = command_prefix(container)
    version = subprocess.run(
        [*prefix, "arduino-cli", "version"],
        check=True,
        capture_output=True,
        text=True,
    ).stdout.strip()
    match = re.search(r"\bVersion:\s*([0-9]+\.[0-9]+\.[0-9]+)\b", version)
    if match is None or match.group(1) != ARDUINO_CLI_VERSION:
        raise BuildError(f"Arduino CLI {ARDUINO_CLI_VERSION} required")
    cores = subprocess.run(
        [*prefix, "arduino-cli", "--config-file", os.fspath(config), "core", "list"],
        check=True,
        capture_output=True,
        text=True,
    ).stdout
    if re.search(r"^esp32:esp32\s+1\.0\.5(?:\s|$)", cores, re.MULTILINE) is None:
        raise BuildError(f"Arduino-ESP32 {ARDUINO_ESP32_VERSION} required")
    cli_path = subprocess.run(
        [*prefix, "which", "arduino-cli"],
        check=True,
        capture_output=True,
        text=True,
    ).stdout.strip()
    cli_hash_output = subprocess.run(
        [*prefix, "sha256sum", "--", cli_path],
        check=True,
        capture_output=True,
        text=True,
    ).stdout
    cli_hash_match = re.fullmatch(r"([0-9a-f]{64})\s+.+\n?", cli_hash_output)
    if not cli_path.startswith("/") or cli_hash_match is None:
        raise BuildError("cannot identify the pinned Arduino CLI binary")

    data_root = config.parent / "data"
    compiler_matches = sorted(
        data_root.glob(
            "packages/esp32/tools/xtensa-esp32-elf-gcc/*/bin/xtensa-esp32-elf-gcc"
        )
    )
    if len(compiler_matches) != 1:
        raise BuildError("cannot locate the pinned xtensa-esp32-elf-gcc compiler")
    compiler = compiler_matches[0]
    compiler_version = subprocess.run(
        [*prefix, os.fspath(compiler), "--version"],
        check=True,
        capture_output=True,
        text=True,
    ).stdout.splitlines()[0]
    if re.search(r"\b5\.2\.0\b", compiler_version) is None:
        raise BuildError("unexpected xtensa-esp32-elf-gcc version")

    core_package = data_root / "packages/esp32/hardware/esp32" / ARDUINO_ESP32_VERSION
    return {
        "arduino_cli": match.group(1),
        "arduino_cli_binary_sha256": cli_hash_match.group(1),
        "arduino_esp32": ARDUINO_ESP32_VERSION,
        "arduino_esp32_package_sha256": package_tree_sha256(core_package),
        "compiler": compiler_version,
        "compiler_binary_sha256": sha256_file(compiler),
        "compiler_package_sha256": package_tree_sha256(compiler.parents[1]),
    }


def compile_sketch(
    sketch: Path,
    build: Path,
    app_capacity: int,
    config: Path,
    container: str | None,
) -> None:
    source_include = f"-I{sketch / 'src' / 'engine'}"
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
        f"compiler.c.extra_flags={C_FLAGS} {source_include}",
        "--build-property",
        f"compiler.cpp.extra_flags={CPP_FLAGS} {source_include}",
        "--build-property",
        f"compiler.c.elf.extra_flags=-Wl,-Map,{build / 'PrBoomBenchmark.ino.map'}",
        os.fspath(sketch),
    ]
    environment = os.environ.copy()
    environment["SOURCE_DATE_EPOCH"] = SOURCE_DATE_EPOCH
    completed = subprocess.run(command, env=environment, check=False)
    if completed.returncode != 0:
        raise BuildError(f"Arduino compile failed with exit code {completed.returncode}")


def locate_size_tool(config: Path) -> Path:
    data_root = config.parent / "data"
    matches = sorted(
        data_root.glob(
            "packages/esp32/tools/xtensa-esp32-elf-gcc/*/bin/xtensa-esp32-elf-size"
        )
    )
    if len(matches) != 1:
        raise BuildError("cannot locate the pinned xtensa-esp32-elf-size tool")
    return matches[0]


def section_totals(
    elf: Path, config: Path, container: str | None
) -> dict[str, Any]:
    tool = locate_size_tool(config)
    completed = subprocess.run(
        [*command_prefix(container), os.fspath(tool), "-A", os.fspath(elf)],
        check=True,
        capture_output=True,
        text=True,
    )
    sections: dict[str, int] = {}
    for line in completed.stdout.splitlines():
        fields = line.split()
        if len(fields) >= 3 and fields[0].startswith("."):
            try:
                sections[fields[0]] = int(fields[1], 0)
            except ValueError as error:
                raise BuildError("invalid section-size output") from error
    if not sections:
        raise BuildError("section-size output did not contain ELF sections")
    return {
        "dram_bss": sections.get(".dram0.bss", 0),
        "dram_data": sections.get(".dram0.data", 0),
        "flash_rodata": sections.get(".flash.rodata", 0),
        "flash_text": sections.get(".flash.text", 0),
        "iram_text": sections.get(".iram0.text", 0),
        "sections": dict(sorted(sections.items())),
    }


def publish_artifacts(
    build: Path,
    artifact: Path,
    profile: Profile,
    manifest: dict[str, Any],
    wad_metadata: dict[str, Any] | None,
    sections: dict[str, Any],
) -> dict[str, Any]:
    app = build / "PrBoomBenchmark.ino.bin"
    elf = build / "PrBoomBenchmark.ino.elf"
    if not app.is_file() or not elf.is_file():
        raise BuildError("Arduino compile did not produce app BIN and ELF")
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
    partition_source = build / "partitions.csv"
    if not partition_source.is_file():
        partition_source = build.parent / "PrBoomBenchmark" / "partitions.csv"
    if partition_source.is_file():
        target = artifact / "partitions.csv"
        shutil.copy2(partition_source, target)
        artifacts.append(
            {"path": target.name, "sha256": sha256_file(target), "size": target.stat().st_size}
        )

    layout = profile.data["layout"]
    result = {
        **manifest,
        "app": app_layout,
        "artifacts": artifacts,
        "layout": {
            "app_partition_address": layout["app_partition_address"],
            "app_partition_size": layout["app_partition_size"],
            "wad_address": layout["wad_address"],
            "wad_end_address": layout["wad_address"] + profile.data["wad"]["size"],
        },
        "profile": {
            "crc32": profile.crc32,
            "frozen": profile.is_frozen,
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
        if not profile.is_frozen:
            raise BuildError("target profile state CRC is not frozen")
        validate_partition_layout(partition_path, profile)
        wad_metadata = (
            validate_wad(options.wad.expanduser().resolve(), profile) if options.wad else None
        )
        config = Path.home() / ".local/share/wi-phone-arduino/arduino-cli.yaml"
        container = None if options.no_distrobox else options.container
        toolchain = verify_toolchain(config, container)
        manifest = source_manifest(tool_root, partition_path, profile, toolchain)
        manifest["toolchain"] = toolchain

        output.parent.mkdir(parents=True, exist_ok=True)
        publish_root = Path(tempfile.mkdtemp(prefix=f".{output.name}-", dir=output.parent))
        artifact = publish_root / "artifact"
        with tempfile.TemporaryDirectory(prefix="prboom-target-", dir=temp_root) as temporary:
            root = Path(temporary)
            sketch = root / "PrBoomBenchmark"
            build = root / "build"
            sketch.mkdir()
            stage_sketch(tool_root, partition_path, profile, manifest, sketch)
            app_capacity = (
                profile.data["layout"]["wad_address"]
                - profile.data["layout"]["app_partition_address"]
            )
            compile_sketch(sketch, build, app_capacity, config, container)
            sections = section_totals(
                build / "PrBoomBenchmark.ino.elf", config, container
            )
            result = publish_artifacts(
                build, artifact, profile, manifest, wad_metadata, sections
            )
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
        json.JSONDecodeError,
        ValueError,
    ) as error:
        print(f"error: {error}", file=sys.stderr)
        return 2
    finally:
        if publish_root is not None:
            shutil.rmtree(publish_root, ignore_errors=True)


if __name__ == "__main__":
    raise SystemExit(main())
