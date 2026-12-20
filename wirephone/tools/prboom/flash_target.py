#!/usr/bin/env python3
"""Validate and flash only the standalone PrBoom app0 image and private IWAD."""

from __future__ import annotations

import argparse
import hashlib
import json
import subprocess
import sys
from pathlib import Path

from profile_tools import ProfileError, load_profile

DEFAULT_PORT = Path(
    "/dev/serial/by-id/usb-Silicon_Labs_CP2104_USB_to_UART_Bridge_Controller_027D43CA-if00-port0"
)
ESPTOOL = Path.home() / (
    ".local/share/wi-phone-arduino/data/packages/esp32/tools/"
    "esptool_py/3.0.0/esptool.py"
)
APP0_ADDRESS = 0x10000
APP0_SIZE = 0x640000
WAD_ADDRESS = 0x200000


class FlashError(RuntimeError):
    pass


def sha256_file(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as source:
        for chunk in iter(lambda: source.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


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
        manifest = json.loads(
            (artifacts / "build-manifest.json").read_text(encoding="ascii")
        )
        if (
            manifest.get("schema") != 1
            or not manifest.get("build_id", "").startswith("PRBOOM-")
            or not manifest["profile"]["frozen"]
            or manifest["profile"]["id"] != profile.data["profile_id"]
            or manifest["profile"]["crc32"] != profile.crc32
            or manifest["profile"]["sha256"] != profile.sha256
        ):
            raise FlashError("artifact profile identity does not match the frozen profile")

        app = artifacts / "PrBoomBenchmark.ino.bin"
        app_info = manifest["app"]
        if (
            not app.is_file()
            or app.stat().st_size != app_info["size"]
            or sha256_file(app) != app_info["sha256"]
        ):
            raise FlashError("app artifact does not match build manifest")
        if (
            app_info["flash_address"] != APP0_ADDRESS
            or app_info["end_address"] != APP0_ADDRESS + app_info["size"]
            or app_info["end_address"] > WAD_ADDRESS
            or app_info["maximum_size_before_wad"] != WAD_ADDRESS - APP0_ADDRESS
        ):
            raise FlashError("app artifact overlaps the IWAD or has an invalid layout")

        layout = manifest["layout"]
        wad_info = manifest["wad"]
        wad = options.wad.expanduser().resolve()
        if (
            layout["app_partition_address"] != APP0_ADDRESS
            or layout["app_partition_size"] != APP0_SIZE
            or layout["wad_address"] != WAD_ADDRESS
            or wad_info["flash_address"] != WAD_ADDRESS
            or not wad_info["metadata_verified"]
            or not wad.is_file()
            or wad.stat().st_size != wad_info["size"]
            or sha256_file(wad) != wad_info["sha256"]
            or WAD_ADDRESS + wad_info["size"] > APP0_ADDRESS + APP0_SIZE
        ):
            raise FlashError("private IWAD or app0 layout does not match build manifest")

        port = options.port.expanduser()
        if not port.exists():
            raise FlashError(f"serial port not found: {port}")
        if not ESPTOOL.is_file():
            raise FlashError(f"pinned esptool not found: {ESPTOOL}")

        command = [] if options.no_distrobox else [
            "distrobox", "enter", options.container, "--"
        ]
        command.extend([
            sys.executable if options.no_distrobox else "python3",
            str(ESPTOOL),
            "--chip", "esp32",
            "--port", str(port),
            "--baud", str(options.baud),
            "--before", "default_reset",
            "--after", "hard_reset",
            "write_flash", "-z",
            "--flash_mode", "dio",
            "--flash_freq", "80m",
            "--flash_size", "16MB",
            "0x10000", str(app),
            "0x200000", str(wad),
        ])
        subprocess.run(command, check=True)
        return 0
    except (
        FlashError,
        ProfileError,
        OSError,
        KeyError,
        TypeError,
        ValueError,
        json.JSONDecodeError,
        subprocess.CalledProcessError,
    ) as error:
        print(f"error: {error}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    raise SystemExit(main())
