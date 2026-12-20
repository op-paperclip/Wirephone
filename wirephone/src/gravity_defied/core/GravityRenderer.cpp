/*
 * Gravity Defied renderer adapted for the WiPhone TFT framebuffer.
 * Derived from gravity_defied_cpp, licensed under GPL-2.0.
 */
#include "GravityRenderer.h"

#include <math.h>

#include "MathF16.h"
#include "../assets/GravityImageBlitter.h"

namespace {
enum {
  CLIP_LEFT = 1,
  CLIP_RIGHT = 2,
  CLIP_TOP = 4,
  CLIP_BOTTOM = 8
};

const uint8_t SPRITE_X[] = {
  0, 0, 15, 15, 15, 0, 6, 12, 18, 18, 25, 25, 25, 37, 37, 37, 15, 32
};
const uint8_t SPRITE_Y[] = {
  10, 25, 16, 20, 10, 0, 0, 0, 8, 0, 0, 6, 12, 0, 6, 12, 29, 18
};
const uint8_t SPRITE_WIDTH[] = {
  15, 15, 8, 8, 3, 6, 6, 6, 7, 7, 12, 12, 12, 12, 12, 12, 16, 17
};
const uint8_t SPRITE_HEIGHT[] = {
  15, 15, 4, 4, 3, 10, 10, 10, 8, 8, 6, 6, 6, 6, 6, 6, 11, 22
};
const uint8_t START_FLAG_FRAMES[] = { 12, 10, 11, 10 };
const uint8_t FINISH_FLAG_FRAMES[] = { 14, 13, 15, 13 };

int spriteForAngle(int angleF16, int offsetF16, int periodF16,
                   int frameCount, bool reverse) {
  angleF16 += offsetF16;
  while (angleF16 < 0) {
    angleF16 += periodF16;
  }
  while (angleF16 >= periodF16) {
    angleF16 -= periodF16;
  }
  if (reverse) {
    angleF16 = periodF16 - angleF16;
  }
  int frame = static_cast<int>(
      (static_cast<int64_t>(angleF16) * frameCount) / periodF16);
  return frame < frameCount - 1 ? frame : frameCount - 1;
}

int clipCode(int x, int y, int width, int height) {
  int code = 0;
  if (x < 0) {
    code |= CLIP_LEFT;
  } else if (x >= width) {
    code |= CLIP_RIGHT;
  }
  if (y < 0) {
    code |= CLIP_TOP;
  } else if (y >= height) {
    code |= CLIP_BOTTOM;
  }
  return code;
}
}

GravityRenderer::GravityRenderer(TFT_eSPI& target, int width, int height)
  : dx(0), dy(0), target(target), viewportWidth(width),
    viewportHeight(height), color(TFT_BLACK), animationTimeMs(0) {}

void GravityRenderer::setColor(int newColor) {
  color = static_cast<uint16_t>(newColor);
}

void GravityRenderer::setColor(int red, int green, int blue) {
  color = static_cast<uint16_t>(((red & 0xf8) << 8) |
                                ((green & 0xfc) << 3) |
                                (blue >> 3));
}

void GravityRenderer::setAnimationTime(uint32_t timeMs) {
  animationTimeMs = timeMs;
}

void GravityRenderer::clearScreenWithWhite() {
  target.fillScreen(TFT_WHITE);
}

int GravityRenderer::screenX(int worldX) const {
  return worldX + dx;
}

int GravityRenderer::screenY(int worldY) const {
  return -worldY + dy;
}

void GravityRenderer::drawSprite(int sprite, int destinationX,
                                 int destinationY) {
  if (sprite < 0 || sprite >= static_cast<int>(sizeof(SPRITE_X))) {
    return;
  }
  gravityDrawImageRegion(target, gravitySpriteSheet,
                         destinationX, destinationY,
                         SPRITE_X[sprite], SPRITE_Y[sprite],
                         SPRITE_WIDTH[sprite], SPRITE_HEIGHT[sprite]);
}

