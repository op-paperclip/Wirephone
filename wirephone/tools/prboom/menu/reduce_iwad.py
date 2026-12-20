#!/usr/bin/env python3
"""Create a deterministic private no-audio Doom shareware IWAD."""

from __future__ import annotations

import argparse
import hashlib
import os
import struct
from pathlib import Path

SOURCE_SIZE = 4_196_020
SOURCE_SHA256 = "1d7d43be501e67d927e415e0b8f3e29c3bf33075e859721816f652a526cac771"
AUDIO_PREFIXES = (b"D_", b"DS", b"DP")


class WadError(RuntimeError):
    pass


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def parse_iwad(data: bytes) -> list[tuple[int, int, bytes]]:
    if len(data) != SOURCE_SIZE or sha256_bytes(data) != SOURCE_SHA256:
        raise WadError("source IWAD identity mismatch")
    if len(data) < 12:
        raise WadError("truncated IWAD header")
    magic, lump_count, directory_offset = struct.unpack_from("<4sII", data)
    if magic != b"IWAD" or directory_offset > len(data):
        raise WadError("invalid IWAD header")
    directory_size = lump_count * 16
    if directory_size > len(data) - directory_offset:
        raise WadError("IWAD directory exceeds source bounds")

    entries: list[tuple[int, int, bytes]] = []
    for index in range(lump_count):
        offset = directory_offset + index * 16
        lump_offset, lump_size, name = struct.unpack_from("<II8s", data, offset)
        if lump_offset > len(data) or lump_size > len(data) - lump_offset:
            raise WadError("IWAD lump exceeds source bounds")
        entries.append((lump_offset, lump_size, name))
    return entries


def reduce_iwad(source: bytes) -> tuple[bytes, int, int]:
    entries = parse_iwad(source)
    output = bytearray(12)
    reduced: list[tuple[int, int, bytes]] = []
    removed_count = 0
    removed_bytes = 0

    for lump_offset, lump_size, name in entries:
        normalized = name.rstrip(b"\0").upper()
        remove = any(normalized.startswith(prefix) for prefix in AUDIO_PREFIXES)
        new_offset = len(output)
        new_size = 0 if remove else lump_size
        if remove:
            removed_count += 1
            removed_bytes += lump_size
        elif lump_size:
            output.extend(source[lump_offset : lump_offset + lump_size])
            while len(output) & 3:
                output.append(0)
        reduced.append((new_offset, new_size, name))

    directory_offset = len(output)
    for lump_offset, lump_size, name in reduced:
        output.extend(struct.pack("<II8s", lump_offset, lump_size, name))
    struct.pack_into("<4sII", output, 0, b"IWAD", len(reduced), directory_offset)
    return bytes(output), removed_count, removed_bytes


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    parser.add_argument("output", type=Path)
    options = parser.parse_args()

    source = options.source.expanduser().resolve()
    output = options.output.expanduser().resolve()
    repository = Path(__file__).resolve().parents[3]
    try:
        output.relative_to(repository)
    except ValueError:
        pass
    else:
        raise WadError("private derived IWAD must remain outside the repository")
    if output.exists():
        raise WadError(f"output already exists: {output}")

    reduced, removed_count, removed_bytes = reduce_iwad(source.read_bytes())
    output.parent.mkdir(parents=True, exist_ok=True)
    temporary = output.with_name(output.name + ".part")
    if temporary.exists():
        raise WadError(f"temporary output already exists: {temporary}")
    try:
        temporary.write_bytes(reduced)
        os.replace(temporary, output)
    finally:
        if temporary.exists():
            temporary.unlink()

    print(
        f"size={len(reduced)} sha256={sha256_bytes(reduced)} "
        f"removed_lumps={removed_count} removed_bytes={removed_bytes}"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
