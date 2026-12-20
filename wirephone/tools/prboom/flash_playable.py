#!/usr/bin/env python3
"""Validate and provision only playable PrBoom app0 and the private IWAD."""

from __future__ import annotations

import argparse
import hashlib
import json
import subprocess
import sys
from pathlib import Path
from typing import Any

from profile_tools import Profile, ProfileError, load_profile

DEFAULT_PORT = Path(
    "/dev/serial/by-id/usb-Silicon_Labs_CP2104_USB_to_UART_Bridge_"
    "Controller_027D43CA-if00-port0"
)
ESPTOOL = Path.home() / (
    ".local/share/wi-phone-arduino/data/packages/esp32/tools/"
    "esptool_py/3.0.0/esptool.py"
)
APP_NAME = "PrBoomPlayable.ino.bin"
REQUIRED_ARTIFACTS = {
    APP_NAME,
    "PrBoomPlayable.ino.elf",
    "PrBoomPlayable.ino.map",
    "PrBoomPlayable.ino.partitions.bin",
}
APP0_ADDRESS = 0x10000
APP0_SIZE = 0x640000
WAD_ADDRESS = 0x200000
BUILD_ID_PREFIX = "PRBOOM-"


class FlashError(RuntimeError):
    pass


def sha256_file(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as source:
        for chunk in iter(lambda: source.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def validate_artifacts(
    artifacts: Path, wad: Path, profile: Profile
) -> tuple[dict[str, Any], Path]:
    manifest_path = artifacts / "build-manifest.json"
    try:
        manifest = json.loads(manifest_path.read_text(encoding="ascii"))
    except (OSError, UnicodeError, json.JSONDecodeError) as error:
        raise FlashError(f"cannot read build manifest: {error}") from error
    if not isinstance(manifest, dict):
        raise FlashError("build manifest must be an object")

    identity = manifest.get("identity")
    build_id = manifest.get("build_id")
    source_sha256 = manifest.get("sha256")
    if (
        manifest.get("schema") != 1
        or manifest.get("flavor") != "PLAYABLE"
        or not isinstance(identity, dict)
        or identity.get("flavor") != "PLAYABLE"
        or not isinstance(source_sha256, str)
        or len(source_sha256) != 64
        or any(character not in "0123456789abcdef" for character in source_sha256)
        or build_id != f"{BUILD_ID_PREFIX}{source_sha256[:16].upper()}"
    ):
        raise FlashError("artifact is not a valid playable PrBoom build")
    canonical_identity = (
        json.dumps(identity, ensure_ascii=True, separators=(",", ":"), sort_keys=True)
        + "\n"
    ).encode("ascii")
    if hashlib.sha256(canonical_identity).hexdigest() != source_sha256:
        raise FlashError("artifact source identity digest mismatch")
    c_flags = identity.get("c_flags")
    if (
        not isinstance(c_flags, str)
        or "-DWIPHONE_PRBOOM_PLAYABLE" not in c_flags.split()
        or "-DWIPHONE_PRBOOM_BENCHMARK" in c_flags.split()
    ):
        raise FlashError("artifact compile flavor flags are invalid")

    manifest_profile = manifest.get("profile")
    if (
        identity.get("profile_crc32") != profile.crc32
        or identity.get("profile_sha256") != profile.sha256
        or not isinstance(manifest_profile, dict)
        or manifest_profile.get("id") != profile.data["profile_id"]
        or manifest_profile.get("crc32") != profile.crc32
        or manifest_profile.get("sha256") != profile.sha256
    ):
        raise FlashError("artifact profile identity mismatch")

    artifact_entries = manifest.get("artifacts")
    if not isinstance(artifact_entries, list):
        raise FlashError("artifact file list is missing")
    names: set[str] = set()
    for entry in artifact_entries:
        if not isinstance(entry, dict) or set(entry) != {"path", "sha256", "size"}:
            raise FlashError("malformed artifact file entry")
        name = entry["path"]
        digest = entry["sha256"]
        size = entry["size"]
        if (
            not isinstance(name, str)
            or not name
            or Path(name).name != name
            or name in names
            or not isinstance(digest, str)
            or len(digest) != 64
            or any(character not in "0123456789abcdef" for character in digest)
            or not isinstance(size, int)
            or isinstance(size, bool)
            or size <= 0
        ):
            raise FlashError("invalid artifact file identity")
        names.add(name)
        path = artifacts / name
        if (
            not path.is_file()
            or path.stat().st_size != size
            or sha256_file(path) != digest
        ):
            raise FlashError(f"artifact file does not match manifest: {name}")
    if not REQUIRED_ARTIFACTS.issubset(names):
        raise FlashError("playable artifact set is incomplete")

    app = artifacts / APP_NAME
    app_info = manifest.get("app")
    layout = manifest.get("layout")
    wad_info = manifest.get("wad")
    if not all(isinstance(value, dict) for value in (app_info, layout, wad_info)):
        raise FlashError("artifact layout metadata is missing")
    if (
        app_info.get("flash_address") != APP0_ADDRESS
        or app_info.get("size") != app.stat().st_size
        or app_info.get("sha256") != sha256_file(app)
        or app_info.get("end_address") != APP0_ADDRESS + app.stat().st_size
        or app_info.get("end_address") > WAD_ADDRESS
        or app_info.get("maximum_size_before_wad") != WAD_ADDRESS - APP0_ADDRESS
        or layout.get("app_partition_address") != APP0_ADDRESS
        or layout.get("app_partition_size") != APP0_SIZE
        or layout.get("wad_address") != WAD_ADDRESS
        or layout.get("wad_end_address") != WAD_ADDRESS + profile.data["wad"]["size"]
    ):
        raise FlashError("playable app overlaps the IWAD or has an invalid layout")

    if (
        wad_info.get("flash_address") != WAD_ADDRESS
        or wad_info.get("size") != profile.data["wad"]["size"]
        or wad_info.get("sha256") != profile.data["wad"]["sha256"]
        or wad_info.get("metadata_verified") is not True
        or not wad.is_file()
        or wad.stat().st_size != wad_info.get("size")
        or sha256_file(wad) != wad_info.get("sha256")
        or WAD_ADDRESS + wad.stat().st_size > APP0_ADDRESS + APP0_SIZE
    ):
        raise FlashError("private IWAD or app0 layout does not match the manifest")
    return manifest, app


def build_flash_command(
    app: Path,
    wad: Path,
    port: Path,
    baud: int,
    container: str | None,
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
            "0x200000",
            str(wad),
        ]
    )
    return command


def parse_arguments() -> argparse.Namespace:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--artifacts", required=True, type=Path)
    parser.add_argument("--wad", required=True, type=Path)
    parser.add_argument("--port", type=Path, default=DEFAULT_PORT)
    parser.add_argument("--baud", type=int, default=921600)
    parser.add_argument("--container", default="wi-phone")
    parser.add_argument("--no-distrobox", action="store_true")
    return parser.parse_args()


def main() -> int:
    try:
        options = parse_arguments()
        tool_root = Path(__file__).resolve().parent
        profile = load_profile(tool_root / "profile.json")
        artifacts = options.artifacts.expanduser().resolve()
        wad = options.wad.expanduser().resolve()
        manifest, app = validate_artifacts(artifacts, wad, profile)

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
            f"PROVISIONED bid={manifest['build_id']} "
            f"app=0x{APP0_ADDRESS:X}-0x{APP0_ADDRESS + app.stat().st_size:X} "
            f"wad=0x{WAD_ADDRESS:X}-0x{WAD_ADDRESS + wad.stat().st_size:X}"
        )
        return 0
    except (
        FlashError,
        ProfileError,
        OSError,
        KeyError,
        TypeError,
        ValueError,
        subprocess.CalledProcessError,
    ) as error:
        print(f"error: {error}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    raise SystemExit(main())
