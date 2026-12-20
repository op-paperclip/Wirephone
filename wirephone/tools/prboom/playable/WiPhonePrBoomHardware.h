#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum WiPhonePrBoomKey {
    WIPHONE_PRBOOM_KEY_0 = 0,
    WIPHONE_PRBOOM_KEY_1,
    WIPHONE_PRBOOM_KEY_2,
    WIPHONE_PRBOOM_KEY_3,
    WIPHONE_PRBOOM_KEY_4,
    WIPHONE_PRBOOM_KEY_5,
    WIPHONE_PRBOOM_KEY_6,
    WIPHONE_PRBOOM_KEY_7,
    WIPHONE_PRBOOM_KEY_8,
    WIPHONE_PRBOOM_KEY_9,
    WIPHONE_PRBOOM_KEY_ASTERISK,
    WIPHONE_PRBOOM_KEY_HASH,
    WIPHONE_PRBOOM_KEY_UP,
    WIPHONE_PRBOOM_KEY_DOWN,
    WIPHONE_PRBOOM_KEY_LEFT,
    WIPHONE_PRBOOM_KEY_RIGHT,
    WIPHONE_PRBOOM_KEY_OK,
    WIPHONE_PRBOOM_KEY_BACK,
    WIPHONE_PRBOOM_KEY_SELECT,
    WIPHONE_PRBOOM_KEY_CALL,
    WIPHONE_PRBOOM_KEY_END,
    WIPHONE_PRBOOM_KEY_F1,
    WIPHONE_PRBOOM_KEY_F2,
    WIPHONE_PRBOOM_KEY_F3,
    WIPHONE_PRBOOM_KEY_F4,
};

#define WIPHONE_PRBOOM_KEY_MASK(key) (UINT32_C(1) << (key))

bool WiPhonePrBoomHardwareBegin(const char **error);
uint8_t *WiPhonePrBoomDoomScreen(void);
bool WiPhonePrBoomDisplayReady(const char **error);
bool WiPhonePrBoomPresent(const uint8_t *indexed, int pitch,
                          const uint16_t palette[256], const char **error);
uint32_t WiPhonePrBoomReadKeys(void);
void WiPhonePrBoomToggleOverlay(void);
void WiPhonePrBoomSetTelemetry(uint32_t gametic, uint32_t skipped_frames);
uint32_t WiPhonePrBoomCompletedFrames(void);
uint32_t WiPhonePrBoomVisualFpsMilli(void);
uint32_t WiPhonePrBoomGameTpsMilli(void);
uint32_t WiPhonePrBoomLastStageUs(void);
uint32_t WiPhonePrBoomLastConvertUs(void);
uint32_t WiPhonePrBoomLastDisplayUs(void);
size_t WiPhonePrBoomDisplayWorkerStackFree(void);

#ifdef __cplusplus
}
#endif
