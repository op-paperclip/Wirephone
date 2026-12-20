#include "../../config.h"

#ifdef BUILD_GAMES
#include "DoomApp.h"

#include <new>
#include <stdio.h>
#include <string.h>

#include "../../Audio.h"
#include "DoomRuntime.h"
#include "esp_heap_caps.h"
#ifdef WIPHONE_TEST_HARNESS
#include "esp_timer.h"
#endif

extern uint32_t wiPhoneHeldKeys();

namespace {

const uint16_t DOOM_FRAME_WIDTH = 320u;
const uint16_t DOOM_FRAME_HEIGHT = 240u;
const size_t DOOM_INDEXED_FRAME_BYTES =
    static_cast<size_t>(DOOM_FRAME_WIDTH) * DOOM_FRAME_HEIGHT;
// 4 KiB allocator headroom keeps Gravity's next same-sized allocation feasible
// after Doom frees this buffer (TLSF fragmentation guard).
const size_t DOOM_TRANSFER_ALLOCATION_BYTES = DOOM_INDEXED_FRAME_BYTES + 4096u;
// Landscape ST7789 has zero column/row offset at rotation 1, so the raw-VSPI
// pipeline's 0,0-origin full-screen window aligns with lcd.setRotation(1).
// Doom's indexed DMA path is reliable at 40 MHz. At 80 MHz this panel can
// corrupt its address state and remain white even though DMA reports success.
const uint32_t DOOM_DISPLAY_SPI_HZ = 40000000u;
const uint32_t DOOM_DISPLAY_WAIT_TIMEOUT_MS = 1000u;
const uint32_t DOOM_STOP_TIMEOUT_MS = 3000u;
const uint32_t DOOM_EVENT_KEY_HOLD_MS = 250u;
// Must match WIPHONE_SOUND_RATE in the FPDoom mixer (i_sound.c).
const int DOOM_AUDIO_RATE_HZ = 11025;
// Original FPDoom num_turn[3]: inverse mapping for the +90 display.
const uint8_t LOGICAL_DIGIT_FOR_PHYSICAL[10] = {
  0, 7, 4, 1, 8, 5, 2, 9, 6, 3
};
DoomApp* currentApp = NULL;
Audio* doomAudio = NULL;

int doomKeyForEvent(EventType event)
{
  if (event >= '0' && event <= '9') {
    return WIPHONE_DOOM_KEY_0 +
        LOGICAL_DIGIT_FOR_PHYSICAL[event - '0'];
  }
  switch (event) {
    case '*':
      return WIPHONE_DOOM_KEY_ASTERISK;
    case '#':
      return WIPHONE_DOOM_KEY_HASH;
    case WIPHONE_KEY_UP:
      return WIPHONE_DOOM_KEY_LEFT;
    case WIPHONE_KEY_DOWN:
      return WIPHONE_DOOM_KEY_RIGHT;
    case WIPHONE_KEY_LEFT:
      return WIPHONE_DOOM_KEY_DOWN;
    case WIPHONE_KEY_RIGHT:
      return WIPHONE_DOOM_KEY_UP;
    case WIPHONE_KEY_OK:
      return WIPHONE_DOOM_KEY_OK;
    case WIPHONE_KEY_BACK:
      return WIPHONE_DOOM_KEY_BACK;
    case WIPHONE_KEY_SELECT:
      return WIPHONE_DOOM_KEY_SELECT;
    case WIPHONE_KEY_CALL:
      return WIPHONE_DOOM_KEY_CALL;
    default:
      return -1;
  }
}

void addMappedKey(uint32_t physical, uint32_t physicalMask,
                  int doomKey, uint32_t& result)
{
  if ((physical & physicalMask) != 0) {
    result |= WIPHONE_DOOM_KEY_MASK(doomKey);
  }
}

#ifdef WIPHONE_TEST_HARNESS
uint32_t diagnosticCrc32(const void* data, size_t length)
{
  const uint8_t* bytes = static_cast<const uint8_t*>(data);
  uint32_t crc = 0xFFFFFFFFu;
  for (size_t index = 0; index < length; ++index) {
    crc ^= bytes[index];
    for (int bit = 0; bit < 8; ++bit) {
      crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
  }
  return ~crc;
}

void analyzeIndexedFrame(const uint8_t* indexed, uint32_t& crc,
                         uint16_t& uniqueIndexes, uint32_t& dominantPixels)
{
  uint32_t counts[256];
  memset(counts, 0, sizeof(counts));
  crc = diagnosticCrc32(indexed, 320u * 240u);
  for (size_t index = 0; index < 320u * 240u; ++index) {
    ++counts[indexed[index]];
  }
  uniqueIndexes = 0;
  dominantPixels = 0;
  for (size_t index = 0; index < 256u; ++index) {
    if (counts[index] != 0) {
      ++uniqueIndexes;
      if (counts[index] > dominantPixels) {
        dominantPixels = counts[index];
      }
    }
  }
}
#endif

} // namespace

DoomApp::DoomApp(LCD& display, ControlState& state, Audio* audio)
  : WiPhoneApp(display, state), transferBuffer(NULL), active(false),
    suspended(false), pipelineActive(false), lastError(NULL)
#ifdef WIPHONE_TEST_HARNESS
    , readyCalls(0), submittedFrames(0), firstConfirmedCompletionUs(0),
      lastConfirmedCompletionUs(0), lastTransferDurationUs(0),
      diagnosticFrameCrc(0), diagnosticPaletteCrc(0),
      diagnosticUniqueIndexes(0), diagnosticDominantPixels(0)
#endif
{
  for (int key = 0; key < WIPHONE_DOOM_KEY_COUNT; ++key) {
    eventKeyUntil[key] = 0;
  }
  controlState.setInputState(InputType::Numeric);
  controlState.msAppTimerEventPeriod = 10;
  controlState.msAppTimerEventLast = millis();
  currentApp = this;
  doomAudio = audio;

  const char* error = NULL;
  if (!activate(error)) {
    lastError = error != NULL ? error : "DOOM_START_FAILED";
  }
}

DoomApp::~DoomApp()
{
  const char* ignoredError = NULL;
  release(ignoredError);
  currentApp = NULL;
  doomAudio = NULL;
}

bool DoomApp::activate(const char*& error)
{
  if (active) {
    suspended = false;
    error = NULL;
    return true;
  }
  if (DoomRuntime::hasFailed()) {
    error = DoomRuntime::failure();
    return false;
  }
  if (transferBuffer != NULL || pipelineActive) {
    error = "DOOM_DISPLAY_STATE";
    return false;
  }

  lcd.setRotation(1);
  lcd.fillScreen(TFT_BLACK);
  if (lcd.width() != 320 || lcd.height() != 240) {
    lcd.setRotation(0);
    error = "DOOM_DISPLAY_GEOMETRY";
    return false;
  }
  transferBuffer = static_cast<uint8_t*>(heap_caps_malloc(
      DOOM_TRANSFER_ALLOCATION_BYTES,
      MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  if (transferBuffer == NULL || !esp_ptr_external_ram(transferBuffer)) {
    if (transferBuffer != NULL) {
      heap_caps_free(transferBuffer);
      transferBuffer = NULL;
    }
    lcd.setRotation(0);
    error = "DOOM_TRANSFER_MEMORY";
    return false;
  }

  // Hand VSPI from TFT_eSPI to the async raw-DMA pipeline for the game loop.
  if (!pipeline.begin(DOOM_FRAME_WIDTH, DOOM_FRAME_HEIGHT, DOOM_DISPLAY_SPI_HZ,
                      error)) {
    heap_caps_free(transferBuffer);
    transferBuffer = NULL;
    if (pipeline.isSafe()) {
      lcd.setRotation(0);
    }
    return false;
  }
  pipelineActive = true;

  active = true;
  suspended = false;
#ifdef WIPHONE_TEST_HARNESS
  readyCalls = 0;
  submittedFrames = 0;
  firstConfirmedCompletionUs = 0;
  lastConfirmedCompletionUs = 0;
  lastTransferDurationUs = 0;
  diagnosticFrameCrc = 0;
  diagnosticPaletteCrc = 0;
  diagnosticUniqueIndexes = 0;
  diagnosticDominantPixels = 0;
#endif
  // Lease the shared codec/I2S on the GUI task before the engine (and its
  // mixer task) start. A lease failure only silences SFX; Doom still runs.
  if (doomAudio != NULL) {
    doomAudio->leaseRawOutput(DOOM_AUDIO_RATE_HZ);
  }
  if (!DoomRuntime::start(error)) {
    const char* cleanupError = NULL;
    release(cleanupError);
    if (error == NULL) {
      error = cleanupError != NULL ? cleanupError : "DOOM_ENGINE_START";
    }
    return false;
  }

  lastError = NULL;
  error = NULL;
  return true;
}

bool DoomApp::release(const char*& error)
{
  error = NULL;
  const char* runtimeError = NULL;
  if (!DoomRuntime::isStopped()) {
    DoomRuntime::stop(DOOM_STOP_TIMEOUT_MS, runtimeError);
    if (!DoomRuntime::isStopped()) {
      error = runtimeError != NULL ? runtimeError : "DOOM_ENGINE_STOP";
      lastError = error;
      return false;
    }
  }

  active = false;
  // The engine (and its mixer task) are stopped here via DoomRuntime::stop ->
  // WiPhoneDoomPlatformPause, so releasing the codec lease on the GUI task is
  // race-free and restores the exact pre-Doom telephony configuration.
  if (doomAudio != NULL) {
    doomAudio->releaseRawOutput();
  }
  for (int key = 0; key < WIPHONE_DOOM_KEY_COUNT; ++key) {
    eventKeyUntil[key] = 0;
  }
  // The engine task no longer submits frames; drain and return VSPI to
  // TFT_eSPI before any further lcd use. If the pipeline cannot cleanly
  // return the bus, keep GUI/display ownership and report the failure.
  if (pipelineActive) {
    bool completed = false;
    uint32_t durationUs = 0;
    const char* pipelineError = NULL;
    if (!pipeline.end(pipelineError, &completed, &durationUs)) {
      error = pipelineError != NULL ? pipelineError : "DOOM_DISPLAY_STOP";
      lastError = error;
      return false;
    }
    pipelineActive = false;
  }
  if (transferBuffer != NULL) {
    heap_caps_free(transferBuffer);
    transferBuffer = NULL;
  }
  lcd.setRotation(0);
  suspended = true;
  if (runtimeError != NULL && DoomRuntime::hasFailed()) {
    lastError = runtimeError;
  }
  error = NULL;
  return true;
}

#ifdef WIPHONE_TEST_HARNESS
void DoomApp::recordCompletion(uint32_t durationUs)
{
  uint64_t completedAt =
      static_cast<uint64_t>(pipeline.lastCompletionAtUs());
  if (firstConfirmedCompletionUs == 0) {
    firstConfirmedCompletionUs = completedAt;
  }
  lastConfirmedCompletionUs = completedAt;
  lastTransferDurationUs = durationUs;
}
#endif

bool DoomApp::displayReady(const char*& error)
{
  if (!active || transferBuffer == NULL || !pipelineActive) {
    error = "DOOM_DISPLAY_INACTIVE";
    return false;
  }
#ifdef WIPHONE_TEST_HARNESS
  ++readyCalls;
#endif
  error = NULL;
  return true;
}

bool DoomApp::present(const uint8_t* indexed, int pitch,
                      const uint16_t palette[256], const char*& error)
{
  if (!active || transferBuffer == NULL || !pipelineActive ||
      indexed == NULL || palette == NULL || pitch != DOOM_FRAME_WIDTH) {
    error = "DOOM_PRESENT_STATE";
    return false;
  }
  if (!DoomRuntime::framebufferGuardsValid()) {
    DoomRuntime::reportFatal("DOOM_FRAMEBUFFER_GUARD");
  }
#ifdef WIPHONE_TEST_HARNESS
  if ((submittedFrames & 15u) == 0) {
    analyzeIndexedFrame(indexed, diagnosticFrameCrc,
                        diagnosticUniqueIndexes, diagnosticDominantPixels);
    diagnosticPaletteCrc = diagnosticCrc32(
        palette, 256u * sizeof(palette[0]));
  }
#endif
  // Wait for the previous transfer so the double-buffer copy target is free.
  // The worker converts index->RGB565 and streams it while the engine renders
  // the next frame, so this wait is normally already satisfied (overlap).
  if (pipeline.isBusy()) {
    uint32_t durationUs = 0;
    if (!pipeline.wait(DOOM_DISPLAY_WAIT_TIMEOUT_MS, durationUs, error)) {
      return false;
    }
#ifdef WIPHONE_TEST_HARNESS
    recordCompletion(durationUs);
#endif
  }

  memcpy(transferBuffer, indexed, DOOM_INDEXED_FRAME_BYTES);
  if (!pipeline.submitIndexed(transferBuffer, palette, error)) {
    return false;
  }
#ifdef WIPHONE_TEST_HARNESS
  ++submittedFrames;
#endif
  error = NULL;
  return true;
}

uint32_t DoomApp::readKeys() const
{
  uint32_t physical = wiPhoneHeldKeys();
  uint32_t result = 0;
  static const uint32_t digitMasks[] = {
    WIPHONE_KEY_MASK_0, WIPHONE_KEY_MASK_1, WIPHONE_KEY_MASK_2,
    WIPHONE_KEY_MASK_3, WIPHONE_KEY_MASK_4, WIPHONE_KEY_MASK_5,
    WIPHONE_KEY_MASK_6, WIPHONE_KEY_MASK_7, WIPHONE_KEY_MASK_8,
    WIPHONE_KEY_MASK_9
  };
  for (int digit = 0; digit <= 9; ++digit) {
    addMappedKey(physical, digitMasks[digit],
                 WIPHONE_DOOM_KEY_0 + LOGICAL_DIGIT_FOR_PHYSICAL[digit],
                 result);
  }
  addMappedKey(physical, WIPHONE_KEY_MASK_ASTERISK,
               WIPHONE_DOOM_KEY_ASTERISK, result);
  addMappedKey(physical, WIPHONE_KEY_MASK_HASH,
               WIPHONE_DOOM_KEY_HASH, result);
  addMappedKey(physical, WIPHONE_KEY_MASK_UP,
               WIPHONE_DOOM_KEY_LEFT, result);
  addMappedKey(physical, WIPHONE_KEY_MASK_DOWN,
               WIPHONE_DOOM_KEY_RIGHT, result);
  addMappedKey(physical, WIPHONE_KEY_MASK_LEFT,
               WIPHONE_DOOM_KEY_DOWN, result);
  addMappedKey(physical, WIPHONE_KEY_MASK_RIFHT,
               WIPHONE_DOOM_KEY_UP, result);
  addMappedKey(physical, WIPHONE_KEY_MASK_OK, WIPHONE_DOOM_KEY_OK, result);
  addMappedKey(physical, WIPHONE_KEY_MASK_BACK, WIPHONE_DOOM_KEY_BACK, result);
  addMappedKey(physical, WIPHONE_KEY_MASK_SELECT,
               WIPHONE_DOOM_KEY_SELECT, result);
  addMappedKey(physical, WIPHONE_KEY_MASK_CALL, WIPHONE_DOOM_KEY_CALL, result);
  addMappedKey(physical, WIPHONE_KEY_MASK_F1, WIPHONE_DOOM_KEY_F1, result);
  addMappedKey(physical, WIPHONE_KEY_MASK_F2, WIPHONE_DOOM_KEY_F2, result);
  addMappedKey(physical, WIPHONE_KEY_MASK_F3, WIPHONE_DOOM_KEY_F3, result);

  uint32_t now = millis();
  for (int key = 0; key < WIPHONE_DOOM_KEY_COUNT; ++key) {
    uint32_t until = eventKeyUntil[key];
    if (until != 0 && static_cast<int32_t>(until - now) > 0) {
      result |= WIPHONE_DOOM_KEY_MASK(key);
    }
  }
  return result;
}

#ifdef WIPHONE_TEST_HARNESS
void DoomApp::getTestState(bool& isActive, bool& runtimeRunning,
                           bool& runtimeFailed, size_t& stackFree,
                           uint32_t& displayCalls,
                           uint32_t& submissions,
                           uint32_t& frames, uint64_t& completionSpanUs,
                           uint32_t& transferDurationUs,
                           bool& guardsValid, uint32_t& frameCrc,
                           uint32_t& paletteCrc, uint16_t& uniqueIndexes,
                           uint32_t& dominantPixels, const char*& error) const
{
  isActive = active;
  runtimeRunning = DoomRuntime::isRunning();
  runtimeFailed = DoomRuntime::hasFailed();
  stackFree = DoomRuntime::stackFree();
  displayCalls = readyCalls;
  submissions = submittedFrames;
  frames = submittedFrames > 0 ? submittedFrames - 1 : 0;
  completionSpanUs = frames > 1
      ? lastConfirmedCompletionUs - firstConfirmedCompletionUs
      : 0;
  transferDurationUs = lastTransferDurationUs;
  guardsValid = DoomRuntime::framebufferGuardsValid();
  frameCrc = diagnosticFrameCrc;
  paletteCrc = diagnosticPaletteCrc;
  uniqueIndexes = diagnosticUniqueIndexes;
  dominantPixels = diagnosticDominantPixels;
  error = lastError != NULL ? lastError : DoomRuntime::failure();
}
#endif

appEventResult DoomApp::processEvent(EventType event)
{
  if (event == SCREEN_SLEEP_EVENT) {
    onSuspend(millis());
    return DO_NOTHING;
  }
  if (event == APP_TIMER_EVENT && DoomRuntime::hasFailed()) {
    const char* error = NULL;
    release(error);
    lastError = DoomRuntime::failure();
    return REDRAW_SCREEN;
  }
  if (event == WIPHONE_KEY_F4 ||
      (!active && LOGIC_BUTTON_BACK(event))) {
    const char* error = NULL;
    if (release(error)) {
      return EXIT_APP;
    }
    lastError = error != NULL ? error : "DOOM_EXIT_FAILED";
    return REDRAW_SCREEN;
  }
  if (active) {
    int key = doomKeyForEvent(event);
    if (key >= 0) {
      eventKeyUntil[key] = millis() + DOOM_EVENT_KEY_HOLD_MS;
    }
  }
  return DO_NOTHING;
}

void DoomApp::redrawScreen(bool redrawAll)
{
  (void)redrawAll;
  if (active) {
    return;
  }
  if (suspended && lastError == NULL) {
    const char* error = NULL;
    if (activate(error)) {
      return;
    }
    lastError = error != NULL ? error : "DOOM_RESUME_FAILED";
  }
  drawError();
}

void DoomApp::onSuspend(uint32_t now)
{
  (void)now;
  const char* error = NULL;
  if (!release(error) && error != NULL) {
    lastError = error;
  }
}

bool DoomApp::handlesScreenPush() const
{
  // Suppress GUI screen pushes while the raw-VSPI pipeline owns the bus, even
  // during a stalled cleanup (pipelineActive still set), so TFT_eSPI writes
  // never collide with in-flight DMA transactions.
  return active || pipelineActive;
}

bool DoomApp::suspendComplete() const
{
  return DoomRuntime::isStopped() && transferBuffer == NULL && !pipelineActive;
}

void DoomApp::drawError()
{
  lcd.setRotation(0);
  lcd.fillScreen(TFT_BLACK);
  lcd.setTextDatum(TC_DATUM);
  lcd.setTextColor(TFT_RED, TFT_BLACK);
  lcd.drawString("Doom unavailable", lcd.width() / 2, 80, 4);
  lcd.setTextColor(TFT_WHITE, TFT_BLACK);
  char message[48];
  snprintf(message, sizeof(message), "Error: %.38s",
           lastError != NULL ? lastError : "UNKNOWN");
  lcd.drawString(message, lcd.width() / 2, 140, 2);
  lcd.drawString("Back or F4: Games menu", lcd.width() / 2, 205, 2);
}

extern "C" bool WiPhoneDoomDisplayReady(const char** error)
{
  const char* localError = NULL;
  bool ready = currentApp != NULL && currentApp->displayReady(localError);
  if (currentApp == NULL) {
    localError = "DOOM_APP_MISSING";
  }
  *error = localError;
  return ready;
}

extern "C" bool WiPhoneDoomPresent(const uint8_t* indexed, int pitch,
                                    const uint16_t palette[256],
                                    const char** error)
{
  const char* localError = NULL;
  bool presented = currentApp != NULL &&
      currentApp->present(indexed, pitch, palette, localError);
  if (currentApp == NULL) {
    localError = "DOOM_APP_MISSING";
  }
  *error = localError;
  return presented;
}

extern "C" uint32_t WiPhoneDoomReadKeys(void)
{
  return currentApp != NULL ? currentApp->readKeys() : 0;
}

extern "C" bool WiPhoneDoomAudioStart(uint32_t sampleRate)
{
  return doomAudio != NULL &&
      doomAudio->leaseRawOutput(static_cast<int>(sampleRate));
}

extern "C" bool WiPhoneDoomAudioWrite(const int16_t* interleavedSamples,
                                      size_t frameCount, uint32_t timeoutMs)
{
  return doomAudio != NULL &&
      doomAudio->writeRawOutput(interleavedSamples, frameCount, timeoutMs);
}

extern "C" void WiPhoneDoomAudioStop(void)
{
  if (doomAudio != NULL) {
    doomAudio->releaseRawOutput();
  }
}

extern "C" uint32_t WiPhoneDoomAudioReadPeak(uint32_t frames, uint32_t timeoutMs)
{
  return doomAudio != NULL ? doomAudio->readLoopbackPeak(frames, timeoutMs) : 0;
}
#endif  // BUILD_GAMES
