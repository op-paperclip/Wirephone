#!/usr/bin/env python3
"""Create reproducible WiPhone firmware identities and optionally compile them."""

from __future__ import annotations

import argparse
import contextlib
import dataclasses
import enum
import fcntl
import hashlib
import json
import os
from pathlib import Path, PurePosixPath
import re
import shutil
import subprocess
import sys
from typing import Any, Iterable, Iterator, Mapping, Sequence

from doom_sfx import DoomSfxError, generate_sfx_bundle


SCHEMA_VERSION = 1
FQBN = (
    "esp32:esp32:esp32wrover:"
    "FlashFreq=80,FlashMode=dio,PartitionScheme=default,DebugLevel=none"
)
APP0_OFFSET = 0x10000
APP0_PARTITION_SIZE = 0x640000
DOOM_WAD_OFFSET = 0x300000
APP0_MAX_SIZE = DOOM_WAD_OFFSET - APP0_OFFSET
IDENTITY_HEADER_PATH = PurePosixPath(
    "src/system_benchmark/SystemBenchmarkBuildIdentity.h"
)
DOOM_SFX_INCLUDE_PATH = PurePosixPath("src/doom/DoomSfxData.generated.h")
DOOM_SFX_GENERATOR_PATH = PurePosixPath("tools/system_benchmark/doom_sfx.py")
SOURCE_SUFFIXES = frozenset(
    {".c", ".cc", ".cpp", ".cxx", ".h", ".hh", ".hpp", ".inl", ".ino", ".ipp", ".ld", ".s", ".tpp"}
)
DOOM_PSRAM_LINKER_PATH = PurePosixPath("src/doom/wiphone_doom_psram.ld")
DOOM_PSRAM_WRAP_SYMBOL = "esp_spiram_add_to_heapalloc"
PINNED_LINKER_FLAGS = (
    '-nostdlib "-L{compiler.sdk.path}/lib" "-L{compiler.sdk.path}/ld" '
    "-T esp32_out.ld -T esp32.project.ld -T esp32.rom.ld "
    "-T esp32.peripherals.ld -T esp32.rom.libgcc.ld "
    "-T esp32.rom.spiram_incompatible_fns.ld -u esp_app_desc "
    "-u ld_include_panic_highint_hdl -u call_user_start_cpu0 "
    "-Wl,--gc-sections -Wl,-static -Wl,--undefined=uxTopUsedPriority "
    "-u __cxa_guard_dummy -u __cxx_fatal_exception"
)
EXCLUDED_DIRECTORY_NAMES = frozenset(
    {
        ".arduino",
        ".cache",
        ".git",
        ".mypy_cache",
        ".pio",
        ".pytest_cache",
        ".ruff_cache",
        "__pycache__",
        "artifacts",
        "build",
        "cmakefiles",
        "dist",
        "out",
    }
)
TOOLCHAIN_IDENTITY: Mapping[str, Any] = {
    "arduino_cli": {"commit": "01f3d4f2b", "version": "1.5.1"},
    "esp32_arduino_core": "1.0.5",
    "esp_idf_sdk": "3.3.4",
    "esptool_py": "3.0.0",
    "radiohead": "1.120",
    "xtensa_esp32_elf_gcc": "1.22.0-97-gc752ad5-5.2.0",
}
BOARD_OPTIONS: Mapping[str, str] = {
    "DebugLevel": "none",
    "FlashFreq": "80",
    "FlashMode": "dio",
    "PartitionScheme": "default",
}
CLOCK_DISPLAY_CONTRACT: Mapping[str, Any] = {
    "clock": {
        "cpu_hz": 240_000_000,
        "display_spi_hz": 27_000_000,
        "flash_hz": 80_000_000,
    },
    "display": {
        "frame_bytes": 153_600,
        "height": 320,
        "pixel_format": "RGB565",
        "width": 240,
    },
}


class BuildError(RuntimeError):
    """A user-facing build configuration or output error."""


