/*
 * Gravity Defied level data adapted for WiPhone.
 * Derived from gravity_defied_cpp, licensed under GPL-2.0.
 */
#pragma once

#include <stdint.h>
#include <vector>

#include "GravityDataReader.h"

class GravityRenderer;

class GravityLevel {
private:
  int minX;
  int maxX;
  int field_264;
  int field_265;
  int field_266;
  int field_277;

public:
  int startPosX;
  int startPosY;
  int finishPosX;
  int startFlagPoint;
  int finishFlagPoint;
  int finishPosY;
  int pointsCount;
  int field_274;
  std::vector<std::vector<int> > pointPositions;

  GravityLevel();
  ~GravityLevel();
  void init();
  void method_174(int var1, int var2, int var3, int var4);
  int getStartPosX();
  int getStartPosY();
  int getFinishPosX();
  int getFinishPosY();
  int getPointX(int pointNo);
  int getPointY(int pointNo);
  int method_181(int var1);
  void setMinMaxX(int minX, int maxX);
  void method_183(int var1, int var2);
  void method_184(int var1, int var2, int var3);
  void renderShadow(GravityRenderer* gameCanvas, int var2, int var3);
  void renderLevel3D(GravityRenderer* gameCanvas, int xF16, int yF16);
  void renderTrackNearestGreenLine(GravityRenderer* canvas);
  void addPointSimple(int var1, int var2);
  void addPoint(int x, int y);
  bool load(GravityDataReader& reader);
};
