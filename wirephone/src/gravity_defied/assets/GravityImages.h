/*
 * Embedded Gravity Defied indexed images.
 * Artwork from the original Gravity Defied (J2ME, 2004) belongs to Codebrew
 * Software; it is not covered by this port's GPL-2.0 licence.
 */
#pragma once

#include <Arduino.h>
#include <stdint.h>

struct GravityImageAsset {
  uint16_t width;
  uint16_t height;
  uint16_t paletteSize;
  uint8_t transparentIndex;
  const uint16_t* palette;
  const uint8_t* pixels;
};

extern const GravityImageAsset gravitySpriteSheet;
extern const GravityImageAsset gravityHelmetImage;
extern const GravityImageAsset gravityEngineImage;
extern const GravityImageAsset gravityFenderImage;
extern const GravityImageAsset gravityBlueArmImage;
extern const GravityImageAsset gravityBlueBodyImage;
extern const GravityImageAsset gravityBlueLegImage;
extern const GravityImageAsset gravityLogoImage;
extern const GravityImageAsset gravitySplashImage;
extern const GravityImageAsset gravityRasterImage;