class Flavor(enum.Enum):
    REGULAR = "REGULAR"
    HARNESS = "HARNESS"

    @property
    def output_name(self) -> str:
        return self.value.lower()

    @property
    def build_properties(self) -> tuple[str, ...]:
        common = (
            f"upload.maximum_size={APP0_MAX_SIZE}",
            "compiler.c.extra_flags=-fsigned-char -fno-common -fwrapv -fno-strict-overflow",
        )
        if self is Flavor.HARNESS:
            return common + ("compiler.cpp.extra_flags=-DWIPHONE_TEST_HARNESS",)
        return common


def _append_define(properties: list[str], define: str) -> None:
    """Add a -D define to both the C and C++ extra-flag properties."""
    for language in ("c", "cpp"):
        key = f"compiler.{language}.extra_flags="
        for index, value in enumerate(properties):
            if value.startswith(key):
                properties[index] = value + " " + define
                break
        else:
            properties.append(key + define)


def effective_build_properties(
    flavor: Flavor, doom_sfx: "DoomSfxSnapshot | None", games: bool = False
) -> tuple[str, ...]:
    properties = list(flavor.build_properties)
    if games:
        _append_define(properties, "-DBUILD_GAMES")
    if doom_sfx is None:
        return tuple(properties)

    _append_define(properties, "-DWIPHONE_DOOM_EMBEDDED_SFX")
    return tuple(properties)


@dataclasses.dataclass(frozen=True)
class InputSnapshot:
    path: str
    content: bytes = dataclasses.field(repr=False)
    sha256: str
    size: int

    @classmethod
    def read(cls, repository: Path, relative_path: PurePosixPath) -> "InputSnapshot":
        content = (repository / Path(relative_path)).read_bytes()
        return cls(
            path=relative_path.as_posix(),
            content=content,
            sha256=hashlib.sha256(content).hexdigest(),
            size=len(content),
        )

    def manifest_entry(self) -> dict[str, Any]:
        return {"path": self.path, "sha256": self.sha256, "size": self.size}


@dataclasses.dataclass(frozen=True)
class RepositorySnapshot:
    repository: Path
    compiler_inputs: tuple[InputSnapshot, ...]
    profile_json_inputs: tuple[InputSnapshot, ...]
    profile_generated_inputs: tuple[InputSnapshot, ...]
    provenance: Mapping[str, Any]


@dataclasses.dataclass(frozen=True)
class DoomSfxSnapshot:
    source_sha256: str
    source_size: int
    catalog_sha256: str
    lump_count: int
    pcm_bytes: int
    music_count: int
    music_bytes: int
    generated_include: InputSnapshot
    generator: InputSnapshot

    def manifest_entry(self) -> dict[str, Any]:
        return {
            "format": 1,
            "source": {"sha256": self.source_sha256, "size": self.source_size},
            "catalog": {
                "sha256": self.catalog_sha256,
                "lumps": self.lump_count,
                "pcm_bytes": self.pcm_bytes,
                "music_lumps": self.music_count,
                "music_bytes": self.music_bytes,
            },
            "generated_include": self.generated_include.manifest_entry(),
            "generator": self.generator.manifest_entry(),
        }


def sha256_bytes(content: bytes) -> str:
    return hashlib.sha256(content).hexdigest()


def canonical_json_bytes(value: Any) -> bytes:
    return (
        json.dumps(value, ensure_ascii=True, separators=(",", ":"), sort_keys=True) + "\n"
    ).encode("ascii")


def _is_excluded_path(path: PurePosixPath) -> bool:
    for part in path.parts[:-1]:
        lowered = part.lower()
        if lowered in EXCLUDED_DIRECTORY_NAMES:
            return True
        if lowered.startswith("cmake-build-"):
            return True
    return False


def is_compiler_input(relative_path: str | PurePosixPath) -> bool:
    """Return whether a repository-relative file is staged for Arduino compile."""
    path = PurePosixPath(relative_path)
    if path.is_absolute() or ".." in path.parts or not path.parts:
        return False
    if path == IDENTITY_HEADER_PATH or _is_excluded_path(path):
        return False
    if path == PurePosixPath("partitions.csv"):
        return True
    if len(path.parts) != 1 and path.parts[0] != "src":
        return False
    return path.suffix.lower() in SOURCE_SUFFIXES


