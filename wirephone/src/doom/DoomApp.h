#pragma once

#include "../../config.h"

#ifdef BUILD_GAMES

#include "../../GUI.h"
#include "../display/FullScreenDmaTransfer.h"
#include "DoomPlatform.h"

class Audio;

class DoomApp : public WiPhoneApp {
public:
  DoomApp(LCD& display, ControlState& state, Audio* audio = NULL);
  virtual ~DoomApp();

  ActionID_t getId() {
    return GUI_APP_DOOM;
  }
  appEventResult processEvent(EventType event);
  void redrawScreen(bool redrawAll = false);
  void onSuspend(uint32_t now);
  bool handlesScreenPush() const;
  bool suspendComplete() const;

  bool displayReady(const char*& error);
  bool present(const uint8_t* indexed, int pitch,
               const uint16_t palette[256], const char*& error);
  uint32_t readKeys() const;
#ifdef WIPHONE_TEST_HARNESS
  void getTestState(bool& isActive, bool& runtimeRunning,
                    bool& runtimeFailed, size_t& stackFree,
                    uint32_t& displayReadyCalls, uint32_t& submittedFrames,
                    uint32_t& completedFrames, uint64_t& completionSpanUs,
                    uint32_t& lastTransferDurationUs,
                    bool& framebufferGuardsValid, uint32_t& frameCrc,
                    uint32_t& paletteCrc, uint16_t& uniqueIndexes,
                    uint32_t& dominantPixels, const char*& error) const;
#endif

private:
  FullScreenDmaTransfer pipeline;
  uint8_t* transferBuffer;
  volatile uint32_t eventKeyUntil[WIPHONE_DOOM_KEY_COUNT];
  bool active;
  bool suspended;
  bool pipelineActive;
  const char* lastError;
#ifdef WIPHONE_TEST_HARNESS
  uint32_t readyCalls;
  uint32_t submittedFrames;
  uint64_t firstConfirmedCompletionUs;
  uint64_t lastConfirmedCompletionUs;
  uint32_t lastTransferDurationUs;
  uint32_t diagnosticFrameCrc;
  uint32_t diagnosticPaletteCrc;
  uint16_t diagnosticUniqueIndexes;
  uint32_t diagnosticDominantPixels;
#endif

  bool activate(const char*& error);
  bool release(const char*& error);
  void drawError();
#ifdef WIPHONE_TEST_HARNESS
  void recordCompletion(uint32_t durationUs);
#endif
};
#endif  // BUILD_GAMES
