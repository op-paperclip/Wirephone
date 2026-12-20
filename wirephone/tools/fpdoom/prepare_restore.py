#!/usr/bin/env python3
"""Create a verified full-app0 regular-firmware restoration image."""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import sys
from pathlib import Path

APP0_SIZE = 0x640000


class RestoreError(RuntimeError):
    pass


def sha256_file(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as source:
        for chunk in iter(lambda: source.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--regular-bin", required=True, type=Path)
    parser.add_argument("--expected-sha256", required=True)
    parser.add_argument("--output", required=True, type=Path)
    options = parser.parse_args()

    try:
        source = options.regular_bin.expanduser().resolve()
        output = options.output.expanduser().resolve()
        manifest_path = output.with_suffix(output.suffix + ".json")
        if output.exists() or manifest_path.exists():
            raise RestoreError("output or restoration manifest already exists")
        if not source.is_file() or source.stat().st_size > APP0_SIZE:
            raise RestoreError("invalid regular app binary")
        if sha256_file(source) != options.expected_sha256.lower():
            raise RestoreError("regular app SHA-256 mismatch")
        with source.open("rb") as binary:
            if binary.read(1) != b"\xE9":
                raise RestoreError("regular app is not an ESP32 image")

        output.parent.mkdir(parents=True, exist_ok=True)
        with source.open("rb") as binary, output.open("xb") as restored:
            for chunk in iter(lambda: binary.read(1024 * 1024), b""):
                restored.write(chunk)
            remaining = APP0_SIZE - source.stat().st_size
            fill = b"\xFF" * (1024 * 1024)
            while remaining:
                chunk = min(remaining, len(fill))
                restored.write(fill[:chunk])
                remaining -= chunk
            restored.flush()
            os.fsync(restored.fileno())
        output.chmod(0o600)

        manifest = {
            "app0_address": 0x10000,
            "padded_image": {
                "path": output.name,
                "sha256": sha256_file(output),
                "size": output.stat().st_size,
            },
            "regular_app": {
                "sha256": options.expected_sha256.lower(),
                "size": source.stat().st_size,
            },
            "schema": 1,
        }
        manifest_path.write_text(
            json.dumps(manifest, indent=2, sort_keys=True) + "\n", encoding="ascii"
        )
        manifest_path.chmod(0o600)
        print(f"restore image -> {output}")
        return 0
    except (OSError, RestoreError) as error:
        print(f"error: {error}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    raise SystemExit(main())
