/*
 * Deterministic Gravity Defied display benchmark for the WiPhone UART harness.
 * Derived from gravity_defied_cpp, licensed under GPL-2.0.
 */
#include "../../../config.h"
#include "GravityBenchmark.h"

#if defined(WIPHONE_TEST_HARNESS) && defined(BUILD_GAMES)

#include <limits.h>
#include <new>
#include <stdio.h>
#include <string.h>
#include "esp_heap_caps.h"
#include "esp_partition.h"
#include "soc/soc_memory_layout.h"

#include "../../../GUI.h"
#include "../core/GravityLevelLoader.h"
#include "../core/GravitySession.h"
#include "GravityBenchmarkAsset.h"

namespace {

struct BenchmarkInputRun {
  uint16_t endStep;
  int8_t vertical;
  int8_t horizontal;
};

const BenchmarkInputRun INPUT_SCRIPT[] PROGMEM = {
  { 750, 1, 0 },
};

const uint16_t SAMPLE_POINTS[][2] PROGMEM = {
  { 8, 8 }, { 120, 18 }, { 231, 40 }, { 32, 120 },
  { 120, 160 }, { 208, 200 }, { 48, 280 }, { 220, 312 },
};

const uint32_t EXPECTED_GAME_MS = 13790;
const int EXPECTED_FINISH_RESULT = 2;
const uint32_t EXPECTED_WORK_CRC = 0x0D4BBA34u;
const uint32_t EXPECTED_FRAME_CRC = 0xB68BE2E2u;
const size_t FRAME_BUFFER_BYTES =
    (240u * 320u + 1u) * sizeof(uint16_t);

} // namespace

// V3 re-freezes V2 at the 40 MHz raw-DMA clock. The 80 MHz clock corrupted the
// ST7789 address state on this panel, so it is no longer a valid configuration
// to measure. Only the display clock changed; workloads and goldens are V2's.
const char* const GravityBenchmark::PROFILE = "GD240X320V3";

GravityBenchmarkTiming::GravityBenchmarkTiming()
{
  reset();
}

void GravityBenchmarkTiming::reset()
{
  count = 0;
  sumUs = 0;
  minUs = UINT32_MAX;
  maxUs = 0;
}

void GravityBenchmarkTiming::add(uint32_t durationUs)
{
  ++count;
  sumUs += durationUs;
  if (durationUs < minUs) {
    minUs = durationUs;
  }
  if (durationUs > maxUs) {
    maxUs = durationUs;
  }
}

uint32_t GravityBenchmarkTiming::reportedMin() const
{
  return count ? minUs : 0;
}

GravityBenchmark::GravityBenchmark()
  : phase(IDLE), session(NULL), sprite(NULL), wallStartedAt(0),
    nextFrameAt(0), drainStartedAt(0), submittedPushes(0),
    workCrcState(0xFFFFFFFFu), pendingError(NULL),
    originalFrameBuffer(NULL), alternateFrameBuffer(NULL),
    transferFrameBuffer(NULL), lastSubmittedFrame(NULL), frameReady(false),
    oldPerspective(true), oldShadows(true), resultReady(false),
    finalizationPending(false), spiffsCrcBefore(0)
{
  resetResult();
}

GravityBenchmark::~GravityBenchmark()
{
  const char* ignoredError;
  while (!display.isWorkerStopped()) {
    display.end(ignoredError);
    if (!display.isWorkerStopped()) {
      vTaskDelay(1);
    }
  }
  releaseSession();
  releaseFrameBuffers(ignoredError);
}

void GravityBenchmark::resetResult()
{
  result.passed = false;
  result.error = "NONE";
  result.profileCrc = 0;
  result.cpuMHz = 0;
  result.steps = 0;
  result.simulationMs = 0;
  result.gameMs = 0;
  result.frames = 0;
  result.pushes = 0;
  result.wallUs = 0;
  result.finishResult = 0;
  result.finishStep = 0;
  result.workCrc = 0;
  result.frameCrc = 0;
  result.physics.reset();
  result.render.reset();
  result.lcd.reset();
  result.lateFrames = 0;
  result.lateSumUs = 0;
  result.lateMaxUs = 0;
}

