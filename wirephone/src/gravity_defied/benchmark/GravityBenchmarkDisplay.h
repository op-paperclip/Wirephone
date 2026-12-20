/*
 * Gravity Defied compatibility wrapper for the neutral full-screen DMA owner.
 */
#pragma once

#include "../../display/FullScreenDmaTransfer.h"

#ifdef BUILD_GAMES

using GravityBenchmarkDisplay = FullScreenDmaTransfer;

static const uint32_t GRAVITY_DISPLAY_SPI_FREQUENCY = 40000000u;

void gravityServicePendingSdRestore(uint32_t now);

#endif
