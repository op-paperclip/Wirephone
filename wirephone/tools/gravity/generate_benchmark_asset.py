#!/usr/bin/env python3
"""Generate the dedicated deterministic Gravity Defied benchmark level."""

from __future__ import annotations

import argparse
from pathlib import Path
import struct
import sys
import zlib

ROOT = Path(__file__).resolve().parents[2]
OUTPUT_DIR = ROOT / "src" / "gravity_defied" / "benchmark"
HEADER = OUTPUT_DIR / "GravityBenchmarkAsset.h"
SOURCE = OUTPUT_DIR / "GravityBenchmarkAsset.cpp"

SCALE = 8192
NAME = b"MRG_Bench"
BASE_START = -256
BASE_END = 2048
BASE_STEP = 32
DENSE_CENTER = 1024
DENSE_RADIUS = 128
FINISH_VERTEX_X = 1017
WAVE = (0, -2, -4, -6, -8, -6, -4, -2, 0, 2, 4, 6, 8, 6, 4, 2)


def trunc_zero(numerator: int, denominator: int) -> int:
    if numerator >= 0:
        return numerator // denominator
    return -((-numerator) // denominator)


def terrain_y(x: int) -> int:
    index = (x - BASE_START) // BASE_STEP
    left = BASE_START + BASE_STEP * index
    y0 = WAVE[index % len(WAVE)]
    y1 = WAVE[(index + 1) % len(WAVE)]
    return y0 + trunc_zero((y1 - y0) * (x - left), BASE_STEP)


def terrain_points() -> list[tuple[int, int]]:
    coarse = range(BASE_START, BASE_END + 1, BASE_STEP)
    dense = range(DENSE_CENTER - DENSE_RADIUS,
                  DENSE_CENTER + DENSE_RADIUS + 1)
    return [(x, terrain_y(x)) for x in sorted(set(coarse) | set(dense))]


def encode_level(points: list[tuple[int, int]]) -> bytes:
    if not 2 <= len(points) <= 1024:
        raise ValueError("benchmark terrain point count is outside loader limits")
    if any(left[0] >= right[0] for left, right in zip(points, points[1:])):
        raise ValueError("benchmark terrain X coordinates are not increasing")
    if not any(x == FINISH_VERTEX_X for x, _ in points):
        raise ValueError("finish vertex is absent from benchmark terrain")

    payload = bytearray(b"\x33")
    payload.extend(struct.pack(
        ">iiiihii",
        0 * SCALE,
        15 * SCALE,
        (FINISH_VERTEX_X - 1) * SCALE,
        0,
        len(points),
        points[0][0],
        points[0][1],
    ))

    previous_x, previous_y = points[0]
    for x, y in points[1:]:
        dx = x - previous_x
        dy = y - previous_y
        if -128 <= dx <= 127 and dx != -1 and -128 <= dy <= 127:
            payload.extend(struct.pack(">bb", dx, dy))
        else:
            payload.extend(b"\xff")
            payload.extend(struct.pack(">ii", x, y))
        previous_x, previous_y = x, y
    return bytes(payload)


def generate_mrg() -> bytes:
    points = terrain_points()
    payload = encode_level(points)
    entry_size = 4 + 4 + len(NAME) + 1
    payload_offset = 3 * entry_size
    entry = struct.pack(">ii", 1, payload_offset) + NAME + b"\0"
    archive = entry * 3 + payload
    validate_mrg(archive)
    return archive


def read_i32(data: bytes, offset: int) -> tuple[int, int]:
    return struct.unpack_from(">i", data, offset)[0], offset + 4


def validate_mrg(data: bytes) -> None:
    position = 0
    offsets: list[int] = []
    for _ in range(3):
        count, position = read_i32(data, position)
        if count != 1:
            raise ValueError("benchmark archive must contain one level per set")
        payload_offset, position = read_i32(data, position)
        terminator = data.find(b"\0", position, position + 40)
        if terminator < 0:
            raise ValueError("benchmark level name is not terminated")
        if data[position:terminator] != NAME:
            raise ValueError("benchmark level name changed unexpectedly")
        position = terminator + 1
        offsets.append(payload_offset)

    if len(set(offsets)) != 1 or offsets[0] != position:
        raise ValueError("benchmark payload offsets do not match directory size")
    if data[position] != 0x33:
        raise ValueError("benchmark payload marker is invalid")

    cursor = position + 1
    _, _, _, _, point_count, first_x, first_y = struct.unpack_from(
        ">iiiihii", data, cursor)
    cursor += struct.calcsize(">iiiihii")
    points = [(first_x, first_y)]
    while len(points) < point_count:
        dx = struct.unpack_from(">b", data, cursor)[0]
        cursor += 1
        if dx == -1:
            x, y = struct.unpack_from(">ii", data, cursor)
            cursor += 8
        else:
            dy = struct.unpack_from(">b", data, cursor)[0]
            cursor += 1
            x = points[-1][0] + dx
            y = points[-1][1] + dy
        if x <= points[-1][0]:
            raise ValueError("decoded benchmark terrain is not increasing")
        points.append((x, y))
    if cursor != len(data):
        raise ValueError("benchmark payload has trailing or unread bytes")
    if points != terrain_points():
        raise ValueError("benchmark terrain changed during encoding")


def header_text() -> str:
    return """/*
 * Generated deterministic Gravity Defied benchmark level.
 * Licensed under GPL-2.0.
 */
#pragma once

#include \"../../../config.h\"

#if defined(WIPHONE_TEST_HARNESS) && defined(BUILD_GAMES)

#include <Arduino.h>
#include <stddef.h>

extern const uint8_t gravityBenchmarkLevelsMrg[] PROGMEM;
extern const size_t gravityBenchmarkLevelsMrgSize;

#endif
"""


def source_text(data: bytes) -> str:
    lines = []
    for start in range(0, len(data), 12):
        chunk = data[start:start + 12]
        lines.append("  " + ", ".join(f"0x{value:02x}" for value in chunk) + ",")
    body = "\n".join(lines)
    return f"""/*
 * Generated deterministic Gravity Defied benchmark level.
 * Source: tools/gravity/generate_benchmark_asset.py
 * Licensed under GPL-2.0.
 */
#include \"GravityBenchmarkAsset.h\"

#if defined(WIPHONE_TEST_HARNESS) && defined(BUILD_GAMES)

const uint8_t gravityBenchmarkLevelsMrg[] PROGMEM = {{
{body}
}};

const size_t gravityBenchmarkLevelsMrgSize = sizeof(gravityBenchmarkLevelsMrg);

#endif
"""


def update_file(path: Path, content: str, check: bool) -> bool:
    if check:
        return path.exists() and path.read_text(encoding="utf-8") == content
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(content, encoding="utf-8")
    return True


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--check", action="store_true",
                        help="fail if generated files are not current")
    args = parser.parse_args()

    data = generate_mrg()
    outputs = ((HEADER, header_text()), (SOURCE, source_text(data)))
    current = all(update_file(path, content, args.check) for path, content in outputs)
    if args.check and not current:
        print("benchmark asset is not up to date", file=sys.stderr)
        return 1
    print(
        f"benchmark asset: {len(data)} bytes, {len(terrain_points())} points, "
        f"finish_x={FINISH_VERTEX_X}, crc32={zlib.crc32(data) & 0xffffffff:08X}"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
