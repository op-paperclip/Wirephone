#!/usr/bin/env python3
"""Validate and provision the regular WiPhone app plus its private Doom IWAD."""

from __future__ import annotations

import argparse
import hashlib
import json
import subprocess
import sys
from pathlib import Path
from typing import Any

DEFAULT_PORT = Path(
    "/dev/serial/by-id/usb-Silicon_Labs_CP2104_USB_to_UART_Bridge_"
    "Controller_027D43CA-if00-port0"
)
ESPTOOL = Path.home() / (
    ".local/share/wi-phone-arduino/data/packages/esp32/tools/"
    "esptool_py/3.0.0/esptool.py"
)
APP_NAME = "WiPhone.ino.bin"
APP0_ADDRESS = 0x10000
APP0_SIZE = 0x640000
WAD_ADDRESS = 0x300000
WAD_SIZE = 3_412_504
WAD_SHA256 = "e867c9e5bb758e9058a5143c2c22397902110336e4a1100c842ccde12893fc9c"
BUILD_CONFIG_PATH = "src/doom/DoomBuildConfig.h"


class FlashError(RuntimeError):
    pass


def sha256_file(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as source:
        for chunk in iter(lambda: source.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def load_json(path: Path, label: str) -> dict[str, Any]:
    try:
        value = json.loads(path.read_text(encoding="ascii"))
    except (OSError, UnicodeError, json.JSONDecodeError) as error:
        raise FlashError(f"cannot read {label}: {error}") from error
    if not isinstance(value, dict):
        raise FlashError(f"{label} must be an object")
    return value


def validate_sha256(value: Any) -> bool:
    return (
        isinstance(value, str)
        and len(value) == 64
        and all(character in "0123456789abcdef" for character in value)
    )


def validate_artifacts(artifacts: Path, wad: Path) -> tuple[dict[str, Any], Path]:
    artifact_path = artifacts / "artifact-manifest.json"
    build_path = artifacts / "build-manifest.json"
    artifact = load_json(artifact_path, "artifact manifest")
    build = load_json(build_path, "build manifest")

    identity = build.get("identity")
    manifest_sha256 = build.get("manifest_sha256")
    build_id = build.get("build_id")
    if (
        build.get("schema") != 1
        or not isinstance(identity, dict)
        or identity.get("flavor") != "REGULAR"
        or not validate_sha256(manifest_sha256)
        or build_id != f"B1-{manifest_sha256[:16].upper()}"
    ):
        raise FlashError("artifact is not a regular WiPhone build")
    canonical_identity = (
        json.dumps(identity, ensure_ascii=True, separators=(",", ":"), sort_keys=True)
        + "\n"
    ).encode("ascii")
    if hashlib.sha256(canonical_identity).hexdigest() != manifest_sha256:
        raise FlashError("build identity digest mismatch")

    build_reference = artifact.get("build_manifest")
    entries = artifact.get("artifacts")
    if (
        artifact.get("schema") != 1
        or artifact.get("flavor") != "REGULAR"
        or artifact.get("build_id") != build_id
        or not isinstance(build_reference, dict)
        or build_reference.get("path") != build_path.name
        or build_reference.get("sha256") != sha256_file(build_path)
        or not isinstance(entries, list)
    ):
        raise FlashError("artifact manifest does not match the regular build")

    app = artifacts / APP_NAME
    app_entry: dict[str, Any] | None = None
    names: set[str] = set()
    for entry in entries:
        if not isinstance(entry, dict):
            raise FlashError("malformed artifact entry")
        name = entry.get("path")
        digest = entry.get("sha256")
        size = entry.get("size")
        if (
            not isinstance(name, str)
            or Path(name).name != name
            or name in names
            or not validate_sha256(digest)
            or not isinstance(size, int)
            or isinstance(size, bool)
            or size <= 0
        ):
            raise FlashError("invalid artifact entry")
        names.add(name)
        path = artifacts / name
        if (
            not path.is_file()
            or path.stat().st_size != size
            or sha256_file(path) != digest
        ):
            raise FlashError(f"artifact file does not match manifest: {name}")
        if name == APP_NAME:
            app_entry = entry
    if app_entry is None:
        raise FlashError("regular app binary is missing")
    if (
        app_entry.get("flash_offset") != APP0_ADDRESS
        or app_entry.get("maximum_size") != APP0_SIZE
        or APP0_ADDRESS + app.stat().st_size > WAD_ADDRESS
    ):
        raise FlashError("regular app overlaps the private Doom IWAD")

    repository = Path(__file__).resolve().parents[3]
    build_config = repository / BUILD_CONFIG_PATH
    config_digest = sha256_file(build_config)
    inputs = identity.get("inputs")
    if not isinstance(inputs, list) or not any(
        isinstance(entry, dict)
        and entry.get("path") == BUILD_CONFIG_PATH
        and entry.get("sha256") == config_digest
        and entry.get("size") == build_config.stat().st_size
        for entry in inputs
    ):
        raise FlashError("build does not contain the current Doom layout contract")

    if (
        not wad.is_file()
        or wad.stat().st_size != WAD_SIZE
        or sha256_file(wad) != WAD_SHA256
        or WAD_ADDRESS + WAD_SIZE > APP0_ADDRESS + APP0_SIZE
    ):
        raise FlashError("private derived IWAD identity or app0 range mismatch")
    return build, app


def build_flash_command(
    app: Path, wad: Path, port: Path, baud: int, container: str | None
) -> list[str]:
    command = [] if container is None else ["distrobox", "enter", container, "--"]
    command.extend(
        [
            sys.executable if container is None else "python3",
            str(ESPTOOL),
            "--chip",
            "esp32",
            "--port",
            str(port),
            "--baud",
            str(baud),
            "--before",
            "default_reset",
            "--after",
            "hard_reset",
            "write_flash",
            "-z",
            "--flash_mode",
            "dio",
            "--flash_freq",
            "80m",
            "--flash_size",
            "16MB",
            "0x10000",
            str(app),
            "0x300000",
            str(wad),
        ]
    )
    return command


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--artifacts", required=True, type=Path)
    parser.add_argument("--wad", required=True, type=Path)
    parser.add_argument("--port", type=Path, default=DEFAULT_PORT)
    parser.add_argument("--baud", type=int, default=921600)
    parser.add_argument("--container", default="wi-phone")
    parser.add_argument("--no-distrobox", action="store_true")
    options = parser.parse_args()

    try:
        artifacts = options.artifacts.expanduser().resolve()
        wad = options.wad.expanduser().resolve()
        build, app = validate_artifacts(artifacts, wad)
        port = options.port.expanduser()
        if not port.exists():
            raise FlashError(f"serial port not found: {port}")
        if not ESPTOOL.is_file():
            raise FlashError(f"pinned esptool not found: {ESPTOOL}")
        if options.baud <= 0:
            raise FlashError("baud rate must be positive")

        command = build_flash_command(
            app,
            wad,
            port,
            options.baud,
            None if options.no_distrobox else options.container,
        )
        if command.count("write_flash") != 1 or any(
            token in command for token in ("erase_flash", "erase_region")
        ):
            raise FlashError("unsafe flash command construction")
        subprocess.run(command, check=True)
        print(
            f"PROVISIONED bid={build['build_id']} "
            f"app=0x{APP0_ADDRESS:X}-0x{APP0_ADDRESS + app.stat().st_size:X} "
            f"wad=0x{WAD_ADDRESS:X}-0x{WAD_ADDRESS + WAD_SIZE:X}"
        )
        return 0
    except (FlashError, OSError, subprocess.CalledProcessError) as error:
        print(f"error: {error}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    raise SystemExit(main())