bool GravityBenchmark::start(GUI& gui, const char*& error)
{
  if (phase != IDLE || resultReady) {
    error = "BENCH_BUSY";
    return false;
  }

  sprite = gui.benchmarkSpriteForTest(error);
  if (sprite == NULL) {
    return false;
  }
  if (GravitySession::physicsPeriodForBenchmark() != 20 ||
      GravitySession::renderPeriodForBenchmark() != 45 ||
      SPI_FREQUENCY != 27000000 ||
      GRAVITY_DISPLAY_SPI_FREQUENCY != 40000000u ||
      getCpuFrequencyMhz() != 240) {
    error = "BENCH_UNAVAILABLE";
    sprite = NULL;
    return false;
  }
  if (!esp_ptr_external_ram(sprite->frameBuffer(1))) {
    error = "DISPLAY_MEMORY";
    sprite = NULL;
    return false;
  }
  if (!calculateSpiffsCrc(spiffsCrcBefore)) {
    error = "SPIFFS_READ";
    sprite = NULL;
    return false;
  }
  if (!allocateFrameBuffers(error)) {
    sprite = NULL;
    return false;
  }

  resetResult();
  resultReady = false;
  finalizationPending = false;
  pendingError = NULL;
  workCrcState = 0xFFFFFFFFu;
  oldPerspective = GravityLevelLoader::isEnabledPerspective;
  oldShadows = GravityLevelLoader::isEnabledShadows;
  session = new (std::nothrow) GravitySession(
      *sprite, 240, 320, gravityBenchmarkLevelsMrg,
      gravityBenchmarkLevelsMrgSize, 0);
  if (session == NULL) {
    const char* ignoredError;
    releaseFrameBuffers(ignoredError);
    error = "NO_BENCH_MEMORY";
    sprite = NULL;
    return false;
  }
  if (!session->isReady()) {
    releaseSession();
    const char* ignoredError;
    releaseFrameBuffers(ignoredError);
    error = "BENCH_INIT_FAILED";
    sprite = NULL;
    return false;
  }

  GravitySession::Settings settings;
  settings.perspective = true;
  settings.shadows = true;
  settings.lookAhead = true;
  settings.driverSprite = true;
  settings.bikeSprite = true;
  settings.keyset = GravitySession::KEYSET_1;
  session->setSettings(settings);
  if (!session->startLevel(0, 0, 0, 0)) {
    releaseSession();
    const char* ignoredError;
    releaseFrameBuffers(ignoredError);
    error = "BENCH_INIT_FAILED";
    sprite = NULL;
    return false;
  }
  if (!display.begin(GRAVITY_DISPLAY_SPI_FREQUENCY, error)) {
    releaseSession();
    const char* frameError = NULL;
    bool framesReleased = display.isWorkerStopped() &&
        releaseFrameBuffers(frameError);
    if (!framesReleased || !display.isSafe()) {
      if (frameError != NULL) {
        error = frameError;
      }
      phase = FAULT;
    } else {
      sprite = NULL;
    }
    return false;
  }

  result.profileCrc = calculateProfileCrc();
  result.cpuMHz = getCpuFrequencyMhz();
  submittedPushes = 0;
  frameReady = false;
  phase = WARMUP;
  error = NULL;
  return true;
}

void GravityBenchmark::service(GUI& gui)
{
  if (phase == WARMUP) {
    serviceWarmup(gui);
  } else if (phase == RUN) {
    serviceRun(gui);
  } else if (phase == DRAIN) {
    serviceDrain(gui);
  } else if (phase == FINALIZE) {
    finalize(gui);
  } else if (phase == FAULT) {
    serviceFault(gui);
  }
}

