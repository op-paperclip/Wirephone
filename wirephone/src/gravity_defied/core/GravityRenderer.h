/*
 * Gravity Defied renderer adapted for the WiPhone TFT framebuffer.
 * Derived from gravity_defied_cpp, licensed under GPL-2.0.
 */
#pragma once

#include <Arduino.h>
#include "../../TFT_eSPI/TFT_eSPI.h"

struct GravityImageAsset;

class GravityRenderer {
public:
  GravityRenderer(TFT_eSPI& target, int width, int height);

  int dx;
  int dy;

  void setColor(int color);
  void setColor(int red, int green, int blue);
  void setAnimationTime(uint32_t timeMs);
  void clearScreenWithWhite();
  void drawLine(int x1, int y1, int x2, int y2);
  void drawLineF16(int x1F16, int y1F16, int x2F16, int y2F16);
  void drawCircle(int x, int y, int size);
  void method_142(int x, int y, int radius, int angleF16);
  void drawWheelTires(int x, int y, int wheelIsThin);
  void renderStartFlag(int x, int y);
  void renderFinishFlag(int x, int y);
  void renderBodyPart(int x1F16, int y1F16, int x2F16, int y2F16,
                      int bodyPart);
  void renderBodyPart(int x1F16, int y1F16, int x2F16, int y2F16,
                      int bodyPart, int time);
  void drawHelmet(int x, int y, int angle);
  void drawForthSpriteByCenter(int x, int y);
  void renderEngine(int x, int y, int angle);
  void renderFender(int x, int y, int angle);

private:
  TFT_eSPI& target;
  int viewportWidth;
  int viewportHeight;
  uint16_t color;
  uint32_t animationTimeMs;

  int screenX(int worldX) const;
  int screenY(int worldY) const;
  bool clipLine(int& x1, int& y1, int& x2, int& y2) const;
  void drawWorldCircle(int x, int y, int radius, uint16_t drawColor);
  void drawSprite(int sprite, int destinationX, int destinationY);
  void drawAngleFrame(const GravityImageAsset& image, int frameWidth,
                      int frameHeight, int frame, int centerX, int centerY);
};