void GravityRenderer::drawAngleFrame(const GravityImageAsset& image,
                                     int frameWidth, int frameHeight,
                                     int frame, int centerX, int centerY) {
  gravityDrawImageRegion(target, image,
                         centerX - frameWidth / 2,
                         centerY - frameHeight / 2,
                         (frame % 6) * frameWidth,
                         (frame / 6) * frameHeight,
                         frameWidth, frameHeight);
}

bool GravityRenderer::clipLine(int& x1, int& y1, int& x2, int& y2) const {
  for (;;) {
    int code1 = clipCode(x1, y1, viewportWidth, viewportHeight);
    int code2 = clipCode(x2, y2, viewportWidth, viewportHeight);
    if (!(code1 | code2)) {
      return true;
    }
    if (code1 & code2) {
      return false;
    }

    int code = code1 ? code1 : code2;
    int x = 0;
    int y = 0;
    if (code & CLIP_TOP) {
      if (y2 == y1) {
        return false;
      }
      x = x1 + static_cast<int>((static_cast<int64_t>(x2 - x1) * -y1) /
                                (y2 - y1));
      y = 0;
    } else if (code & CLIP_BOTTOM) {
      if (y2 == y1) {
        return false;
      }
      y = viewportHeight - 1;
      x = x1 + static_cast<int>((static_cast<int64_t>(x2 - x1) * (y - y1)) /
                                (y2 - y1));
    } else if (code & CLIP_RIGHT) {
      if (x2 == x1) {
        return false;
      }
      x = viewportWidth - 1;
      y = y1 + static_cast<int>((static_cast<int64_t>(y2 - y1) * (x - x1)) /
                                (x2 - x1));
    } else {
      if (x2 == x1) {
        return false;
      }
      x = 0;
      y = y1 + static_cast<int>((static_cast<int64_t>(y2 - y1) * -x1) /
                                (x2 - x1));
    }

    if (code == code1) {
      x1 = x;
      y1 = y;
    } else {
      x2 = x;
      y2 = y;
    }
  }
}

void GravityRenderer::drawLine(int x1, int y1, int x2, int y2) {
  x1 = screenX(x1);
  y1 = screenY(y1);
  x2 = screenX(x2);
  y2 = screenY(y2);
  if (clipLine(x1, y1, x2, y2)) {
    target.drawLine(x1, y1, x2, y2, color);
  }
}

void GravityRenderer::drawLineF16(int x1F16, int y1F16,
                                  int x2F16, int y2F16) {
  drawLine(static_cast<int>((static_cast<int64_t>(x1F16) * 4) >> 16),
           static_cast<int>((static_cast<int64_t>(y1F16) * 4) >> 16),
           static_cast<int>((static_cast<int64_t>(x2F16) * 4) >> 16),
           static_cast<int>((static_cast<int64_t>(y2F16) * 4) >> 16));
}

void GravityRenderer::drawWorldCircle(int x, int y, int radius,
                                      uint16_t drawColor) {
  if (radius < 1) {
    radius = 1;
  }
  int sx = screenX(x);
  int sy = screenY(y);
  if (sx + radius < 0 || sy + radius < 0 ||
      sx - radius >= viewportWidth || sy - radius >= viewportHeight) {
    return;
  }
  target.drawCircle(sx, sy, radius, drawColor);
}

void GravityRenderer::drawCircle(int x, int y, int size) {
  drawWorldCircle(x, y, size / 2, color);
}

void GravityRenderer::method_142(int x, int y, int radius, int angleF16) {
  const float radiansToDegrees = 57.2957795f;
  const float degreesToRadians = 0.0174532925f;
  float startDegrees = -static_cast<float>(angleF16) / 65536.0f *
                       radiansToDegrees + 170.0f;
  ++radius;

  int previousX = 0;
  int previousY = 0;
  for (int step = 0; step <= 90; step += 6) {
    float angle = (startDegrees + step) * degreesToRadians;
    int currentX = screenX(x) + static_cast<int>(roundf(cosf(angle) * radius));
    int currentY = screenY(y) + static_cast<int>(roundf(sinf(angle) * radius));
    if (step) {
      int x1 = previousX;
      int y1 = previousY;
      int x2 = currentX;
      int y2 = currentY;
      if (clipLine(x1, y1, x2, y2)) {
        target.drawLine(x1, y1, x2, y2, color);
      }
    }
    previousX = currentX;
    previousY = currentY;
  }
}