void GravityBenchmark::serviceWarmup(GUI& gui)
{
  (void)gui;
  sprite->setTextFont(1);
  sprite->setTextSize(1);
  sprite->setTextPadding(0);
  session->render(0);

  const uint8_t* frameBuffer =
      static_cast<const uint8_t*>(sprite->frameBuffer(1));
  const char* error;
  uint32_t ignoredDuration;
  if (!display.submit(frameBuffer, error) ||
      !display.wait(1000, ignoredDuration, error)) {
    pendingError = error;
    phase = FINALIZE;
    return;
  }

  result.physics.reset();
  result.render.reset();
  result.lcd.reset();
  result.lateFrames = 0;
  result.lateSumUs = 0;
  result.lateMaxUs = 0;
  submittedPushes = 0;
  frameReady = false;
  workCrcState = 0xFFFFFFFFu;
  wallStartedAt = micros();
  nextFrameAt = wallStartedAt;
  phase = RUN;
}

void GravityBenchmark::serviceRun(GUI& gui)
{
  (void)gui;
  if (!pollCompletedPush()) {
    beginDrain(pendingError);
    return;
  }

  uint32_t now = micros();
  uint32_t elapsed = now - wallStartedAt;
  if (elapsed >= TIMEOUT_US) {
    beginDrain("TIMEOUT");
    return;
  }

  if (frameReady) {
    if (display.isBusy()) {
      return;
    }
    const char* error;
    if (!submitRenderedFrame(error)) {
      beginDrain(error);
      return;
    }
    ++submittedPushes;
    frameReady = false;
    if (result.frames == FRAME_COUNT) {
      beginDrain(NULL);
      return;
    }
    nextFrameAt = wallStartedAt + result.frames * FRAME_PERIOD_US;
  }

  now = micros();
  if (static_cast<int32_t>(now - nextFrameAt) < 0) {
    return;
  }
  uint32_t lateness = now - nextFrameAt;
  if (lateness > 1000) {
    ++result.lateFrames;
    result.lateSumUs += lateness;
    if (lateness > result.lateMaxUs) {
      result.lateMaxUs = lateness;
    }
  }

  uint32_t frameNumber = result.frames + 1;
  uint32_t stepsThisFrame = (frameNumber & 1u) ? 2u : 3u;
  for (uint32_t index = 0; index < stepsThisFrame; ++index) {
    uint32_t step = result.steps + 1;
    int vertical;
    int horizontal;
    inputForStep(step, vertical, horizontal);
    int rawResult = 0;
    uint32_t started = micros();
    bool stepped = session->stepForBenchmark(
        vertical, horizontal, step * 20u, rawResult);
    result.physics.add(micros() - started);
    if (!stepped) {
      beginDrain("SESSION_ERROR");
      return;
    }

    result.steps = step;
    updateStepCrc(step, vertical, horizontal, rawResult);
    if (rawResult == 1 || rawResult == 2) {
      result.finishResult = rawResult;
      result.finishStep = step;
      if (step != PHYSICS_STEPS) {
        beginDrain("EARLY_FINISH");
        return;
      }
    } else if (rawResult == 3 || rawResult == 5) {
      result.finishResult = rawResult;
      result.finishStep = step;
      beginDrain("CRASH");
      return;
    } else if (rawResult != 0 && rawResult != 4) {
      result.finishResult = rawResult;
      result.finishStep = step;
      beginDrain("SESSION_ERROR");
      return;
    }
  }

  uint32_t renderStarted = micros();
  session->render(frameNumber * (FRAME_PERIOD_US / 1000u));
  result.render.add(micros() - renderStarted);
  ++result.frames;
  updateFrameCrcSample(frameNumber);
  frameReady = true;

  if (!pollCompletedPush()) {
    beginDrain(pendingError);
    return;
  }
  if (!display.isBusy()) {
    const char* error;
    if (!submitRenderedFrame(error)) {
      beginDrain(error);
      return;
    }
    ++submittedPushes;
    frameReady = false;
    if (result.frames == FRAME_COUNT) {
      beginDrain(NULL);
      return;
    }
    nextFrameAt = wallStartedAt + result.frames * FRAME_PERIOD_US;
  }
}