def _iter_repository_files(repository: Path) -> Iterable[PurePosixPath]:
    for root, directory_names, file_names in os.walk(repository, followlinks=False):
        root_path = Path(root)
        relative_root = root_path.relative_to(repository)
        directory_names[:] = sorted(
            name
            for name in directory_names
            if not _is_excluded_path(PurePosixPath(relative_root.as_posix(), name, "sentinel"))
            and not (root_path / name).is_symlink()
        )
        for file_name in sorted(file_names):
            path = root_path / file_name
            if path.is_file() and not path.is_symlink():
                yield PurePosixPath(path.relative_to(repository).as_posix())


def collect_compiler_inputs(repository: Path) -> tuple[InputSnapshot, ...]:
    inputs = [
        InputSnapshot.read(repository, path)
        for path in _iter_repository_files(repository)
        if is_compiler_input(path)
    ]
    inputs.sort(key=lambda item: item.path)
    if not any(item.path == "WiPhone.ino" for item in inputs):
        raise BuildError(f"WiPhone.ino not found in repository: {repository}")
    return tuple(inputs)


def _collect_profile_inputs(
    repository: Path, compiler_inputs: Sequence[InputSnapshot]
) -> tuple[tuple[InputSnapshot, ...], tuple[InputSnapshot, ...]]:
    compiler_by_path = {item.path: item for item in compiler_inputs}
    json_inputs: list[InputSnapshot] = []
    generated_inputs: list[InputSnapshot] = []

    for path in _iter_repository_files(repository):
        lowered_name = path.name.lower()
        if (
            len(path.parts) == 3
            and path.parts[:2] == ("tools", "system_benchmark")
            and lowered_name.startswith("profile")
            and path.suffix.lower() == ".json"
        ):
            json_inputs.append(InputSnapshot.read(repository, path))
        elif (
            len(path.parts) == 3
            and path.parts[:2] == ("tools", "system_benchmark")
            and lowered_name.startswith("profile")
            and "generated" in lowered_name
        ):
            generated_inputs.append(InputSnapshot.read(repository, path))
        elif (
            len(path.parts) == 3
            and path.parts[:2] == ("src", "system_benchmark")
            and "profile" in lowered_name
            and path.as_posix() in compiler_by_path
        ):
            generated_inputs.append(compiler_by_path[path.as_posix()])

    json_inputs.sort(key=lambda item: item.path)
    generated_inputs.sort(key=lambda item: item.path)
    return tuple(json_inputs), tuple(generated_inputs)


def _run_git(repository: Path, arguments: Sequence[str]) -> subprocess.CompletedProcess[bytes]:
    return subprocess.run(
        ["git", "-C", os.fspath(repository), *arguments],
        check=False,
        stdout=subprocess.PIPE,
        stderr=subprocess.DEVNULL,
    )


def collect_provenance(repository: Path, relevant_paths: Sequence[str]) -> Mapping[str, Any]:
    inside = _run_git(repository, ["rev-parse", "--is-inside-work-tree"])
    if inside.returncode != 0 or inside.stdout.strip() != b"true":
        return {"git_head": None, "state": "nogit"}

    head_result = _run_git(repository, ["rev-parse", "HEAD"])
    git_head = head_result.stdout.decode("ascii", "replace").strip() or None
    status_result = _run_git(repository, ["status", "--porcelain=v1", "-z", "--untracked-files=all"])
    tracked_result = _run_git(repository, ["ls-files", "-z"])
    tracked_paths = {
        path.decode("utf-8", "surrogateescape")
        for path in tracked_result.stdout.split(b"\0")
        if path
    }
    relevant_untracked = sorted(path for path in relevant_paths if path not in tracked_paths)
    is_dirty = bool(status_result.stdout) or bool(relevant_untracked)
    return {
        "git_head": git_head,
        "relevant_untracked": relevant_untracked,
        "state": "dirty" if is_dirty else "clean",
    }


