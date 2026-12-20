/*
 * Gravity Defied physics body adapted for WiPhone.
 * Derived from gravity_defied_cpp, licensed under GPL-2.0.
 */
#include "GravityBody.h"

GravityBody::GravityBody() : motoComponents(6) {
  for (int i = 0; i < 6; ++i) {
    motoComponents[i].reset(new GravityMotoState());
  }
  reset();
}

GravityBody::~GravityBody() {}

void GravityBody::reset() {
  field_257 = field_259 = field_260 = 0;
  unusedBool = true;
  for (int i = 0; i < 6; ++i) {
    motoComponents[i]->setToZeros();
  }
}