void GravityBenchmark::serviceDrain(GUI& gui)
{
  (void)gui;
  if (!pollCompletedPush() && pendingError == NULL) {
    pendingError = "DMA_TRANSFER";
  }

  if (!display.isBusy()) {
    result.wallUs = result.pushes != 0
        ? static_cast<uint32_t>(display.lastCompletionAtUs() - wallStartedAt)
        : static_cast<uint32_t>(micros() - wallStartedAt);
    if (pendingError == NULL) {
      if (frameReady || submittedPushes != FRAME_COUNT ||
          result.pushes != FRAME_COUNT || result.steps != PHYSICS_STEPS) {
        pendingError = "INVARIANT";
      } else if (result.finishStep != PHYSICS_STEPS) {
        pendingError = "NO_FINISH";
      } else if (EXPECTED_FINISH_RESULT != 0 &&
                 result.finishResult != EXPECTED_FINISH_RESULT) {
        pendingError = "WRONG_FINISH";
      } else if (static_cast<uint64_t>(result.pushes) * 1000000000ULL <
                 result.wallUs * MIN_FPS_MILLI) {
        pendingError = "FPS_BELOW_22";
      }
    }
    phase = FINALIZE;
    return;
  }

  if (static_cast<uint32_t>(micros() - drainStartedAt) >= 1000000u) {
    pendingError = "DMA_DRAIN_TIMEOUT";
    result.wallUs = static_cast<uint32_t>(micros() - wallStartedAt);
    phase = FINALIZE;
  }
}

void GravityBenchmark::serviceFault(GUI& gui)
{
  const char* displayError;
  bool teardownCompleted = false;
  uint32_t teardownDurationUs = 0;
  bool displayEnded = display.end(
      displayError, &teardownCompleted, &teardownDurationUs);
  if (teardownCompleted && finalizationPending &&
      submittedPushes > result.pushes) {
    result.lcd.add(teardownDurationUs);
    ++result.pushes;
    result.wallUs = static_cast<uint32_t>(
        display.lastCompletionAtUs() - wallStartedAt);
  }
  if (!display.isWorkerStopped()) {
    return;
  }
  if (!displayEnded && displayError != NULL) {
    pendingError = displayError;
  }

  const char* frameError = NULL;
  bool framesReleased = releaseFrameBuffers(frameError);
  if (!framesReleased && frameError != NULL) {
    pendingError = frameError;
  }

  if (finalizationPending) {
    finishFinalization(gui, displayEnded, framesReleased);
  } else if (displayEnded && display.isSafe() && framesReleased) {
    phase = IDLE;
    if (!resultReady) {
      sprite = NULL;
    }
  }
}

bool GravityBenchmark::pollCompletedPush()
{
  bool completed;
  uint32_t durationUs;
  const char* error;
  if (!display.poll(completed, durationUs, error)) {
    pendingError = error;
    return false;
  }
  if (completed) {
    result.lcd.add(durationUs);
    ++result.pushes;
  }
  return true;
}

void GravityBenchmark::beginDrain(const char* error)
{
  if (error != NULL && pendingError == NULL) {
    pendingError = error;
  }
  drainStartedAt = micros();
  phase = DRAIN;
}