def snapshot_repository(repository: Path) -> RepositorySnapshot:
    repository = repository.resolve()
    compiler_inputs = collect_compiler_inputs(repository)
    profile_json, profile_generated = _collect_profile_inputs(repository, compiler_inputs)
    relevant_paths = sorted(
        {item.path for item in (*compiler_inputs, *profile_json, *profile_generated)}
    )
    return RepositorySnapshot(
        repository=repository,
        compiler_inputs=compiler_inputs,
        profile_json_inputs=profile_json,
        profile_generated_inputs=profile_generated,
        provenance=collect_provenance(repository, relevant_paths),
    )


def snapshot_doom_sfx(repository: Path, wad_path: Path) -> DoomSfxSnapshot:
    if (repository / Path(DOOM_SFX_INCLUDE_PATH)).exists():
        raise BuildError(
            f"generated Doom SFX include must not exist in the source tree: "
            f"{DOOM_SFX_INCLUDE_PATH}"
        )
    resolved_wad = _ensure_outside_repository(wad_path, repository, "Doom SFX WAD")
    if not resolved_wad.is_file() or resolved_wad.is_symlink():
        raise BuildError(f"Doom SFX WAD is not a regular file: {resolved_wad}")
    content = resolved_wad.read_bytes()
    try:
        bundle = generate_sfx_bundle(content)
    except DoomSfxError as error:
        raise BuildError(f"invalid Doom SFX WAD: {error}") from error

    generator = InputSnapshot.read(repository, DOOM_SFX_GENERATOR_PATH)
    include = InputSnapshot(
        path=DOOM_SFX_INCLUDE_PATH.as_posix(),
        content=bundle.include,
        sha256=sha256_bytes(bundle.include),
        size=len(bundle.include),
    )
    return DoomSfxSnapshot(
        source_sha256=sha256_bytes(content),
        source_size=len(content),
        catalog_sha256=bundle.catalog_sha256,
        lump_count=bundle.lump_count,
        pcm_bytes=bundle.pcm_bytes,
        music_count=bundle.music_count,
        music_bytes=bundle.music_bytes,
        generated_include=include,
        generator=generator,
    )


def identity_payload(
    snapshot: RepositorySnapshot,
    flavor: Flavor,
    doom_sfx: DoomSfxSnapshot | None = None,
    games: bool = False,
) -> dict[str, Any]:
    payload = {
        "board": {
            "fqbn": FQBN,
            "options": dict(BOARD_OPTIONS),
        },
        "build_properties": list(effective_build_properties(flavor, doom_sfx, games)),
        "contracts": dict(CLOCK_DISPLAY_CONTRACT),
        "firmware_layout": {
            "app0_max_size": APP0_MAX_SIZE,
            "app0_max_size_hex": f"0x{APP0_MAX_SIZE:X}",
            "app0_offset": APP0_OFFSET,
            "app0_offset_hex": f"0x{APP0_OFFSET:X}",
            "app0_partition_size": APP0_PARTITION_SIZE,
            "app0_partition_size_hex": f"0x{APP0_PARTITION_SIZE:X}",
            "doom_wad_offset": DOOM_WAD_OFFSET,
            "doom_wad_offset_hex": f"0x{DOOM_WAD_OFFSET:X}",
        },
        "linker": {
            "flags": PINNED_LINKER_FLAGS,
            "script": DOOM_PSRAM_LINKER_PATH.as_posix(),
            "wrap": DOOM_PSRAM_WRAP_SYMBOL,
        },
        "flavor": flavor.value,
        "inputs": [item.manifest_entry() for item in snapshot.compiler_inputs],
        "profile": {
            "generated": [item.manifest_entry() for item in snapshot.profile_generated_inputs],
            "json": [item.manifest_entry() for item in snapshot.profile_json_inputs],
        },
        "schema": SCHEMA_VERSION,
        "toolchain": dict(TOOLCHAIN_IDENTITY),
    }
    if doom_sfx is not None:
        payload["doom_sfx"] = doom_sfx.manifest_entry()
    return payload


