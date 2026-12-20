/*
 * Gravity Defied physics state adapted for WiPhone.
 * Derived from gravity_defied_cpp, licensed under GPL-2.0.
 */
#pragma once

struct GravityMotoState {
  int xF16;
  int yF16;
  int angleF16;
  int field_382;
  int field_383;
  int field_384;
  int field_385;
  int field_386;
  int field_387;

  GravityMotoState() {
    setToZeros();
  }

  void setToZeros() {
    xF16 = 0;
    yF16 = 0;
    angleF16 = 0;
    field_382 = 0;
    field_383 = 0;
    field_384 = 0;
    field_385 = 0;
    field_386 = 0;
    field_387 = 0;
  }
};
