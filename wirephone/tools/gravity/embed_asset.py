#!/usr/bin/env python3
"""Convert levels.mrg into the WiPhone PROGMEM source file."""

from pathlib import Path


ROOT = Path(__file__).resolve().parents[2]
SOURCE = ROOT.parent / "gravity_defied_cpp" / "assets" / "levels.mrg"
OUTPUT = ROOT / "src" / "gravity_defied" / "assets" / "GravityLevels.cpp"


def main() -> None:
    data = SOURCE.read_bytes()
    rows = []
    for offset in range(0, len(data), 16):
        values = ", ".join(f"0x{value:02x}" for value in data[offset : offset + 16])
        rows.append(f"  {values},")

    content = """/*
 * Embedded Gravity Defied level archive.
 * Generated from gravity_defied_cpp/assets/levels.mrg (GPL-2.0).
 */
#include \"GravityLevels.h\"

const uint8_t gravityLevelsMrg[] PROGMEM = {
%s
};

const size_t gravityLevelsMrgSize = sizeof(gravityLevelsMrg);
""" % "\n".join(rows)
    OUTPUT.write_text(content, encoding="ascii")


if __name__ == "__main__":
    main()
