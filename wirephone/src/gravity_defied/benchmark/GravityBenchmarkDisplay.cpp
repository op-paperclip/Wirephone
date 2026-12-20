/*
 * Gravity Defied compatibility wrapper for the neutral full-screen DMA owner.
 */
#include "../../../config.h"
#include "GravityBenchmarkDisplay.h"

#ifdef BUILD_GAMES

void gravityServicePendingSdRestore(uint32_t now)
{
  fullScreenDmaServicePendingSdRestore(now);
}

#endif
