#!/usr/bin/env python3
"""Restore regular firmware across the complete app0 partition without erasing elsewhere."""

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
APP0_SIZE = 0x640000


class RestoreError(RuntimeError):
    pass


def sha256_range(path: Path, size: int | None = None) -> str:
    digest = hashlib.sha256()
    remaining = size
    with path.open("rb") as source:
        while remaining is None or remaining:
            request = 1024 * 1024 if remaining is None else min(remaining, 1024 * 1024)
            chunk = source.read(request)
            if not chunk:
                break
            digest.update(chunk)
            if remaining is not None:
                remaining -= len(chunk)
    if remaining:
        raise RestoreError("restoration image is truncated")
    return digest.hexdigest()


def tail_is_erased(path: Path, offset: int) -> bool:
    with path.open("rb") as source:
        source.seek(offset)
        for chunk in iter(lambda: source.read(1024 * 1024), b""):
            if chunk != b"\xFF" * len(chunk):
                return False
    return True


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--manifest", required=True, type=Path)
    parser.add_argument("--port", type=Path, default=DEFAULT_PORT)
    parser.add_argument("--baud", type=int, default=921600)
    parser.add_argument("--container", default="wi-phone")
    parser.add_argument("--no-distrobox", action="store_true")
    options = parser.parse_args()

    try:
        manifest_path = options.manifest.expanduser().resolve()
        manifest = json.loads(manifest_path.read_text(encoding="ascii"))
        image_name = manifest["padded_image"]["path"]
        if Path(image_name).name != image_name:
            raise RestoreError("invalid restoration image path")
        image = manifest_path.parent / image_name
        app = manifest["regular_app"]
        padded = manifest["padded_image"]
        if (
            manifest["app0_address"] != 0x10000
            or padded["size"] != APP0_SIZE
            or not isinstance(app["size"], int)
            or app["size"] <= 0
            or app["size"] > APP0_SIZE
        ):
            raise RestoreError("invalid app0 restoration layout")
        if not image.is_file() or image.stat().st_size != APP0_SIZE:
            raise RestoreError("invalid padded restoration image")
        if sha256_range(image) != padded["sha256"]:
            raise RestoreError("padded restoration SHA-256 mismatch")
        if sha256_range(image, app["size"]) != app["sha256"]:
            raise RestoreError("embedded regular app SHA-256 mismatch")
        if not tail_is_erased(image, app["size"]):
            raise RestoreError("restoration tail is not fully erased")
        with image.open("rb") as restored:
            if restored.read(1) != b"\xE9":
                raise RestoreError("restoration image is not an ESP32 app")

        port = options.port.expanduser()
        if not port.exists():
            raise RestoreError(f"serial port not found: {port}")
        if not ESPTOOL.is_file():
            raise RestoreError(f"pinned esptool not found: {ESPTOOL}")

        command = [] if options.no_distrobox else [
            "distrobox", "enter", options.container, "--"
        ]
        command.extend(
            [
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
                str(image),
            ]
        )
        subprocess.run(command, check=True)
        return 0
    except (
        OSError,
        KeyError,
        TypeError,
        ValueError,
        json.JSONDecodeError,
        RestoreError,
        subprocess.CalledProcessError,
    ) as error:
        print(f"error: {error}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    raise SystemExit(main())
