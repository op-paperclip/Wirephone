#!/usr/bin/env python3
"""Convert Gravity Defied PNG resources into indexed PROGMEM images."""

from pathlib import Path

from PIL import Image


ROOT = Path(__file__).resolve().parents[2]
SOURCE = ROOT.parent / "gravity_defied_cpp" / "assets"
OUTPUT = ROOT / "src" / "gravity_defied" / "assets" / "GravityImages.cpp"

IMAGES = (
    ("sprites.png", "gravitySpriteSheet"),
    ("helmet.png", "gravityHelmetImage"),
    ("engine.png", "gravityEngineImage"),
    ("fender.png", "gravityFenderImage"),
    ("bluearm.png", "gravityBlueArmImage"),
    ("bluebody.png", "gravityBlueBodyImage"),
    ("blueleg.png", "gravityBlueLegImage"),
    ("logo.png", "gravityLogoImage"),
    ("splash.png", "gravitySplashImage"),
    ("raster.png", "gravityRasterImage"),
)


def rgb565(red: int, green: int, blue: int) -> int:
    return ((red >> 3) << 11) | ((green >> 2) << 5) | (blue >> 3)


def rows(values: list[int], width: int, digits: int) -> str:
    output = []
    for offset in range(0, len(values), width):
        encoded = ", ".join(
            f"0x{value:0{digits}x}" for value in values[offset : offset + width]
        )
        output.append(f"  {encoded},")
    return "\n".join(output)


def convert(filename: str, symbol: str) -> str:
    image = Image.open(SOURCE / filename).convert("RGBA")
    rgba = list(image.get_flattened_data())
    has_transparency = any(alpha == 0 for _, _, _, alpha in rgba)
    if any(alpha not in (0, 255) for _, _, _, alpha in rgba):
        raise ValueError(f"{filename} contains partially transparent pixels")

    colors = sorted(
        {
            rgb565(red, green, blue)
            for red, green, blue, alpha in rgba
            if alpha == 255
        }
    )
    palette = ([0] if has_transparency else []) + colors
    if len(palette) > 256:
        raise ValueError(f"{filename} needs {len(palette)} palette entries")

    first_opaque = 1 if has_transparency else 0
    indices = {color: index + first_opaque for index, color in enumerate(colors)}
    pixels = [
        0 if alpha == 0 else indices[rgb565(red, green, blue)]
        for red, green, blue, alpha in rgba
    ]
    transparent = 0 if has_transparency else 0xFF

    return f"""static const uint16_t {symbol}Palette[] PROGMEM = {{
{rows(palette, 12, 4)}
}};

static const uint8_t {symbol}Pixels[] PROGMEM = {{
{rows(pixels, 24, 2)}
}};

const GravityImageAsset {symbol} = {{
  {image.width}, {image.height}, {len(palette)}, 0x{transparent:02x},
  {symbol}Palette, {symbol}Pixels
}};
"""


def main() -> None:
    converted = [convert(filename, symbol) for filename, symbol in IMAGES]
    content = """/*
 * Embedded Gravity Defied indexed images.
 * Generated from gravity_defied_cpp/assets/*.png (GPL-2.0).
 */
#include "GravityImages.h"

%s
""" % "\n".join(converted)
    OUTPUT.write_text(content, encoding="ascii")


if __name__ == "__main__":
    main()