void GravityBenchmark::finalize(GUI& gui)
{
  finalizationPending = true;
  result.simulationMs = session != NULL
      ? session->getSimulationMsForBenchmark() : result.steps * 20u;
  result.gameMs = session != NULL ? session->getElapsedMs() : 0;
  result.workCrc = ~workCrcState;

  const uint8_t* frameBuffer = lastSubmittedFrame;
  if (frameBuffer != NULL) {
    result.frameCrc = crc32(frameBuffer, 240u * 320u * sizeof(uint16_t));
  } else if (pendingError == NULL) {
    pendingError = "FRAMEBUFFER_LOST";
  }

  if (pendingError == NULL) {
    if (EXPECTED_GAME_MS == 0 || EXPECTED_FINISH_RESULT == 0 ||
        EXPECTED_WORK_CRC == 0 || EXPECTED_FRAME_CRC == 0) {
      pendingError = "UNCALIBRATED";
    } else if (result.gameMs != EXPECTED_GAME_MS) {
      pendingError = "GAME_TIME_MISMATCH";
    } else if (result.workCrc != EXPECTED_WORK_CRC) {
      pendingError = "WORKLOAD_CRC";
    } else if (result.frameCrc != EXPECTED_FRAME_CRC) {
      pendingError = "FRAME_CRC";
    }
  }

  releaseSession();
  uint32_t spiffsCrcAfter;
  if (!calculateSpiffsCrc(spiffsCrcAfter)) {
    pendingError = "SPIFFS_READ";
  } else if (spiffsCrcAfter != spiffsCrcBefore) {
    pendingError = "SPIFFS_CHANGED";
  }

  const char* displayError;
  bool teardownCompleted = false;
  uint32_t teardownDurationUs = 0;
  bool displayRestored = display.end(
      displayError, &teardownCompleted, &teardownDurationUs);
  if (teardownCompleted && submittedPushes > result.pushes) {
    result.lcd.add(teardownDurationUs);
    ++result.pushes;
    result.wallUs = static_cast<uint32_t>(
        display.lastCompletionAtUs() - wallStartedAt);
  }
  if (!displayRestored) {
    pendingError = displayError != NULL ? displayError : "DMA_SPI_RESTORE";
  }
  if (!display.isWorkerStopped()) {
    phase = FAULT;
    return;
  }

  const char* frameError = NULL;
  bool framesRestored = releaseFrameBuffers(frameError);
  if (!framesRestored) {
    pendingError = frameError != NULL ? frameError : "FRAMEBUFFER_BUSY";
  }

  finishFinalization(gui, displayRestored, framesRestored);
}

void GravityBenchmark::finishFinalization(GUI& gui, bool displayRestored,
                                           bool framesRestored)
{
  result.passed = pendingError == NULL;
  result.error = result.passed ? "NONE" : pendingError;
  if (framesRestored) {
    drawResultScreen(gui);
  }
  if (displayRestored && framesRestored && sprite != NULL) {
    gui.pushScreen(sprite);
  }
  phase = displayRestored && display.isSafe() && framesRestored ? IDLE : FAULT;
  resultReady = true;
  finalizationPending = false;
}

void GravityBenchmark::releaseSession()
{
  delete session;
  session = NULL;
  GravityLevelLoader::isEnabledPerspective = oldPerspective;
  GravityLevelLoader::isEnabledShadows = oldShadows;
}

