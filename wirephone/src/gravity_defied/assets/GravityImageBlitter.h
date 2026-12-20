/*
 * Indexed image blitter for embedded Gravity Defied assets.
 * This adapter is licensed under GPL-2.0; the game's artwork belongs to
 * Codebrew Software and is not covered by it.
 */
#pragma once

#include "../../../GUI.h"
#include "GravityImages.h"

void gravityDrawImageRegion(LCD& display, const GravityImageAsset& image,
                            int16_t destinationX, int16_t destinationY,
                            uint16_t sourceX, uint16_t sourceY,
                            uint16_t sourceWidth, uint16_t sourceHeight);

inline void gravityDrawImage(LCD& display, const GravityImageAsset& image,
                             int16_t x, int16_t y)
{
  gravityDrawImageRegion(display, image, x, y, 0, 0,
                         image.width, image.height);
}