def create_build_manifest(
    snapshot: RepositorySnapshot,
    flavor: Flavor,
    doom_sfx: DoomSfxSnapshot | None = None,
    games: bool = False,
) -> dict[str, Any]:
    identity = identity_payload(snapshot, flavor, doom_sfx, games)
    manifest_sha256 = sha256_bytes(canonical_json_bytes(identity))
    build_id = "B1-" + manifest_sha256[:16].upper()
    return {
        "build_id": build_id,
        "hash_scope": "canonical JSON of the identity object only; provenance is informational",
        "identity": identity,
        "manifest_sha256": manifest_sha256,
        "provenance": dict(snapshot.provenance),
        "schema": SCHEMA_VERSION,
    }


def _json_file_bytes(value: Any) -> bytes:
    return (json.dumps(value, ensure_ascii=True, indent=2, sort_keys=True) + "\n").encode("ascii")


def write_json(path: Path, value: Any) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    temporary_path = path.with_name(path.name + ".tmp")
    temporary_path.write_bytes(_json_file_bytes(value))
    temporary_path.replace(path)


def generated_identity_header(manifest: Mapping[str, Any]) -> bytes:
    identity = manifest["identity"]
    flavor = identity["flavor"]
    provenance = manifest["provenance"]["state"]
    content = f"""// Generated by tools/system_benchmark/build.py; do not edit.
#ifndef SYSTEM_BENCHMARK_BUILD_IDENTITY_H
#define SYSTEM_BENCHMARK_BUILD_IDENTITY_H

#define SYSTEM_BENCHMARK_BUILD_ID \"{manifest['build_id']}\"
#define SYSTEM_BENCHMARK_BUILD_MANIFEST_SHA256 \"{manifest['manifest_sha256']}\"
#define SYSTEM_BENCHMARK_BUILD_FLAVOR \"{flavor}\"
#define SYSTEM_BENCHMARK_BUILD_PROVENANCE \"{provenance}\"
#define SYSTEM_BENCHMARK_BUILD_IS_HARNESS {1 if flavor == 'HARNESS' else 0}

#endif
"""
    return content.encode("ascii")


def stage_sketch(
    sketch_directory: Path,
    compiler_inputs: Sequence[InputSnapshot],
    manifest: Mapping[str, Any],
    doom_sfx: DoomSfxSnapshot | None = None,
) -> None:
    if sketch_directory.name != "WiPhone":
        raise BuildError(f"temporary sketch directory must be named WiPhone: {sketch_directory}")
    sketch_directory.mkdir(parents=True, exist_ok=False)
    for item in compiler_inputs:
        target = sketch_directory / Path(PurePosixPath(item.path))
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_bytes(item.content)
    identity_target = sketch_directory / Path(IDENTITY_HEADER_PATH)
    identity_target.parent.mkdir(parents=True, exist_ok=True)
    identity_target.write_bytes(generated_identity_header(manifest))
    if doom_sfx is not None:
        sfx_target = sketch_directory / Path(DOOM_SFX_INCLUDE_PATH)
        sfx_target.parent.mkdir(parents=True, exist_ok=True)
        sfx_target.write_bytes(doom_sfx.generated_include.content)


def _command_prefix(container: str | None) -> list[str]:
    if container is None:
        return []
    return ["distrobox", "enter", "--name", container, "--"]


def _metadata_value(path: Path, key: str) -> str | None:
    if not path.is_file():
        return None
    prefix = key + "="
    for line in path.read_text(encoding="utf-8", errors="replace").splitlines():
        if line.startswith(prefix):
            return line[len(prefix) :].strip()
    return None