bool GravityBenchmark::allocateFrameBuffers(const char*& error)
{
  if (sprite == NULL || originalFrameBuffer != NULL ||
      alternateFrameBuffer != NULL || transferFrameBuffer != NULL) {
    error = "FRAMEBUFFER_BUSY";
    return false;
  }

  uint8_t* original = static_cast<uint8_t*>(sprite->frameBuffer(1));
  if (original == NULL || !esp_ptr_external_ram(original)) {
    error = "DISPLAY_MEMORY";
    return false;
  }

  uint8_t* alternate = static_cast<uint8_t*>(heap_caps_malloc(
      FRAME_BUFFER_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  if (alternate == NULL) {
    error = "NO_FRAMEBUFFER_MEMORY";
    return false;
  }
  if (!esp_ptr_external_ram(alternate)) {
    free(alternate);
    error = "FRAMEBUFFER_MEMORY_CLASS";
    return false;
  }
  memset(alternate, 0, FRAME_BUFFER_BYTES);

  originalFrameBuffer = original;
  alternateFrameBuffer = alternate;
  transferFrameBuffer = alternate;
  lastSubmittedFrame = NULL;
  error = NULL;
  return true;
}

bool GravityBenchmark::submitRenderedFrame(const char*& error)
{
  if (sprite == NULL || display.isBusy() || originalFrameBuffer == NULL ||
      alternateFrameBuffer == NULL || transferFrameBuffer == NULL) {
    error = "FRAMEBUFFER_BUSY";
    return false;
  }

  uint8_t* current = static_cast<uint8_t*>(sprite->frameBuffer(1));
  bool currentKnown = current == originalFrameBuffer ||
      current == alternateFrameBuffer;
  bool replacementKnown = transferFrameBuffer == originalFrameBuffer ||
      transferFrameBuffer == alternateFrameBuffer;
  if (!currentKnown || !replacementKnown || current == transferFrameBuffer) {
    error = "FRAMEBUFFER_OWNERSHIP";
    return false;
  }

  uint8_t* replacement = transferFrameBuffer;
  void* rendered = sprite->swapFrameBufferForGravity(replacement);
  if (rendered != current) {
    if (rendered != NULL) {
      sprite->swapFrameBufferForGravity(current);
    }
    error = "FRAMEBUFFER_SWAP";
    return false;
  }

  if (!display.submit(current, error)) {
    void* rolledBack = sprite->swapFrameBufferForGravity(current);
    if (rolledBack != replacement) {
      error = "FRAMEBUFFER_RESTORE";
    }
    return false;
  }

  transferFrameBuffer = current;
  lastSubmittedFrame = current;
  error = NULL;
  return true;
}

bool GravityBenchmark::releaseFrameBuffers(const char*& error)
{
  if (originalFrameBuffer == NULL && alternateFrameBuffer == NULL &&
      transferFrameBuffer == NULL && lastSubmittedFrame == NULL) {
    error = NULL;
    return true;
  }
  if (!display.isWorkerStopped()) {
    error = "FRAMEBUFFER_BUSY";
    return false;
  }
  if (sprite == NULL || originalFrameBuffer == NULL ||
      alternateFrameBuffer == NULL) {
    error = "FRAMEBUFFER_OWNERSHIP";
    return false;
  }

  uint8_t* current = static_cast<uint8_t*>(sprite->frameBuffer(1));
  if (current != originalFrameBuffer) {
    if (current != alternateFrameBuffer) {
      error = "FRAMEBUFFER_OWNERSHIP";
      return false;
    }
    void* replaced = sprite->swapFrameBufferForGravity(originalFrameBuffer);
    if (replaced != alternateFrameBuffer ||
        sprite->frameBuffer(1) != originalFrameBuffer) {
      error = "FRAMEBUFFER_RESTORE";
      return false;
    }
  }

  free(alternateFrameBuffer);
  originalFrameBuffer = NULL;
  alternateFrameBuffer = NULL;
  transferFrameBuffer = NULL;
  lastSubmittedFrame = NULL;
  error = NULL;
  return true;
}

void GravityBenchmark::drawResultScreen(GUI& gui)
{
  (void)gui;
  if (sprite == NULL) {
    return;
  }
  uint32_t fpsMilli = result.wallUs
      ? static_cast<uint32_t>((static_cast<uint64_t>(result.pushes) *
                               1000000000ULL) / result.wallUs)
      : 0;
  uint32_t renderAverage = result.render.count
      ? static_cast<uint32_t>(result.render.sumUs / result.render.count) : 0;
  uint32_t lcdAverage = result.lcd.count
      ? static_cast<uint32_t>(result.lcd.sumUs / result.lcd.count) : 0;

  sprite->fillScreen(TFT_WHITE);
  sprite->setTextDatum(TC_DATUM);
  sprite->setTextColor(result.passed ? TFT_DARKGREEN : TFT_RED, TFT_WHITE);
  sprite->drawString(result.passed ? "BENCHMARK PASS" : "BENCHMARK FAIL",
                     120, 24, 2);
  sprite->setTextColor(TFT_BLACK, TFT_WHITE);
  sprite->drawString(PROFILE, 120, 58, 2);

  char text[48];
  snprintf(text, sizeof(text), "FPS  %u.%03u",
           (unsigned)(fpsMilli / 1000u), (unsigned)(fpsMilli % 1000u));
  sprite->drawString(text, 120, 90, 4);
  snprintf(text, sizeof(text), "Frames %u / %u",
           (unsigned)result.pushes, (unsigned)FRAME_COUNT);
  sprite->drawString(text, 120, 128, 2);
  snprintf(text, sizeof(text), "Wall %u ms",
           (unsigned)(result.wallUs / 1000u));
  sprite->drawString(text, 120, 150, 2);
  snprintf(text, sizeof(text), "Render avg %u us", (unsigned)renderAverage);
  sprite->drawString(text, 120, 178, 2);
  snprintf(text, sizeof(text), "LCD avg %u us", (unsigned)lcdAverage);
  sprite->drawString(text, 120, 200, 2);
  snprintf(text, sizeof(text), "Late %u  max %u us",
           (unsigned)result.lateFrames, (unsigned)result.lateMaxUs);
  sprite->drawString(text, 120, 228, 2);
  if (!result.passed) {
    sprite->setTextColor(TFT_RED, TFT_WHITE);
    sprite->drawString(result.error, 120, 260, 2);
  }
  sprite->setTextColor(TFT_DARKGREY, TFT_WHITE);
  sprite->drawString("Press a key to return", 120, 300, 2);
}

void GravityBenchmark::updateStepCrc(uint32_t step, int vertical,
                                     int horizontal, int rawResult)
{
  int progress;
  int cameraX;
  int cameraY;
  session->getSnapshotForBenchmark(progress, cameraX, cameraY);
  crcAddU32(workCrcState, step);
  crcAddByte(workCrcState, static_cast<uint8_t>(vertical));
  crcAddByte(workCrcState, static_cast<uint8_t>(horizontal));
  crcAddU32(workCrcState, static_cast<uint32_t>(rawResult));
  crcAddU32(workCrcState, static_cast<uint32_t>(session->getState()));
  crcAddU32(workCrcState, session->getElapsedMs());
  crcAddU32(workCrcState, session->getSimulationMsForBenchmark());
  crcAddU32(workCrcState, static_cast<uint32_t>(progress));
  crcAddU32(workCrcState, static_cast<uint32_t>(cameraX));
  crcAddU32(workCrcState, static_cast<uint32_t>(cameraY));
}

void GravityBenchmark::updateFrameCrcSample(uint32_t frame)
{
  crcAddU32(workCrcState, frame);
  for (size_t index = 0;
       index < sizeof(SAMPLE_POINTS) / sizeof(SAMPLE_POINTS[0]); ++index) {
    uint16_t x = pgm_read_word(&SAMPLE_POINTS[index][0]);
    uint16_t y = pgm_read_word(&SAMPLE_POINTS[index][1]);
    uint16_t pixel = sprite->readPixel(x, y);
    crcAddByte(workCrcState, static_cast<uint8_t>(pixel));
    crcAddByte(workCrcState, static_cast<uint8_t>(pixel >> 8));
  }
}

uint32_t GravityBenchmark::calculateProfileCrc() const
{
  uint32_t crc = 0xFFFFFFFFu;
  for (const char* cursor = PROFILE; *cursor; ++cursor) {
    crcAddByte(crc, static_cast<uint8_t>(*cursor));
  }
  for (size_t index = 0; index < gravityBenchmarkLevelsMrgSize; ++index) {
    crcAddByte(crc, pgm_read_byte(gravityBenchmarkLevelsMrg + index));
  }
  for (size_t index = 0;
       index < sizeof(INPUT_SCRIPT) / sizeof(INPUT_SCRIPT[0]); ++index) {
    crcAddU32(crc, pgm_read_word(&INPUT_SCRIPT[index].endStep));
    crcAddByte(crc, pgm_read_byte(&INPUT_SCRIPT[index].vertical));
    crcAddByte(crc, pgm_read_byte(&INPUT_SCRIPT[index].horizontal));
  }
  crcAddU32(crc, PHYSICS_STEPS);
  crcAddU32(crc, FRAME_COUNT);
  crcAddU32(crc, FRAME_PERIOD_US);
  crcAddU32(crc, SPI_FREQUENCY);
  crcAddU32(crc, GRAVITY_DISPLAY_SPI_FREQUENCY);
  return ~crc;
}

bool GravityBenchmark::calculateSpiffsCrc(uint32_t& result)
{
  const esp_partition_t* partition = esp_partition_find_first(
      ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_SPIFFS, "spiffs");
  if (partition == NULL) {
    return false;
  }

  uint8_t buffer[256];
  uint32_t crc = 0xFFFFFFFFu;
  for (size_t offset = 0; offset < partition->size;) {
    size_t remaining = partition->size - offset;
    size_t length = remaining < sizeof(buffer) ? remaining : sizeof(buffer);
    if (esp_partition_read(partition, offset, buffer, length) != ESP_OK) {
      return false;
    }
    for (size_t index = 0; index < length; ++index) {
      crcAddByte(crc, buffer[index]);
    }
    offset += length;
  }
  result = ~crc;
  return true;
}

void GravityBenchmark::inputForStep(uint32_t step, int& vertical,
                                    int& horizontal)
{
  vertical = 0;
  horizontal = 0;
  for (size_t index = 0;
       index < sizeof(INPUT_SCRIPT) / sizeof(INPUT_SCRIPT[0]); ++index) {
    if (step <= pgm_read_word(&INPUT_SCRIPT[index].endStep)) {
      vertical = static_cast<int8_t>(
          pgm_read_byte(&INPUT_SCRIPT[index].vertical));
      horizontal = static_cast<int8_t>(
          pgm_read_byte(&INPUT_SCRIPT[index].horizontal));
      return;
    }
  }
}

uint32_t GravityBenchmark::crc32(const uint8_t* data, size_t length)
{
  uint32_t crc = 0xFFFFFFFFu;
  while (length--) {
    crcAddByte(crc, *data++);
  }
  return ~crc;
}

void GravityBenchmark::crcAddByte(uint32_t& crc, uint8_t value)
{
  crc ^= value;
  for (uint8_t bit = 0; bit < 8; ++bit) {
    crc = (crc >> 1) ^
        (0xEDB88320u & static_cast<uint32_t>(
            -static_cast<int32_t>(crc & 1u)));
  }
}

void GravityBenchmark::crcAddU32(uint32_t& crc, uint32_t value)
{
  crcAddByte(crc, static_cast<uint8_t>(value));
  crcAddByte(crc, static_cast<uint8_t>(value >> 8));
  crcAddByte(crc, static_cast<uint8_t>(value >> 16));
  crcAddByte(crc, static_cast<uint8_t>(value >> 24));
}

bool GravityBenchmark::isActive() const
{
  return phase != IDLE;
}

bool GravityBenchmark::hasResult() const
{
  return resultReady;
}

const GravityBenchmarkResult& GravityBenchmark::getResult() const
{
  return result;
}

void GravityBenchmark::clearResult()
{
  resultReady = false;
  if (phase == IDLE && alternateFrameBuffer == NULL) {
    sprite = NULL;
  }
}

#endif
