/*
 * Gravity Defied physics body adapted for WiPhone.
 * Derived from gravity_defied_cpp, licensed under GPL-2.0.
 */
#pragma once

#include <memory>
#include <vector>

#include "GravityMotoState.h"

class GravityBody {
public:
  bool unusedBool;
  int field_257;
  int field_258;
  int field_259;
  int field_260;
  std::vector<std::unique_ptr<GravityMotoState> > motoComponents;

  GravityBody();
  ~GravityBody();
  void reset();
};