def validate_toolchain(config_path: Path, container: str | None) -> None:
    if not config_path.is_file():
        raise BuildError(f"Arduino CLI config not found: {config_path}")

    version = subprocess.run(
        [*_command_prefix(container), "arduino-cli", "version"],
        check=False,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        text=True,
    )
    if version.returncode != 0:
        raise BuildError(f"cannot run Arduino CLI: {version.stdout.strip()}")
    if not re.search(r"\bVersion:\s*1\.5\.1\b", version.stdout):
        raise BuildError(f"Arduino CLI 1.5.1 required, got: {version.stdout.strip()}")

    install_root = Path.home() / ".local/share/wi-phone-arduino"
    core_root = install_root / "data/packages/esp32/hardware/esp32/1.0.5"
    tools_root = install_root / "data/packages/esp32/tools"
    compiler_root = tools_root / "xtensa-esp32-elf-gcc/1.22.0-97-gc752ad5-5.2.0"
    esptool_root = tools_root / "esptool_py/3.0.0"
    radiohead_metadata = install_root / "user/libraries/RadioHead/library.properties"
    if not core_root.is_dir():
        raise BuildError(f"ESP32 Arduino core 1.0.5 not found: {core_root}")
    if not compiler_root.is_dir():
        raise BuildError(f"expected xtensa compiler not found: {compiler_root}")
    if not esptool_root.is_dir():
        raise BuildError(f"expected esptool_py not found: {esptool_root}")
    if _metadata_value(radiohead_metadata, "version") != "1.120":
        raise BuildError(f"RadioHead 1.120 not found: {radiohead_metadata}")

    idf_header = core_root / "tools/sdk/include/esp32/esp_idf_version.h"
    idf_text = idf_header.read_text(encoding="utf-8", errors="replace") if idf_header.is_file() else ""
    required_idf_defines = (
        r"ESP_IDF_VERSION_MAJOR\s+3\b",
        r"ESP_IDF_VERSION_MINOR\s+3\b",
        r"ESP_IDF_VERSION_PATCH\s+4\b",
    )
    if not all(re.search(pattern, idf_text) for pattern in required_idf_defines):
        raise BuildError(f"ESP-IDF SDK 3.3.4 not found: {idf_header}")


def _compile_command(
    sketch_directory: Path,
    build_directory: Path,
    config_path: Path,
    flavor: Flavor,
    container: str | None,
    doom_sfx: DoomSfxSnapshot | None = None,
    games: bool = False,
) -> list[str]:
    command = [
        *_command_prefix(container),
        "arduino-cli",
        "compile",
        "--config-file",
        os.fspath(config_path),
        "--fqbn",
        FQBN,
        "--build-path",
        os.fspath(build_directory),
        "--clean",
    ]
    for property_value in effective_build_properties(flavor, doom_sfx, games):
        command.extend(("--build-property", property_value))
    linker_script = sketch_directory / Path(DOOM_PSRAM_LINKER_PATH)
    command.extend(
        (
            "--build-property",
            f"compiler.c.elf.flags=-T{linker_script} {PINNED_LINKER_FLAGS}",
        )
    )
    command.extend(
        (
            "--build-property",
            (
                f"compiler.c.elf.extra_flags=-Wl,-Map,{build_directory / 'WiPhone.ino.map'} "
                f"-Wl,--wrap={DOOM_PSRAM_WRAP_SYMBOL}"
            ),
        )
    )
    command.append(os.fspath(sketch_directory))
    return command


def _artifact_candidates(build_directory: Path) -> list[Path]:
    names = (
        "WiPhone.ino.bin",
        "WiPhone.ino.elf",
        "WiPhone.ino.map",
        "WiPhone.ino.partitions.bin",
        "partitions.csv",
    )
    return [build_directory / name for name in names if (build_directory / name).is_file()]


