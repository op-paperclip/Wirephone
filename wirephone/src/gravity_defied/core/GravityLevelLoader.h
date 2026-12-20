/*
 * Gravity Defied level loader adapted for embedded flash resources.
 * Derived from gravity_defied_cpp, licensed under GPL-2.0.
 */
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string>
#include <vector>

#include "GravityDataReader.h"
#include "GravityLevel.h"
#include "GravityMotoState.h"

class GravityRenderer;

class GravityLevelLoader {
private:
  std::vector<std::vector<int> > field_121;
  int field_123[3];
  int field_124[3];
  std::vector<std::vector<int> > levelOffsetInFile;

  int field_132;
  static int field_133;
  static int field_134;
  static int field_135;
  static int field_136;

  GravityDataReader levelReader;
  bool valid;
  bool loadLevels();

public:
  static const int field_114;
  static const int field_115;
  static const int field_116;
  static const int field_117;
  static const int field_118;
  static bool isEnabledPerspective;
  static bool isEnabledShadows;

  GravityLevel* gameLevel;
  int field_125;
  int field_126;
  std::vector<std::vector<std::string> > levelNames;
  int field_129;
  int field_130;
  int field_131;
  int field_137;
  int field_138;

  GravityLevelLoader(const uint8_t* data, size_t size);
  ~GravityLevelLoader();

  bool isReady() const;
  std::string getName(int league, int level);

  void method_87();
  int method_88(int var1, int var2);
  void method_89(int var1, int var2);
  void method_90(int var1);
  int method_91();
  int method_92();
  int method_93();
  int method_94();
  int method_95(int var1);
  void method_96(GravityLevel* level);
  void setMinMaxX(int minX, int maxX);
  void renderLevel3D(GravityRenderer* renderer, int xF16, int yF16);
  void renderTrackNearestLine(GravityRenderer* renderer);
  void method_100(int var1, int var2, int var3);
  int method_101(GravityMotoState* var1, int var2);
};
