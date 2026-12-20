#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum WiPhoneDoomKey {
  WIPHONE_DOOM_KEY_0 = 0,
  WIPHONE_DOOM_KEY_1,
  WIPHONE_DOOM_KEY_2,
  WIPHONE_DOOM_KEY_3,
  WIPHONE_DOOM_KEY_4,
  WIPHONE_DOOM_KEY_5,
  WIPHONE_DOOM_KEY_6,
  WIPHONE_DOOM_KEY_7,
  WIPHONE_DOOM_KEY_8,
  WIPHONE_DOOM_KEY_9,
  WIPHONE_DOOM_KEY_ASTERISK,
  WIPHONE_DOOM_KEY_HASH,
  WIPHONE_DOOM_KEY_UP,
  WIPHONE_DOOM_KEY_DOWN,
  WIPHONE_DOOM_KEY_LEFT,
  WIPHONE_DOOM_KEY_RIGHT,
  WIPHONE_DOOM_KEY_OK,
  WIPHONE_DOOM_KEY_BACK,
  WIPHONE_DOOM_KEY_SELECT,
  WIPHONE_DOOM_KEY_CALL,
  WIPHONE_DOOM_KEY_END,
  WIPHONE_DOOM_KEY_F1,
  WIPHONE_DOOM_KEY_F2,
  WIPHONE_DOOM_KEY_F3,
  WIPHONE_DOOM_KEY_COUNT,
};

#define WIPHONE_DOOM_KEY_MASK(key) (UINT32_C(1) << (key))

uint8_t* WiPhoneDoomScreenBuffer(void);
bool WiPhoneDoomDisplayReady(const char** error);
bool WiPhoneDoomPresent(const uint8_t* indexed, int pitch,
                        const uint16_t palette[256], const char** error);
uint32_t WiPhoneDoomReadKeys(void);
void WiPhoneDoomReportFatal(const char* message) __attribute__((noreturn));

bool WiPhoneDoomAudioStart(uint32_t sampleRate);
bool WiPhoneDoomAudioWrite(const int16_t* interleavedSamples,
                           size_t frameCount, uint32_t timeoutMs);
void WiPhoneDoomAudioStop(void);
void WiPhoneDoomAudioTelemetry(uint32_t* mixedBlocks, uint32_t* submittedBlocks,
                               uint32_t* writeFailures, uint32_t* activeChannels,
                               int* running);
uint32_t WiPhoneDoomAudioReadPeak(uint32_t frames, uint32_t timeoutMs);

void WiPhoneDoomPlatformConfigure(void);
void WiPhoneDoomPlatformPause(void);
void WiPhoneDoomPlatformResume(void);

#ifdef __cplusplus
}
#endif