def copy_artifacts_and_write_manifest(
    build_directory: Path,
    output_directory: Path,
    build_manifest_path: Path,
    manifest: Mapping[str, Any],
) -> None:
    candidates = _artifact_candidates(build_directory)
    app_binary = build_directory / "WiPhone.ino.bin"
    if not app_binary.is_file():
        raise BuildError(f"Arduino compile did not produce {app_binary.name}")
    app_size = app_binary.stat().st_size
    if app_size > APP0_MAX_SIZE:
        raise BuildError(
            f"application binary is {app_size} bytes, exceeds app0 maximum {APP0_MAX_SIZE}"
        )

    artifact_entries: list[dict[str, Any]] = []
    for source in candidates:
        target = output_directory / source.name
        shutil.copy2(source, target)
        entry: dict[str, Any] = {
            "path": target.name,
            "sha256": sha256_bytes(target.read_bytes()),
            "size": target.stat().st_size,
        }
        if source == app_binary:
            entry.update(
                {
                    "flash_offset": APP0_OFFSET,
                    "flash_offset_hex": f"0x{APP0_OFFSET:X}",
                    "maximum_size": APP0_MAX_SIZE,
                    "maximum_size_hex": f"0x{APP0_MAX_SIZE:X}",
                }
            )
        artifact_entries.append(entry)

    artifact_manifest = {
        "artifacts": artifact_entries,
        "build_id": manifest["build_id"],
        "build_manifest": {
            "path": build_manifest_path.name,
            "sha256": sha256_bytes(build_manifest_path.read_bytes()),
        },
        "flavor": manifest["identity"]["flavor"],
        "schema": SCHEMA_VERSION,
    }
    write_json(output_directory / "artifact-manifest.json", artifact_manifest)


def _ensure_outside_repository(path: Path, repository: Path, label: str) -> Path:
    resolved = path.expanduser().resolve()
    try:
        resolved.relative_to(repository.resolve())
    except ValueError:
        return resolved
    raise BuildError(f"{label} must be outside the source repository: {resolved}")


@contextlib.contextmanager
def managed_build_directory(temp_root: Path, build_id: str) -> Iterator[Path]:
    if not re.fullmatch(r"B1-[0-9A-F]{16}", build_id):
        raise BuildError(f"invalid build ID for temporary directory: {build_id}")
    directory = temp_root / f"identity-build-{build_id.lower()}"
    marker_name = ".wiphone-managed-build"
    marker_content = build_id + "\n"
    lock_path = directory.with_name(directory.name + ".lock")

    with lock_path.open("a+b") as lock:
        fcntl.flock(lock.fileno(), fcntl.LOCK_EX)
        if directory.exists() or directory.is_symlink():
            marker = directory / marker_name
            if (
                directory.is_symlink()
                or not directory.is_dir()
                or marker.is_symlink()
                or not marker.is_file()
                or marker.read_text(encoding="ascii", errors="strict") != marker_content
            ):
                raise BuildError(f"refusing to replace unmanaged temporary path: {directory}")
            shutil.rmtree(directory)
        directory.mkdir()
        (directory / marker_name).write_text(marker_content, encoding="ascii")
        try:
            yield directory
        finally:
            marker = directory / marker_name
            if (
                directory.is_dir()
                and not directory.is_symlink()
                and marker.is_file()
                and not marker.is_symlink()
                and marker.read_text(encoding="ascii", errors="strict") == marker_content
            ):
                shutil.rmtree(directory)
            else:
                raise BuildError(
                    f"managed temporary directory changed unexpectedly: {directory}"
                )


def _selected_flavors(value: str) -> tuple[Flavor, ...]:
    if value == "regular":
        return (Flavor.REGULAR,)
    if value == "harness":
        return (Flavor.HARNESS,)
    return (Flavor.REGULAR, Flavor.HARNESS)


def validate_generated_profile(repository: Path) -> None:
    generator = repository / "tools/system_benchmark/generate_profile.py"
    if not generator.is_file():
        raise BuildError(f"profile generator not found: {generator}")
    completed = subprocess.run(
        [sys.executable, str(generator), "--check"],
        check=False,
        capture_output=True,
        text=True,
    )
    if completed.returncode != 0:
        detail = completed.stderr.strip() or completed.stdout.strip()
        suffix = f": {detail}" if detail else ""
        raise BuildError(f"generated System Benchmark profile is stale{suffix}")