void GravityRenderer::drawWheelTires(int x, int y, int wheelIsThin) {
  int sprite = wheelIsThin == 1 ? 0 : 1;
  drawSprite(sprite,
             screenX(x) - SPRITE_WIDTH[sprite] / 2,
             screenY(y) - SPRITE_HEIGHT[sprite] / 2);
}

void GravityRenderer::renderStartFlag(int x, int y) {
  uint16_t previous = color;
  color = TFT_BLACK;
  drawLine(x, y, x, y + 32);
  int frame = static_cast<int>((animationTimeMs / 250u) & 3u);
  drawSprite(START_FLAG_FRAMES[frame], screenX(x), screenY(y) - 32);
  color = previous;
}

void GravityRenderer::renderFinishFlag(int x, int y) {
  uint16_t previous = color;
  color = TFT_BLACK;
  drawLine(x, y, x, y + 32);
  int frame = static_cast<int>((animationTimeMs / 250u) & 3u);
  drawSprite(FINISH_FLAG_FRAMES[frame], screenX(x), screenY(y) - 32);
  color = previous;
}

void GravityRenderer::renderBodyPart(int x1F16, int y1F16,
                                     int x2F16, int y2F16,
                                     int bodyPart) {
  renderBodyPart(x1F16, y1F16, x2F16, y2F16, bodyPart, 32768);
}

void GravityRenderer::renderBodyPart(int x1F16, int y1F16,
                                     int x2F16, int y2F16,
                                     int bodyPart, int time) {
  if (bodyPart < 0 || bodyPart > 2) {
    return;
  }
  int worldX = static_cast<int>(
      ((static_cast<int64_t>(x2F16) * time >> 16) +
       (static_cast<int64_t>(x1F16) * (65536 - time) >> 16)) >> 16);
  int worldY = static_cast<int>(
      ((static_cast<int64_t>(y2F16) * time >> 16) +
       (static_cast<int64_t>(y1F16) * (65536 - time) >> 16)) >> 16);
  int angle = MathF16::atan2F16(x2F16 - x1F16, y2F16 - y1F16);
  int frame = spriteForAngle(angle, 0, 205887, 16, false);

  const GravityImageAsset* images[] = {
    &gravityBlueArmImage, &gravityBlueLegImage, &gravityBlueBodyImage
  };
  const uint8_t widths[] = { 8, 12, 10 };
  const uint8_t heights[] = { 8, 12, 10 };
  drawAngleFrame(*images[bodyPart], widths[bodyPart], heights[bodyPart], frame,
                 screenX(worldX), screenY(worldY));
}

void GravityRenderer::drawHelmet(int x, int y, int angle) {
  int frame = spriteForAngle(angle, -102943, 411774, 32, true);
  drawAngleFrame(gravityHelmetImage, 8, 8, frame, screenX(x), screenY(y));
}

void GravityRenderer::drawForthSpriteByCenter(int x, int y) {
  drawSprite(4, screenX(x) - SPRITE_WIDTH[4] / 2,
             screenY(y) - SPRITE_HEIGHT[4] / 2);
}

void GravityRenderer::renderEngine(int x, int y, int angle) {
  int frame = spriteForAngle(angle, -247063, 411774, 32, true);
  drawAngleFrame(gravityEngineImage, 20, 20, frame,
                 screenX(x), screenY(y));
}

void GravityRenderer::renderFender(int x, int y, int angle) {
  int frame = spriteForAngle(angle, -185297, 411774, 32, true);
  drawAngleFrame(gravityFenderImage, 18, 18, frame,
                 screenX(x), screenY(y));
}
