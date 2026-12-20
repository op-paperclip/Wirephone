/*
 * Indexed image blitter for embedded Gravity Defied assets.
 * This adapter is licensed under GPL-2.0; the game's artwork belongs to
 * Codebrew Software and is not covered by it.
 */
#include "GravityImageBlitter.h"

void gravityDrawImageRegion(LCD& display, const GravityImageAsset& image,
                            int16_t destinationX, int16_t destinationY,
                            uint16_t sourceX, uint16_t sourceY,
                            uint16_t sourceWidth, uint16_t sourceHeight)
{
  if (sourceX >= image.width || sourceY >= image.height ||
      sourceWidth == 0 || sourceHeight == 0) {
    return;
  }

  if (sourceWidth > image.width - sourceX) {
    sourceWidth = image.width - sourceX;
  }
  if (sourceHeight > image.height - sourceY) {
    sourceHeight = image.height - sourceY;
  }

  if (destinationX < 0) {
    uint16_t clipped = static_cast<uint16_t>(-destinationX);
    if (clipped >= sourceWidth) {
      return;
    }
    sourceX += clipped;
    sourceWidth -= clipped;
    destinationX = 0;
  }
  if (destinationY < 0) {
    uint16_t clipped = static_cast<uint16_t>(-destinationY);
    if (clipped >= sourceHeight) {
      return;
    }
    sourceY += clipped;
    sourceHeight -= clipped;
    destinationY = 0;
  }

  int16_t displayWidth = display.width();
  int16_t displayHeight = display.height();
  if (destinationX >= displayWidth || destinationY >= displayHeight) {
    return;
  }
  if (sourceWidth > static_cast<uint16_t>(displayWidth - destinationX)) {
    sourceWidth = displayWidth - destinationX;
  }
  if (sourceHeight > static_cast<uint16_t>(displayHeight - destinationY)) {
    sourceHeight = displayHeight - destinationY;
  }

  for (uint16_t row = 0; row < sourceHeight; ++row) {
    uint32_t sourceOffset =
        static_cast<uint32_t>(sourceY + row) * image.width + sourceX;
    for (uint16_t column = 0; column < sourceWidth; ++column) {
      uint8_t paletteIndex = pgm_read_byte(image.pixels + sourceOffset + column);
      if (paletteIndex == image.transparentIndex ||
          paletteIndex >= image.paletteSize) {
        continue;
      }
      uint16_t color = pgm_read_word(image.palette + paletteIndex);
      display.drawPixel(destinationX + column, destinationY + row, color);
    }
  }
}