def parse_arguments(arguments: Sequence[str] | None = None) -> argparse.Namespace:
    repository_default = Path(__file__).resolve().parents[2]
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", required=True, type=Path, help="artifact directory outside repo")
    parser.add_argument(
        "--flavor", choices=("regular", "harness", "both"), default="both"
    )
    parser.add_argument(
        "--manifest-only",
        "--no-compile",
        action="store_true",
        dest="manifest_only",
        help="write identity manifests without Arduino or distrobox",
    )
    parser.add_argument("--repo", type=Path, default=repository_default, help=argparse.SUPPRESS)
    parser.add_argument(
        "--games",
        action="store_true",
        help="include the optional Doom and Gravity Defied ports (BUILD_GAMES)",
    )
    parser.add_argument(
        "--doom-sfx-wad",
        type=Path,
        help="external IWAD/PWAD used only to generate embedded Doom SFX",
    )
    parser.add_argument(
        "--temp-root",
        type=Path,
        default=Path.home() / ".cache/wi-phone",
        help="shared temporary root visible inside distrobox",
    )
    parser.add_argument(
        "--container", default="wi-phone", help="distrobox container name (default: wi-phone)"
    )
    parser.add_argument(
        "--no-distrobox", action="store_true", help="run the installed Arduino CLI directly"
    )
    return parser.parse_args(arguments)


def run(arguments: Sequence[str] | None = None) -> int:
    options = parse_arguments(arguments)
    repository = options.repo.expanduser().resolve()
    if not repository.is_dir():
        raise BuildError(f"repository not found: {repository}")
    validate_generated_profile(repository)
    output_root = _ensure_outside_repository(options.output, repository, "output")
    output_root.mkdir(parents=True, exist_ok=True)

    snapshot = snapshot_repository(repository)
    if options.doom_sfx_wad is not None and not options.games:
        raise BuildError("--doom-sfx-wad only has an effect together with --games")
    doom_sfx = (
        snapshot_doom_sfx(repository, options.doom_sfx_wad)
        if options.doom_sfx_wad is not None
        else None
    )
    flavors = _selected_flavors(options.flavor)
    manifests = {
        flavor: create_build_manifest(snapshot, flavor, doom_sfx, options.games)
        for flavor in flavors
    }
    manifest_paths: dict[Flavor, Path] = {}
    for flavor in flavors:
        flavor_output = output_root / flavor.output_name
        flavor_output.mkdir(parents=True, exist_ok=True)
        manifest_path = flavor_output / "build-manifest.json"
        write_json(manifest_path, manifests[flavor])
        manifest_paths[flavor] = manifest_path
        print(f"{flavor.value}: {manifests[flavor]['build_id']} -> {manifest_path}")

    if options.manifest_only:
        return 0

    temp_root = _ensure_outside_repository(options.temp_root, repository, "temporary root")
    temp_root.mkdir(parents=True, exist_ok=True)
    config_path = Path.home() / ".local/share/wi-phone-arduino/arduino-cli.yaml"
    container = None if options.no_distrobox else options.container
    validate_toolchain(config_path, container)

    for flavor in flavors:
        with managed_build_directory(
            temp_root, manifests[flavor]["build_id"]
        ) as temporary_root:
            flavor_root = temporary_root / flavor.output_name
            flavor_root.mkdir()
            sketch_directory = flavor_root / "WiPhone"
            build_directory = flavor_root / "build"
            stage_sketch(
                sketch_directory,
                snapshot.compiler_inputs,
                manifests[flavor],
                doom_sfx,
            )
            command = _compile_command(
                sketch_directory,
                build_directory,
                config_path,
                flavor,
                container,
                doom_sfx,
                options.games,
            )
            print(f"Compiling {flavor.value}...", flush=True)
            completed = subprocess.run(command, check=False)
            if completed.returncode != 0:
                failed_map = build_directory / "WiPhone.ino.map"
                if failed_map.is_file():
                    shutil.copy2(
                        failed_map,
                        output_root / flavor.output_name / "failed-WiPhone.ino.map",
                    )
                raise BuildError(
                    f"Arduino compile failed for {flavor.value} with exit code "
                    f"{completed.returncode}"
                )
            copy_artifacts_and_write_manifest(
                build_directory,
                output_root / flavor.output_name,
                manifest_paths[flavor],
                manifests[flavor],
            )
    return 0


def main() -> int:
    try:
        return run()
    except (BuildError, OSError) as error:
        print(f"error: {error}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    raise SystemExit(main())
