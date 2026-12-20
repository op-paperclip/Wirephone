#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

bool WiPhoneDoomFindSfx(const char* name, const uint8_t** samples,
                        uint32_t* sampleCount, uint32_t* sampleRate);
uint32_t WiPhoneDoomSfxCount(void);
uint32_t WiPhoneDoomSfxBytes(void);

// Look up an embedded Doom music lump by bare name (without the "D_" prefix,
// e.g. "e1m1"). Returns the raw MUS bytes from flash.
bool WiPhoneDoomFindMusic(const char* name, const uint8_t** data,
                          uint32_t* length);
uint32_t WiPhoneDoomMusicCount(void);
uint32_t WiPhoneDoomMusicBytes(void);

#ifdef __cplusplus
}
#endif
