#!/usr/bin/env python3
"""Validate and flash only the standalone FPDoom app0 image and private IWAD."""

from __future__ import annotations

import argparse
import hashlib
import json
import subprocess
import sys
from pathlib import Path

DEFAULT_PORT = Path(
    "/dev/serial/by-id/usb-Silicon_Labs_CP2104_USB_to_UART_Bridge_Controller_027D43CA-if00-port0"
)
ESPTOOL = Path.home() / (
    ".local/share/wi-phone-arduino/data/packages/esp32/tools/"
    "esptool_py/3.0.0/esptool.py"
)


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
    parser.add_argument("--allow-prefreeze", action="store_true")
    parser.add_argument("--container", default="wi-phone")
    parser.add_argument("--no-distrobox", action="store_true")
    return parser.parse_args()


def main() -> int:
    try:
        options = parse_arguments()
        artifacts = options.artifacts.expanduser().resolve()
        manifest_path = artifacts / "build-manifest.json"
        manifest = json.loads(manifest_path.read_text(encoding="ascii"))
        if not manifest["profile"]["frozen"] and not options.allow_prefreeze:
            raise FlashError("refusing a pre-freeze benchmark image")

        app = artifacts / "FPDoomBenchmark.ino.bin"
        app_info = manifest["app"]
        if (
            not app.is_file()
            or app.stat().st_size != app_info["size"]
            or sha256_file(app) != app_info["sha256"]
        ):
            raise FlashError("app artifact does not match build manifest")
        if app_info["flash_address"] != 0x10000:
            raise FlashError("unexpected app flash address")
        if app.stat().st_size > app_info["maximum_size_before_wad"]:
            raise FlashError("app artifact overlaps the IWAD range")

        wad = options.wad.expanduser().resolve()
        wad_info = manifest["wad"]
        if (
            not wad.is_file()
            or wad.stat().st_size != wad_info["size"]
            or sha256_file(wad) != wad_info["sha256"]
        ):
            raise FlashError("private IWAD does not match build manifest")
        if wad_info["flash_address"] != 0x200000:
            raise FlashError("unexpected IWAD flash address")
        if wad_info["flash_address"] + wad.stat().st_size > 0x650000:
            raise FlashError("IWAD range is outside app0")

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
            "--chip",
            "esp32",
            "--port",
            str(port),
            "--baud",
            str(options.baud),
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
        ])
        subprocess.run(command, check=True)
        return 0
    except (
        FlashError,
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
